/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/media/FfmpegApi.h"
#include "solar/media/Hardware.h"
#include "solar/media/Player.h"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace solar::media {

FfmpegApi g_api;

namespace {

#define SOLAR_STR2(x) #x
#define SOLAR_STR(x) SOLAR_STR2(x)

// The name a platform gives a shared library of one major version.
std::string LibraryName(const char* base, int major) {
#if defined(_WIN32)
  return std::string(base) + "-" + std::to_string(major) + ".dll";
#elif defined(__APPLE__)
  return std::string("lib") + base + "." + std::to_string(major) + ".dylib";
#else
  return std::string("lib") + base + ".so." + std::to_string(major);
#endif
}

void* Open(const std::string& name) {
#if defined(_WIN32)
  return reinterpret_cast<void*>(LoadLibraryA(name.c_str()));
#else
  return dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void* Symbol(void* library, const char* name) {
#if defined(_WIN32)
  return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
  return dlsym(library, name);
#endif
}

bool Load() {
  struct Library {
    const char* base;
    int major;
    void* handle;
  } libraries[] = {
      {"avutil", LIBAVUTIL_VERSION_MAJOR, nullptr},     {"swresample", LIBSWRESAMPLE_VERSION_MAJOR, nullptr}, {"swscale", LIBSWSCALE_VERSION_MAJOR, nullptr},
      {"avcodec", LIBAVCODEC_VERSION_MAJOR, nullptr},   {"avformat", LIBAVFORMAT_VERSION_MAJOR, nullptr},
  };
  for (Library& library : libraries) {
    library.handle = Open(LibraryName(library.base, library.major));
    if (!library.handle) return false;
  }
  auto find = [&](const char* base) -> void* {
    for (const Library& library : libraries) {
      if (std::string(library.base) == base) return library.handle;
    }
    return nullptr;
  };
  bool good = true;
#define X(lib, name)                                                          \
  g_api.name = reinterpret_cast<decltype(g_api.name)>(Symbol(find(#lib), #name)); \
  if (!g_api.name) good = false;
  SOLAR_FFMPEG_FUNCTIONS(X)
#undef X
  return good;
}

}  // namespace

bool LoadFfmpeg() {
  static std::once_flag once;
  static bool loaded = false;
  std::call_once(once, [] { loaded = Load(); });
  return loaded;
}

namespace {
std::atomic<bool> g_planarFrames{false};
}  // namespace

namespace {
HardwareDecoderFactory& CardFactory() {
  static HardwareDecoderFactory factory;
  return factory;
}
}  // namespace

void SetHardwareDecoderFactory(HardwareDecoderFactory factory) { CardFactory() = std::move(factory); }
std::unique_ptr<HardwareDecoder> MakeHardwareDecoder(const AVCodecParameters& parameters, AVRational timeBase) {
  // (The card's pictures are for a drawer that has the card: without one, converting them would cost what they saved.)
  return CardFactory() && PlanarFrames() ? CardFactory()(parameters, timeBase) : nullptr;
}

void SetPlanarFrames(bool planar) { g_planarFrames = planar; }
bool PlanarFrames() { return g_planarFrames; }

void DescribeColors(const AVFrame& from, VideoFrame& to) {
  // (What does not say is taken as high definition is made, or as standard definition was.)
  to.matrix = from.colorspace == AVCOL_SPC_BT709 ? VideoFrame::Matrix::Bt709
              : from.colorspace == AVCOL_SPC_BT2020_NCL || from.colorspace == AVCOL_SPC_BT2020_CL ? VideoFrame::Matrix::Bt2020
              : from.colorspace == AVCOL_SPC_UNSPECIFIED && from.height >= 720 ? VideoFrame::Matrix::Bt709
                                                                               : VideoFrame::Matrix::Bt601;
  to.fullRange = from.color_range == AVCOL_RANGE_JPEG || from.format == AV_PIX_FMT_YUVJ420P;
}

void SetSourceColors(SwsContext* sws, VideoFrame::Matrix matrix, bool fullRange) {
  const int space = matrix == VideoFrame::Matrix::Bt709 ? SWS_CS_ITU709 : matrix == VideoFrame::Matrix::Bt2020 ? SWS_CS_BT2020 : SWS_CS_ITU601;
  g_api.sws_setColorspaceDetails(sws, g_api.sws_getCoefficients(space), fullRange ? 1 : 0, g_api.sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
}

const uint8_t* VideoFrame::Bgra() const {
  if (width <= 0 || height <= 0 || (!held && pixels.size() != Bytes(format, width, height))) return nullptr;
  if (format == Format::Bgra) return pixels.data();
  std::call_once(convert_, [this] {
    if (!LoadFfmpeg()) return;
    std::vector<uint8_t> brought;
    if (held && (!held->Read(brought) || brought.size() != Bytes(format, width, height))) return;
    const std::vector<uint8_t>& planes = held ? brought : pixels;
    SwsContext* sws = g_api.sws_getCachedContext(nullptr, width, height, format == Format::Nv12 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P, width, height, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws) return;
    SetSourceColors(sws, matrix, fullRange);
    const bool nv12 = format == Format::Nv12;
    const int half = (width + 1) / 2;
    const uint8_t* u = planes.data() + static_cast<size_t>(width) * height;
    const uint8_t* from[4] = {planes.data(), u, nv12 ? nullptr : u + static_cast<size_t>(half) * ((height + 1) / 2), nullptr};
    const int fromStride[4] = {width, nv12 ? half * 2 : half, nv12 ? 0 : half, 0};
    converted_.resize(Bytes(Format::Bgra, width, height));
    uint8_t* to[4] = {converted_.data(), nullptr, nullptr, nullptr};
    const int toStride[4] = {width * 4, 0, 0, 0};
    g_api.sws_scale(sws, from, fromStride, 0, height, to, toStride);
    g_api.sws_freeContext(sws);
  });
  return converted_.empty() ? nullptr : converted_.data();
}

}  // namespace solar::media
