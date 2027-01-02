/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/VideoDecode.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <sys/socket.h>
#include <sys/time.h>
#endif

#include "solar/media/FfmpegApi.h"
extern "C" {
#include <libavutil/hwcontext.h>
}
#include "solar/net/Ipc.h"

namespace solar::gui {

namespace {

using media::g_api;

// Release has no answer: it is sent ahead of the next request, with the numbers of the pictures the page let go of.
enum class ToDecoder : uint8_t { Open = 1, Packet, Drain, Flush, Close, Release, Read };
enum class FromDecoder : uint8_t { Picture = 32, Done, Failed };

constexpr int kMostSide = 8192;
constexpr size_t kMostExtradata = size_t{1} << 20;
constexpr size_t kMostPacket = size_t{32} << 20;
constexpr size_t kMostDecoders = 4;  // (each holds surfaces of the card's memory; a page with more plays the others in software)
constexpr size_t kMostHeld = 96;      // pictures kept for a page (what its players queue is less)

bool Debug() {
  static const bool on = std::getenv("SOLAR_VIDEO_DEBUG") != nullptr;
  return on;
}

// ---- The GPU's side ----

// The card's driver: open while there is a decoder, and for a while after (a page that goes from one video to the next, or shows previews, is not made to wait for it each time),
// then let go of with what it takes: a few hundred megabytes. A process that never sees a video does not load it.
constexpr auto kIdleKept = std::chrono::seconds(10);
struct Card {
  std::mutex mutex;
  AVBufferRef* device = nullptr;
  int users = 0;
  uint64_t idle = 0;  // counts the times it fell idle, so that only the last one's wait ends it
  bool none = false;  // there is no decoder to be had: not tried again
};
Card& TheCard() {
  static Card card;
  return card;
}
std::atomic<AVPixelFormat> g_cardFormat{AV_PIX_FMT_NONE};

// The device, for one more decoder (null where there is none); LeaveCard gives it back.
AVBufferRef* TakeCard() {
  Card& card = TheCard();
  std::lock_guard lock(card.mutex);
  if (!card.device && !card.none) {
    const struct {
      AVHWDeviceType type;
      AVPixelFormat format;
      const char* name;
    } kinds[] = {{AV_HWDEVICE_TYPE_CUDA, AV_PIX_FMT_CUDA, "NVDEC"}, {AV_HWDEVICE_TYPE_VAAPI, AV_PIX_FMT_VAAPI, "VA-API"}};
    for (const auto& kind : kinds) {
      if (g_api.av_hwdevice_ctx_create(&card.device, kind.type, nullptr, nullptr, 0) >= 0) {
        g_cardFormat = kind.format;
        if (Debug()) std::fprintf(stderr, "video: decoding on the card with %s\n", kind.name);
        break;
      }
    }
    card.none = !card.device;
    if (card.none && Debug()) std::fprintf(stderr, "video: the card has no decoder to be had\n");
  }
  if (card.device) ++card.users;
  return card.device;
}

void LeaveCard() {
  Card& card = TheCard();
  std::lock_guard lock(card.mutex);
  if (--card.users > 0) return;
  std::thread([since = ++card.idle] {
    std::this_thread::sleep_for(kIdleKept);
    Card& card = TheCard();
    std::lock_guard lock(card.mutex);
    if (card.users > 0 || card.idle != since || !card.device) return;
    g_api.av_buffer_unref(&card.device);
    if (Debug()) std::fprintf(stderr, "video: the card's driver is let go of\n");
  }).detach();
}

// Only the card's own format: what it cannot decode (a profile, a depth) is an error here, and the page decodes it itself.
AVPixelFormat OnTheCard(AVCodecContext*, const AVPixelFormat* offered) {
  for (const AVPixelFormat* p = offered; *p != AV_PIX_FMT_NONE; ++p) {
    if (*p == g_cardFormat) return *p;
  }
  return AV_PIX_FMT_NONE;
}

struct CardDecoder {
  AVCodecContext* context = nullptr;
  bool onCard = false;  // it has taken the card, and gives it back
  // Where a picture is brought back from the card to (kept from one to the next).
  AVFrame* frame = nullptr;
  AVFrame* copy = nullptr;
  ~CardDecoder() {
    if (context) g_api.avcodec_free_context(&context);
    if (frame) g_api.av_frame_free(&frame);
    if (copy) g_api.av_frame_free(&copy);
    if (onCard) LeaveCard();
  }
};

// The pictures kept for the pages, by the page's token and the picture's number: the page's drawing finds them here.
struct Kept {
  std::mutex mutex;
  std::map<std::pair<uint64_t, uint64_t>, std::shared_ptr<const media::VideoFrame>> frames;
};
Kept& TheKept() {
  static Kept kept;
  return kept;
}

// The memory of pictures that were let go of, for the next ones: they are megabytes, and this process gives back at once what it frees, so making them anew faulted in their pages
// every time.
struct Spare {
  std::mutex mutex;
  std::vector<std::vector<uint8_t>> buffers;
};

std::shared_ptr<media::VideoFrame> NewPicture(const std::shared_ptr<Spare>& spare) {
  std::shared_ptr<media::VideoFrame> picture(new media::VideoFrame, [spare](media::VideoFrame* done) {
    {
      std::lock_guard lock(spare->mutex);
      // (Two are enough to go on with: the next picture takes one as the one before it is let go of. Eight were kept, which at 4K is a hundred megabytes that nothing used.)
      if (spare->buffers.size() < 2) spare->buffers.push_back(std::move(done->pixels));
    }
    delete done;
  });
  std::lock_guard lock(spare->mutex);
  if (!spare->buffers.empty()) {
    picture->pixels = std::move(spare->buffers.back());
    spare->buffers.pop_back();
  }
  return picture;
}

// What one page's connection has.
struct Client {
  uint64_t token = 0;
  std::map<uint32_t, std::unique_ptr<CardDecoder>> decoders;
  std::shared_ptr<Spare> spare = std::make_shared<Spare>();
  uint64_t next = 1;
  size_t held = 0;
  ~Client() {
    Kept& kept = TheKept();
    std::lock_guard lock(kept.mutex);
    for (auto it = kept.frames.lower_bound({token, 0}); it != kept.frames.end() && it->first.first == token;) it = kept.frames.erase(it);
  }
};

std::unique_ptr<CardDecoder> OpenOnCard(net::ipc::Reader& in) {
  const uint32_t codec = in.U32();
  const int width = in.I32(), height = in.I32(), num = in.I32(), den = in.I32();
  const std::string extradata = in.String(kMostExtradata);
  if (!in.ok() || width <= 0 || height <= 0 || width > kMostSide || height > kMostSide || num <= 0 || den <= 0) return nullptr;
  if (codec != AV_CODEC_ID_H264 && codec != AV_CODEC_ID_HEVC && codec != AV_CODEC_ID_VP8 && codec != AV_CODEC_ID_VP9 && codec != AV_CODEC_ID_AV1) return nullptr;
  if (!media::LoadFfmpeg()) return nullptr;
  // (FFmpeg's own decoder with the card behind it; AV1's is only the card's, dav1d being preferred by name.)
  const AVCodec* found = codec == AV_CODEC_ID_AV1 ? g_api.avcodec_find_decoder_by_name("av1") : g_api.avcodec_find_decoder(static_cast<AVCodecID>(codec));
  if (!found) return nullptr;
  auto decoder = std::make_unique<CardDecoder>();
  AVBufferRef* device = TakeCard();
  if (!device) return nullptr;
  decoder->onCard = true;
  decoder->context = g_api.avcodec_alloc_context3(found);
  if (!decoder->context) return nullptr;
  AVCodecContext& context = *decoder->context;
  context.width = width;
  context.height = height;
  context.pkt_timebase = {num, den};
  if (!extradata.empty()) {
    context.extradata = static_cast<uint8_t*>(g_api.av_malloc(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!context.extradata) return nullptr;
    std::memset(context.extradata, 0, extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE);
    std::memcpy(context.extradata, extradata.data(), extradata.size());
    context.extradata_size = static_cast<int>(extradata.size());
  }
  context.hw_device_ctx = g_api.av_buffer_ref(device);
  context.get_format = OnTheCard;
  context.thread_count = 1;
  decoder->frame = g_api.av_frame_alloc();
  decoder->copy = g_api.av_frame_alloc();
  if (!decoder->frame || !decoder->copy || !context.hw_device_ctx || g_api.avcodec_open2(&context, found, nullptr) < 0) return nullptr;
  return decoder;
}

// The pictures the decoder has, each brought from the card, kept, and told to the page by its number. False where one could not be.
bool KeepPictures(net::ipc::Channel& channel, Client& client, CardDecoder& decoder) {
  AVFrame* frame = decoder.frame;
  AVFrame* copy = decoder.copy;
  bool good = true;
  while (good && g_api.avcodec_receive_frame(decoder.context, frame) >= 0) {
    const int width = frame->width, height = frame->height;
    // (Eight bits only: the card also decodes ten and twelve, whose planes are of two bytes each and are not what is kept here.)
    good = frame->format == g_cardFormat && frame->hw_frames_ctx && reinterpret_cast<const AVHWFramesContext*>(frame->hw_frames_ctx->data)->sw_format == AV_PIX_FMT_NV12 && width > 0 && height > 0 &&
           width <= kMostSide && height <= kMostSide && client.held < kMostHeld;
    if (good && (!copy->buf[0] || copy->width != width || copy->height != height)) {
      g_api.av_frame_unref(copy);
      copy->format = AV_PIX_FMT_NV12;
      copy->width = width;
      copy->height = height;
      good = g_api.av_frame_get_buffer(copy, 0) >= 0;
    }
    good = good && g_api.av_hwframe_transfer_data(copy, frame, 0) >= 0;
    if (good) {
      const std::shared_ptr<media::VideoFrame> picture = NewPicture(client.spare);
      picture->width = width;
      picture->height = height;
      picture->format = media::VideoFrame::Format::Nv12;
      media::DescribeColors(*frame, *picture);
      const int chroma = (width + 1) / 2 * 2;
      picture->pixels.resize(media::VideoFrame::Bytes(picture->format, width, height));
      uint8_t* to = picture->pixels.data();
      for (int y = 0; y < height; ++y, to += width) std::memcpy(to, copy->data[0] + static_cast<ptrdiff_t>(y) * copy->linesize[0], width);
      for (int y = 0; y < (height + 1) / 2; ++y, to += chroma) std::memcpy(to, copy->data[1] + static_cast<ptrdiff_t>(y) * copy->linesize[1], chroma);
      const uint64_t id = client.next++;
      {
        Kept& kept = TheKept();
        std::lock_guard lock(kept.mutex);
        kept.frames[{client.token, id}] = picture;
      }
      ++client.held;
      net::ipc::Writer out;
      out.U64(id);
      out.I32(width);
      out.I32(height);
      out.U64(static_cast<uint64_t>(frame->best_effort_timestamp));
      out.U8(static_cast<uint8_t>(picture->matrix));
      out.Bool(picture->fullRange);
      good = channel.SendRaw(static_cast<uint8_t>(FromDecoder::Picture), out.bytes());
    }
    g_api.av_frame_unref(frame);
  }
  return good;
}

// ---- The page's side ----

class Connection {
 public:
  explicit Connection(int fd) : channel_(fd) {
#if !defined(_WIN32)
    // (A GPU's process that stops answering is not waited for for ever.)
    const timeval wait{5, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
#endif
  }

  // Sends the request and takes what comes until it is done. A connection that went wrong once is not used again (what comes later would be taken for the answer to something else).
  bool Ask(ToDecoder type, const std::string& bytes, const std::function<void(std::string&)>& came = {}) {
    std::lock_guard lock(mutex_);
    if (broken_) return false;
    std::vector<uint64_t> gone;
    {
      std::lock_guard releasing(releaseMutex_);
      gone.swap(released_);
    }
    if (!gone.empty()) {
      net::ipc::Writer out;
      out.U32(0);
      out.U32(static_cast<uint32_t>(gone.size()));
      for (uint64_t id : gone) out.U64(id);
      broken_ = !channel_.SendRaw(static_cast<uint8_t>(ToDecoder::Release), out.bytes());
    }
    if (broken_ || !channel_.SendRaw(static_cast<uint8_t>(type), bytes)) {
      broken_ = true;
      return false;
    }
    uint8_t answer = 0;
    std::string body;
    while (channel_.ReceiveRaw(answer, body)) {
      if (static_cast<FromDecoder>(answer) != FromDecoder::Picture) return static_cast<FromDecoder>(answer) == FromDecoder::Done;
      if (came) came(body);
    }
    broken_ = true;
    return false;
  }
  // (From wherever the last holder of a picture lets go of it, which may be under a player's lock: nothing is sent here.)
  void Release(uint64_t id) {
    std::lock_guard lock(releaseMutex_);
    released_.push_back(id);
  }
  uint32_t NewId() { return next_++; }

 private:
  net::ipc::Channel channel_;
  std::mutex mutex_;
  std::mutex releaseMutex_;
  std::vector<uint64_t> released_;
  bool broken_ = false;
  std::atomic<uint32_t> next_{1};
};

class RemotePicture final : public media::HeldPicture {
 public:
  RemotePicture(std::shared_ptr<Connection> connection, uint64_t id) : HeldPicture(id), connection_(std::move(connection)) {}
  ~RemotePicture() override { connection_->Release(id); }
  bool Read(std::vector<uint8_t>& pixels) const override {
    net::ipc::Writer out;
    out.U32(0);
    out.U64(id);
    return connection_->Ask(ToDecoder::Read, out.bytes(), [&](std::string& body) { pixels.assign(body.begin(), body.end()); }) && !pixels.empty();
  }

 private:
  std::shared_ptr<Connection> connection_;
};

class RemoteDecoder final : public media::HardwareDecoder {
 public:
  RemoteDecoder(std::shared_ptr<Connection> connection, uint32_t id) : connection_(std::move(connection)), id_(id) {}
  ~RemoteDecoder() override { connection_->Ask(ToDecoder::Close, Id()); }

  bool Decode(const AVPacket* packet, const std::function<void(std::shared_ptr<media::VideoFrame>, int64_t)>& picture) override {
    // (The pictures are given out after the answer is in: what the player does with one may wait, and the connection is every player's.)
    std::vector<std::string> pictures;
    const auto keep = [&](std::string& body) { pictures.push_back(std::move(body)); };
    bool good;
    if (!packet) {
      good = connection_->Ask(ToDecoder::Drain, Id(), keep);
    } else {
      if (packet->size < 0 || static_cast<size_t>(packet->size) > kMostPacket) return false;
      net::ipc::Writer out;
      out.U32(id_);
      out.U64(static_cast<uint64_t>(packet->pts));
      out.U64(static_cast<uint64_t>(packet->dts));
      out.U32(static_cast<uint32_t>(packet->flags));
      out.String(std::string_view(reinterpret_cast<const char*>(packet->data), static_cast<size_t>(packet->size)));
      good = connection_->Ask(ToDecoder::Packet, out.bytes(), keep);
    }
    for (const std::string& body : pictures) {
      net::ipc::Reader in(body);
      const uint64_t id = in.U64();
      const int width = in.I32(), height = in.I32();
      const int64_t at = static_cast<int64_t>(in.U64());
      const uint8_t matrix = in.U8();
      const bool fullRange = in.Bool();
      if (!in.ok() || width <= 0 || height <= 0 || width > kMostSide || height > kMostSide || matrix > static_cast<uint8_t>(media::VideoFrame::Matrix::Bt2020)) return false;
      auto frame = std::make_shared<media::VideoFrame>();
      frame->width = width;
      frame->height = height;
      frame->format = media::VideoFrame::Format::Nv12;
      frame->matrix = static_cast<media::VideoFrame::Matrix>(matrix);
      frame->fullRange = fullRange;
      frame->held = std::make_shared<RemotePicture>(connection_, id);
      picture(std::move(frame), at);
    }
    return good;
  }

  void Flush() override { connection_->Ask(ToDecoder::Flush, Id()); }

 private:
  std::string Id() const {
    net::ipc::Writer out;
    out.U32(id_);
    return out.Take();
  }

  std::shared_ptr<Connection> connection_;
  uint32_t id_;
};

}  // namespace

void HeldFramesSize(size_t& count, size_t& bytes) {
  Kept& kept = TheKept();
  std::lock_guard lock(kept.mutex);
  count = kept.frames.size();
  bytes = 0;
  for (const auto& [key, frame] : kept.frames) bytes += frame->pixels.capacity();
}

std::shared_ptr<const media::VideoFrame> HeldFrame(uint64_t token, uint64_t id) {
  Kept& kept = TheKept();
  std::lock_guard lock(kept.mutex);
  const auto found = kept.frames.find({token, id});
  return found == kept.frames.end() ? nullptr : found->second;
}

void ServeVideo(int fd, uint64_t token) {
  net::ipc::Channel channel(fd);
  Client client;
  client.token = token;
  auto& decoders = client.decoders;
  uint8_t type = 0;
  std::string bytes;
  while (channel.ReceiveRaw(type, bytes)) {
    net::ipc::Reader in(bytes);
    const uint32_t id = in.U32();
    if (!in.ok()) break;
    if (static_cast<ToDecoder>(type) == ToDecoder::Release) {
      const uint32_t count = in.U32();
      Kept& kept = TheKept();
      std::lock_guard lock(kept.mutex);
      for (uint32_t i = 0; i < count && in.ok(); ++i) {
        const uint64_t gone = in.U64();
        if (in.ok() && kept.frames.erase({token, gone})) --client.held;
      }
      continue;
    }
    bool good = false;
    const auto found = decoders.find(id);
    switch (static_cast<ToDecoder>(type)) {
      case ToDecoder::Open:
        if (found == decoders.end() && decoders.size() < kMostDecoders) {
          if (auto decoder = OpenOnCard(in)) {
            decoders[id] = std::move(decoder);
            good = true;
          }
        }
        break;
      case ToDecoder::Packet: {
        const int64_t pts = static_cast<int64_t>(in.U64()), dts = static_cast<int64_t>(in.U64());
        const int flags = static_cast<int>(in.U32());
        const std::string data = in.String(kMostPacket);
        if (!in.ok() || data.empty() || found == decoders.end()) break;
        std::string padded = data;
        padded.append(AV_INPUT_BUFFER_PADDING_SIZE, '\0');
        AVPacket* packet = g_api.av_packet_alloc();
        if (!packet) break;
        packet->data = reinterpret_cast<uint8_t*>(padded.data());
        packet->size = static_cast<int>(data.size());
        packet->pts = pts;
        packet->dts = dts;
        packet->flags = flags & (AV_PKT_FLAG_KEY | AV_PKT_FLAG_DISCARD);
        good = g_api.avcodec_send_packet(found->second->context, packet) >= 0;
        packet->data = nullptr;
        packet->size = 0;
        g_api.av_packet_free(&packet);
        good = good && KeepPictures(channel, client, *found->second);
        break;
      }
      case ToDecoder::Drain:
        if (found != decoders.end()) {
          g_api.avcodec_send_packet(found->second->context, nullptr);
          good = KeepPictures(channel, client, *found->second);
        }
        break;
      case ToDecoder::Flush:
        if (found != decoders.end()) {
          g_api.avcodec_flush_buffers(found->second->context);
          good = true;
        }
        break;
      case ToDecoder::Close:
        good = decoders.erase(id) > 0;
        break;
      case ToDecoder::Read: {
        const uint64_t wanted = in.U64();
        const std::shared_ptr<const media::VideoFrame> picture = in.ok() ? HeldFrame(token, wanted) : nullptr;
        good = picture && channel.SendRaw(static_cast<uint8_t>(FromDecoder::Picture), std::string_view(reinterpret_cast<const char*>(picture->pixels.data()), picture->pixels.size()));
        break;
      }
      default: break;
    }
    if (!good && Debug()) std::fprintf(stderr, "video: request %d of decoder %u was not done\n", type, id);
    if (!channel.SendRaw(static_cast<uint8_t>(good ? FromDecoder::Done : FromDecoder::Failed), {})) break;
  }
}

media::HardwareDecoderFactory MakeRemoteVideoDecoderFactory(int fd) {
  auto connection = std::make_shared<Connection>(fd);
  return [connection](const AVCodecParameters& parameters, AVRational timeBase) -> std::unique_ptr<media::HardwareDecoder> {
    // A small picture is decoded by the processor: the card's decoder takes some 140 MB of memory for its driver whatever the size, and a feed's little clips are not worth
    // that. AV1 is left to the card at any size.
    constexpr int kSmallPicture = 854 * 480;
    if (parameters.codec_id != AV_CODEC_ID_AV1 && parameters.width > 0 && parameters.height > 0 && parameters.width * parameters.height <= kSmallPicture) return nullptr;
    if (!media::LoadFfmpeg()) return nullptr;
    const uint32_t id = connection->NewId();
    net::ipc::Writer out;
    out.U32(id);
    out.U32(static_cast<uint32_t>(parameters.codec_id));
    out.I32(parameters.width);
    out.I32(parameters.height);
    out.I32(timeBase.num);
    out.I32(timeBase.den);
    out.String(std::string_view(reinterpret_cast<const char*>(parameters.extradata), parameters.extradata ? static_cast<size_t>(parameters.extradata_size) : 0));
    if (!connection->Ask(ToDecoder::Open, out.bytes())) return nullptr;
    return std::make_unique<RemoteDecoder>(connection, id);
  };
}

}  // namespace solar::gui
