/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/VideoDecode.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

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

enum class ToDecoder : uint8_t { Open = 1, Packet, Drain, Flush, Close };
enum class FromDecoder : uint8_t { Picture = 32, Done, Failed };

constexpr int kMostSide = 8192;
constexpr size_t kMostExtradata = size_t{1} << 20;
constexpr size_t kMostPacket = size_t{32} << 20;
constexpr size_t kMostDecoders = 4;  // (each holds surfaces of the card's memory; a page with more plays the others in software)

bool Debug() {
  static const bool on = std::getenv("SOLAR_VIDEO_DEBUG") != nullptr;
  return on;
}

// ---- The GPU's side ----

struct Device {
  AVBufferRef* ref = nullptr;
  AVPixelFormat format = AV_PIX_FMT_NONE;
};

// The card, opened when the first video asks (a process that never sees one does not load the driver's libraries).
const Device& TheDevice() {
  static Device device;
  static std::once_flag once;
  std::call_once(once, [] {
    if (!media::LoadFfmpeg()) return;
    const struct {
      AVHWDeviceType type;
      AVPixelFormat format;
      const char* name;
    } kinds[] = {{AV_HWDEVICE_TYPE_CUDA, AV_PIX_FMT_CUDA, "NVDEC"}, {AV_HWDEVICE_TYPE_VAAPI, AV_PIX_FMT_VAAPI, "VA-API"}};
    for (const auto& kind : kinds) {
      if (g_api.av_hwdevice_ctx_create(&device.ref, kind.type, nullptr, nullptr, 0) >= 0) {
        device.format = kind.format;
        if (Debug()) std::fprintf(stderr, "video: decoding on the card with %s\n", kind.name);
        return;
      }
    }
    if (Debug()) std::fprintf(stderr, "video: the card has no decoder to be had\n");
  });
  return device;
}

// Only the card's own format: what it cannot decode (a profile, a depth) is an error here, and the page decodes it itself.
AVPixelFormat OnTheCard(AVCodecContext*, const AVPixelFormat* offered) {
  for (const AVPixelFormat* p = offered; *p != AV_PIX_FMT_NONE; ++p) {
    if (*p == TheDevice().format) return *p;
  }
  return AV_PIX_FMT_NONE;
}

struct CardDecoder {
  AVCodecContext* context = nullptr;
  // Where each picture is brought back to, and the message it is sent in: kept from one to the next. They are megabytes, and this process gives back at once what it frees, so
  // making them anew for every picture faulted in their pages every time.
  AVFrame* frame = nullptr;
  AVFrame* copy = nullptr;
  std::string message;
  ~CardDecoder() {
    if (context) g_api.avcodec_free_context(&context);
    if (frame) g_api.av_frame_free(&frame);
    if (copy) g_api.av_frame_free(&copy);
  }
};

std::unique_ptr<CardDecoder> OpenOnCard(net::ipc::Reader& in) {
  const uint32_t codec = in.U32();
  const int width = in.I32(), height = in.I32(), num = in.I32(), den = in.I32();
  const std::string extradata = in.String(kMostExtradata);
  if (!in.ok() || width <= 0 || height <= 0 || width > kMostSide || height > kMostSide || num <= 0 || den <= 0) return nullptr;
  if (codec != AV_CODEC_ID_H264 && codec != AV_CODEC_ID_HEVC && codec != AV_CODEC_ID_VP8 && codec != AV_CODEC_ID_VP9 && codec != AV_CODEC_ID_AV1) return nullptr;
  const Device& device = TheDevice();
  if (!device.ref) return nullptr;
  // (FFmpeg's own decoder with the card behind it; AV1's is only the card's, dav1d being preferred by name.)
  const AVCodec* found = codec == AV_CODEC_ID_AV1 ? g_api.avcodec_find_decoder_by_name("av1") : g_api.avcodec_find_decoder(static_cast<AVCodecID>(codec));
  if (!found) return nullptr;
  auto decoder = std::make_unique<CardDecoder>();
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
  context.hw_device_ctx = g_api.av_buffer_ref(device.ref);
  context.get_format = OnTheCard;
  context.thread_count = 1;
  decoder->frame = g_api.av_frame_alloc();
  decoder->copy = g_api.av_frame_alloc();
  if (!decoder->frame || !decoder->copy || !context.hw_device_ctx || g_api.avcodec_open2(&context, found, nullptr) < 0) return nullptr;
  return decoder;
}

