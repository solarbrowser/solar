/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/media/Recorder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "solar/media/AudioGraph.h"
#include "solar/media/FfmpegApi.h"

namespace solar::media {

namespace {

constexpr int kRate = 48000;
constexpr int kFrame = 960;  // (Opus: 20 ms)

#if LIBAVFORMAT_VERSION_MAJOR >= 61
using Written = const uint8_t*;
#else
using Written = uint8_t*;
#endif

class FfmpegRecorder final : public Recorder {
 public:
  explicit FfmpegRecorder(const Setup& setup) : setup_(setup) {}
  ~FfmpegRecorder() override {
    Stop();
    Free();
  }

  bool Open() {
    if (g_api.avformat_alloc_output_context2(&format_, nullptr, setup_.ogg ? "ogg" : "webm", nullptr) < 0 || !format_) return false;
    unsigned char* buffer = static_cast<unsigned char*>(g_api.av_malloc(1 << 15));
    io_ = g_api.avio_alloc_context(buffer, 1 << 15, 1, this, nullptr, &FfmpegRecorder::Write, nullptr);
    if (!io_) return false;
    format_->pb = io_;
    if (setup_.sound && !OpenSound()) return false;
    // (The picture's size is known with the first picture: the header is written then.)
    if (!setup_.picture && !WriteHeader()) return false;
    started_ = std::chrono::steady_clock::now();
    thread_ = std::thread([this] { Run(); });
    return true;
  }

  std::string Take() override {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string out;
    out.swap(bytes_);
    return out;
  }

  void Pause(bool paused) override { paused_ = paused; }

  std::string Finish() override {
    Stop();
    if (header_) {
      if (sound_) Encode(sound_, nullptr, soundStream_);
      if (picture_) Encode(picture_, nullptr, pictureStream_);
      g_api.av_write_trailer(format_);
      g_api.avio_flush(io_);
    }
    Free();
    return Take();
  }

 private:
  static int Write(void* opaque, Written data, int size) {
    auto* self = static_cast<FfmpegRecorder*>(opaque);
    std::lock_guard<std::mutex> lock(self->mutex_);
    // (A page that never takes what is recorded is not given memory without end.)
    if (self->bytes_.size() < (size_t{512} << 20)) self->bytes_.append(reinterpret_cast<const char*>(data), static_cast<size_t>(size));
    return size;
  }

  bool OpenSound() {
    const AVCodec* codec = g_api.avcodec_find_encoder_by_name("libopus");
    if (!codec) return false;
    sound_ = g_api.avcodec_alloc_context3(codec);
    sound_->sample_fmt = AV_SAMPLE_FMT_FLT;
    sound_->sample_rate = kRate;
    sound_->bit_rate = setup_.audioBitsPerSecond > 0 ? std::clamp(setup_.audioBitsPerSecond, 6000, 510000) : 64000;
    sound_->time_base = AVRational{1, kRate};
    g_api.av_channel_layout_default(&sound_->ch_layout, 1);
    if (format_->oformat->flags & AVFMT_GLOBALHEADER) sound_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (g_api.avcodec_open2(sound_, codec, nullptr) < 0) return false;
    soundStream_ = AddStream(sound_);
    samples_ = g_api.av_frame_alloc();
    samples_->format = AV_SAMPLE_FMT_FLT;
    samples_->sample_rate = kRate;
    samples_->nb_samples = kFrame;
    g_api.av_channel_layout_default(&samples_->ch_layout, 1);
    return soundStream_ && g_api.av_frame_get_buffer(samples_, 0) >= 0;
  }

  bool OpenPicture(int width, int height) {
    const AVCodec* codec = g_api.avcodec_find_encoder_by_name("libvpx");
    if (!codec) return false;
    picture_ = g_api.avcodec_alloc_context3(codec);
    picture_->width = std::max(2, width & ~1);
    picture_->height = std::max(2, height & ~1);
    picture_->pix_fmt = AV_PIX_FMT_YUV420P;
    picture_->time_base = AVRational{1, 1000};
    picture_->bit_rate = setup_.videoBitsPerSecond > 0 ? std::clamp(setup_.videoBitsPerSecond, 50000, 20000000) : 2500000;
    picture_->gop_size = 90;
    if (format_->oformat->flags & AVFMT_GLOBALHEADER) picture_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    // (As it comes: nothing held back to look ahead, and as fast as the encoder can be.)
    AVDictionary* options = nullptr;
    g_api.av_dict_set(&options, "deadline", "realtime", 0);
    g_api.av_dict_set(&options, "cpu-used", "8", 0);
    g_api.av_dict_set(&options, "lag-in-frames", "0", 0);
    const bool opened = g_api.avcodec_open2(picture_, codec, &options) >= 0;
    g_api.av_dict_free(&options);
    if (!opened) return false;
    pictureStream_ = AddStream(picture_);
    image_ = g_api.av_frame_alloc();
    image_->format = AV_PIX_FMT_YUV420P;
    image_->width = picture_->width;
    image_->height = picture_->height;
    return pictureStream_ && g_api.av_frame_get_buffer(image_, 0) >= 0;
  }

  AVStream* AddStream(AVCodecContext* codec) {
    AVStream* stream = g_api.avformat_new_stream(format_, nullptr);
    if (!stream || g_api.avcodec_parameters_from_context(stream->codecpar, codec) < 0) return nullptr;
    stream->time_base = codec->time_base;
    return stream;
  }

  bool WriteHeader() {
    AVDictionary* options = nullptr;
    if (setup_.ogg) g_api.av_dict_set(&options, "page_duration", "200000", 0);
    else g_api.av_dict_set(&options, "live", "1", 0);
    header_ = g_api.avformat_write_header(format_, &options) >= 0;
    g_api.av_dict_free(&options);
    return header_;
  }

  // A frame (null: no more) to the encoder, and what comes out of it into the file.
  void Encode(AVCodecContext* codec, AVFrame* frame, AVStream* stream) {
    if (g_api.avcodec_send_frame(codec, frame) < 0) return;
    AVPacket* packet = g_api.av_packet_alloc();
    while (g_api.avcodec_receive_packet(codec, packet) >= 0) {
      g_api.av_packet_rescale_ts(packet, codec->time_base, stream->time_base);
      packet->stream_index = stream->index;
      g_api.av_interleaved_write_frame(format_, packet);
      g_api.av_packet_unref(packet);
    }
    g_api.av_packet_free(&packet);
    g_api.avio_flush(io_);
  }

  void Run() {
    uint64_t heardAt = UINT64_MAX;
    std::vector<float> heard, chunk(kRate / 10);
    int64_t soundPts = 0, pictureAt = -1;
    uint64_t lastSerial = 0;
    std::chrono::steady_clock::duration away{};
    auto last = std::chrono::steady_clock::now();
    while (!stop_) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      const auto now = std::chrono::steady_clock::now();
      const bool paused = paused_;
      if (paused) away += now - last;
      last = now;
      // The picture first: the file's header waits for its size.
      if (setup_.picture && !paused) {
        const std::shared_ptr<const VideoFrame> frame = setup_.picture->Frame();
        const uint8_t* bgra = frame && frame->serial != lastSerial && frame->width > 1 && frame->height > 1 ? frame->Bgra() : nullptr;
        if (bgra) {
          lastSerial = frame->serial;
          if (!header_ && (!OpenPicture(frame->width, frame->height) || !WriteHeader())) break;
          const int64_t at = std::chrono::duration_cast<std::chrono::milliseconds>(now - started_ - away).count();
          if (at > pictureAt && g_api.av_frame_make_writable(image_) >= 0) {
            scale_ = g_api.sws_getCachedContext(scale_, frame->width, frame->height, AV_PIX_FMT_BGRA, picture_->width, picture_->height, AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
            const uint8_t* from[4] = {bgra, nullptr, nullptr, nullptr};
            const int stride[4] = {frame->width * 4, 0, 0, 0};
            if (scale_) g_api.sws_scale(scale_, from, stride, 0, frame->height, image_->data, image_->linesize);
            image_->pts = pictureAt = at;
            Encode(picture_, image_, pictureStream_);
          }
        }
      }
      if (!setup_.sound) continue;
      // (Read even while paused or before the header, so that what was said then is not written later.)
      size_t got;
      while ((got = audio::ReadLiveSound(setup_.sound, heardAt, chunk.data(), chunk.size())) > 0) {
        if (!paused && header_) heard.insert(heard.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(got));
      }
      size_t used = 0;
      for (; heard.size() - used >= kFrame; used += kFrame) {
        if (g_api.av_frame_make_writable(samples_) < 0) break;
        std::memcpy(samples_->data[0], heard.data() + used, kFrame * sizeof(float));
        samples_->pts = soundPts;
        soundPts += kFrame;
        Encode(sound_, samples_, soundStream_);
      }
      heard.erase(heard.begin(), heard.begin() + static_cast<std::ptrdiff_t>(used));
    }
  }

  void Stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
  }

  void Free() {
    if (samples_) g_api.av_frame_free(&samples_);
    if (image_) g_api.av_frame_free(&image_);
    if (scale_) g_api.sws_freeContext(scale_);
    scale_ = nullptr;
    if (sound_) g_api.avcodec_free_context(&sound_);
    if (picture_) g_api.avcodec_free_context(&picture_);
    if (format_) g_api.avformat_free_context(format_);
    format_ = nullptr;
    if (io_) {
      g_api.av_freep(&io_->buffer);
      g_api.avio_context_free(&io_);
    }
    header_ = false;
  }

  const Setup setup_;
  AVFormatContext* format_ = nullptr;
  AVIOContext* io_ = nullptr;
  AVCodecContext* sound_ = nullptr;
  AVCodecContext* picture_ = nullptr;
  AVStream* soundStream_ = nullptr;
  AVStream* pictureStream_ = nullptr;
  AVFrame* samples_ = nullptr;
  AVFrame* image_ = nullptr;
  SwsContext* scale_ = nullptr;
  bool header_ = false;
  std::chrono::steady_clock::time_point started_;
  std::mutex mutex_;
  std::string bytes_;  // (under mutex_)
  std::atomic<bool> stop_{false}, paused_{false};
  std::thread thread_;
};

}  // namespace

bool Recorder::CanRecord(bool picture) {
  return LoadFfmpeg() && g_api.avcodec_find_encoder_by_name("libopus") && (!picture || g_api.avcodec_find_encoder_by_name("libvpx"));
}

std::unique_ptr<Recorder> Recorder::Start(const Setup& setup) {
  if (!CanRecord(setup.picture != nullptr) || (!setup.sound && !setup.picture) || (setup.ogg && setup.picture)) return nullptr;
  auto recorder = std::make_unique<FfmpegRecorder>(setup);
  if (!recorder->Open()) return nullptr;
  return recorder;
}

}  // namespace solar::media