// The pictures the decoder has, each brought back from the card and sent. False where one could not be.
bool SendPictures(net::ipc::Channel& channel, CardDecoder& decoder) {
  AVFrame* frame = decoder.frame;
  AVFrame* copy = decoder.copy;
  bool good = true;
  while (good && g_api.avcodec_receive_frame(decoder.context, frame) >= 0) {
    const int width = frame->width, height = frame->height;
    // (Eight bits only: the card also decodes ten and twelve, whose planes are of two bytes each and are not what is sent here.)
    good = frame->format == TheDevice().format && frame->hw_frames_ctx && reinterpret_cast<const AVHWFramesContext*>(frame->hw_frames_ctx->data)->sw_format == AV_PIX_FMT_NV12 && width > 0 && height > 0 &&
           width <= kMostSide && height <= kMostSide;
    if (good && (!copy->buf[0] || copy->width != width || copy->height != height)) {
      g_api.av_frame_unref(copy);
      copy->format = AV_PIX_FMT_NV12;
      copy->width = width;
      copy->height = height;
      good = g_api.av_frame_get_buffer(copy, 0) >= 0;
    }
    good = good && g_api.av_hwframe_transfer_data(copy, frame, 0) >= 0;
    if (good) {
      const int chroma = (width + 1) / 2 * 2;
      const size_t size = static_cast<size_t>(width) * height + static_cast<size_t>(chroma) * ((height + 1) / 2);
      net::ipc::Writer out;
      out.I32(width);
      out.I32(height);
      out.U64(static_cast<uint64_t>(frame->best_effort_timestamp));
      out.U32(static_cast<uint32_t>(frame->colorspace));
      out.U32(static_cast<uint32_t>(frame->color_range));
      out.U32(static_cast<uint32_t>(size));  // (as String() has it, with the bytes after: they are put straight into the message)
      decoder.message.assign(out.bytes());
      decoder.message.reserve(out.bytes().size() + size);
      for (int y = 0; y < height; ++y) decoder.message.append(reinterpret_cast<const char*>(copy->data[0] + static_cast<ptrdiff_t>(y) * copy->linesize[0]), width);
      for (int y = 0; y < (height + 1) / 2; ++y) decoder.message.append(reinterpret_cast<const char*>(copy->data[1] + static_cast<ptrdiff_t>(y) * copy->linesize[1]), chroma);
      good = channel.SendRaw(static_cast<uint8_t>(FromDecoder::Picture), decoder.message);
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
  bool Ask(ToDecoder type, const std::string& bytes, const std::function<void(std::string&)>& picture = {}) {
    std::lock_guard lock(mutex_);
    if (broken_) return false;
    if (!channel_.SendRaw(static_cast<uint8_t>(type), bytes)) {
      broken_ = true;
      return false;
    }
    uint8_t answer = 0;
    std::string body;
    while (channel_.ReceiveRaw(answer, body)) {
      if (static_cast<FromDecoder>(answer) != FromDecoder::Picture) return static_cast<FromDecoder>(answer) == FromDecoder::Done;
      if (picture) picture(body);
    }
    broken_ = true;
    return false;
  }
  uint32_t NewId() { return next_++; }

 private:
  net::ipc::Channel channel_;
  std::mutex mutex_;
  bool broken_ = false;
  std::atomic<uint32_t> next_{1};
};

class RemoteDecoder final : public media::HardwareDecoder {
 public:
  RemoteDecoder(std::shared_ptr<Connection> connection, uint32_t id) : connection_(std::move(connection)), id_(id), frame_(g_api.av_frame_alloc()) {}
  ~RemoteDecoder() override {
    connection_->Ask(ToDecoder::Close, Id());
    g_api.av_frame_free(&frame_);
  }

  bool Decode(const AVPacket* packet, const std::function<void(AVFrame*)>& picture) override {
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
    for (std::string& body : pictures) {
      if (!Give(body, picture)) return false;
      body.clear();
      body.shrink_to_fit();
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

  bool Give(const std::string& body, const std::function<void(AVFrame*)>& picture) {
    net::ipc::Reader in(body);
    const int width = in.I32(), height = in.I32();
    const int64_t at = static_cast<int64_t>(in.U64());
    const uint32_t space = in.U32(), range = in.U32();
    const std::string pixels = in.String(size_t{128} << 20);
    if (!frame_ || !in.ok() || width <= 0 || height <= 0 || width > kMostSide || height > kMostSide) return false;
    const int chroma = (width + 1) / 2 * 2;
    if (pixels.size() != static_cast<size_t>(width) * height + static_cast<size_t>(chroma) * ((height + 1) / 2)) return false;
    frame_->format = AV_PIX_FMT_NV12;
    frame_->width = width;
    frame_->height = height;
    if (g_api.av_frame_get_buffer(frame_, 0) < 0) return false;
    const char* from = pixels.data();
    for (int y = 0; y < height; ++y, from += width) std::memcpy(frame_->data[0] + static_cast<ptrdiff_t>(y) * frame_->linesize[0], from, width);
    for (int y = 0; y < (height + 1) / 2; ++y, from += chroma) std::memcpy(frame_->data[1] + static_cast<ptrdiff_t>(y) * frame_->linesize[1], from, chroma);
    frame_->pts = frame_->best_effort_timestamp = at;
    frame_->colorspace = static_cast<AVColorSpace>(space);
    frame_->color_range = static_cast<AVColorRange>(range);
    picture(frame_);
    g_api.av_frame_unref(frame_);
    return true;
  }

  std::shared_ptr<Connection> connection_;
  uint32_t id_;
  AVFrame* frame_;
};

}  // namespace

void ServeVideo(int fd) {
  net::ipc::Channel channel(fd);
  std::map<uint32_t, std::unique_ptr<CardDecoder>> decoders;
  uint8_t type = 0;
  std::string bytes;
  while (channel.ReceiveRaw(type, bytes)) {
    net::ipc::Reader in(bytes);
    const uint32_t id = in.U32();
    if (!in.ok()) break;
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
        good = good && SendPictures(channel, *found->second);
        break;
      }
      case ToDecoder::Drain:
        if (found != decoders.end()) {
          g_api.avcodec_send_packet(found->second->context, nullptr);
          good = SendPictures(channel, *found->second);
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
      default: break;
    }
    if (!good && Debug()) std::fprintf(stderr, "video: request %d of decoder %u was not done\n", type, id);
    if (!channel.SendRaw(static_cast<uint8_t>(good ? FromDecoder::Done : FromDecoder::Failed), {})) break;
  }
}

media::HardwareDecoderFactory MakeRemoteVideoDecoderFactory(int fd) {
  auto connection = std::make_shared<Connection>(fd);
  return [connection](const AVCodecParameters& parameters, AVRational timeBase) -> std::unique_ptr<media::HardwareDecoder> {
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
