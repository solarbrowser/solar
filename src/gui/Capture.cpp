/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/Capture.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include <SDL3/SDL.h>

namespace solar::gui {

namespace {

bool CameraSystem() {
  static const bool ready = SDL_InitSubSystem(SDL_INIT_CAMERA);
  return ready;
}

bool SoundSystem() {
  static const bool ready = SDL_InitSubSystem(SDL_INIT_AUDIO);
  return ready;
}

class SdlMicrophone final : public MicrophoneCapture {
 public:
  SdlMicrophone(SDL_AudioStream* stream, std::function<void(const std::string&)> sound, std::function<void()> ended)
      : stream_(stream), sound_(std::move(sound)), ended_(std::move(ended)), thread_([this] { Run(); }) {}
  ~SdlMicrophone() override {
    stop_ = true;
    thread_.join();
    SDL_DestroyAudioStream(stream_);
  }

 private:
  void Run() {
    float heard[4800];
    std::string bytes;
    while (!stop_) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      const int got = SDL_GetAudioStreamData(stream_, heard, sizeof(heard));
      if (got < 0) break;
      if (got == 0) continue;
      bytes.assign(reinterpret_cast<const char*>(heard), static_cast<size_t>(got));
      sound_(bytes);
    }
    if (!stop_ && ended_) ended_();
  }

  SDL_AudioStream* stream_;
  std::function<void(const std::string&)> sound_;
  std::function<void()> ended_;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

class SdlCamera final : public CameraCapture {
 public:
  SdlCamera(SDL_Camera* camera, int width, int height, std::function<void(int, int, const std::string&)> picture, std::function<void()> ended)
      : camera_(camera), width_(width), height_(height), picture_(std::move(picture)), ended_(std::move(ended)), thread_([this] { Run(); }) {}
  ~SdlCamera() override {
    stop_ = true;
    thread_.join();
    SDL_CloseCamera(camera_);
  }

 private:
  void Run() {
    std::string pixels;
    while (!stop_) {
      // (The system may ask the user itself, by a portal: nothing comes until it has said.)
      if (SDL_GetCameraPermissionState(camera_) == SDL_CAMERA_PERMISSION_STATE_DENIED) break;
      Uint64 stamp = 0;
      SDL_Surface* frame = SDL_AcquireCameraFrame(camera_, &stamp);
      if (!frame) {
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
        continue;
      }
      const auto now = std::chrono::steady_clock::now();
      if (now - last_ < std::chrono::milliseconds(32)) {
        SDL_ReleaseCameraFrame(camera_, frame);
        continue;
      }
      last_ = now;
      // (ARGB8888 is B, G, R, A in memory on the machines there are. A camera may only have sizes far above what was asked for: they are made smaller here.)
      SDL_Surface* converted = SDL_ConvertSurface(frame, SDL_PIXELFORMAT_ARGB8888);
      const double fit = converted ? std::min({1.0, static_cast<double>(width_) / converted->w, static_cast<double>(height_) / converted->h}) : 1.0;
      if (fit < 1.0) {
        SDL_Surface* smaller = SDL_ScaleSurface(converted, std::max(1, static_cast<int>(converted->w * fit + 0.5)), std::max(1, static_cast<int>(converted->h * fit + 0.5)), SDL_SCALEMODE_LINEAR);
        SDL_DestroySurface(converted);
        converted = smaller;
      }
      if (converted) {
        const size_t row = static_cast<size_t>(converted->w) * 4;
        pixels.resize(row * static_cast<size_t>(converted->h));
        for (int y = 0; y < converted->h; ++y) std::memcpy(pixels.data() + row * static_cast<size_t>(y), static_cast<const char*>(converted->pixels) + converted->pitch * y, row);
        picture_(converted->w, converted->h, pixels);
        SDL_DestroySurface(converted);
      }
      SDL_ReleaseCameraFrame(camera_, frame);
    }
    if (!stop_ && ended_) ended_();
  }

  SDL_Camera* camera_;
  int width_, height_;
  std::chrono::steady_clock::time_point last_;
  std::function<void(int, int, const std::string&)> picture_;
  std::function<void()> ended_;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

}  // namespace

std::vector<CaptureDevice> Cameras() {
  std::vector<CaptureDevice> out;
  if (!CameraSystem()) return out;
  int count = 0;
  SDL_CameraID* ids = SDL_GetCameras(&count);
  for (int i = 0; ids && i < count; ++i) {
    const char* name = SDL_GetCameraName(ids[i]);
    out.push_back({std::to_string(ids[i]), name ? name : "Camera"});
  }
  SDL_free(ids);
  return out;
}

std::unique_ptr<CameraCapture> CameraCapture::Start(const std::string& device, int width, int height, std::function<void(int, int, const std::string&)> picture, std::function<void()> ended) {
  if (!CameraSystem()) return nullptr;
  int count = 0;
  SDL_CameraID* ids = SDL_GetCameras(&count);
  SDL_CameraID chosen = 0;
  for (int i = 0; ids && i < count; ++i) {
    if (!chosen || std::to_string(ids[i]) == device) chosen = ids[i];
  }
  SDL_free(ids);
  if (!chosen) return nullptr;
  // Of what the camera has, the size nearest to the one asked for, at 30 a second or what is next below.
  SDL_CameraSpec best{};
  int formats = 0;
  SDL_CameraSpec** specs = SDL_GetCameraSupportedFormats(chosen, &formats);
  long long score = -1;
  for (int i = 0; specs && i < formats; ++i) {
    const double rate = specs[i]->framerate_denominator ? static_cast<double>(specs[i]->framerate_numerator) / specs[i]->framerate_denominator : 0;
    const long long miss = static_cast<long long>(std::abs(specs[i]->width - width) + std::abs(specs[i]->height - height)) * 100 + static_cast<long long>(rate > 30.5 ? rate - 30 : 30 - rate);
    if (score < 0 || miss < score) {
      score = miss;
      best = *specs[i];
    }
  }
  SDL_free(specs);
  SDL_Camera* camera = SDL_OpenCamera(chosen, score >= 0 ? &best : nullptr);
  if (!camera) {
    std::fprintf(stderr, "camera: %s\n", SDL_GetError());
    return nullptr;
  }
  return std::make_unique<SdlCamera>(camera, width, height, std::move(picture), std::move(ended));
}

std::vector<CaptureDevice> Microphones() {
  std::vector<CaptureDevice> out;
  if (!SoundSystem()) return out;
  int count = 0;
  SDL_AudioDeviceID* ids = SDL_GetAudioRecordingDevices(&count);
  for (int i = 0; ids && i < count; ++i) {
    const char* name = SDL_GetAudioDeviceName(ids[i]);
    out.push_back({"m" + std::to_string(ids[i]), name ? name : "Microphone"});
  }
  SDL_free(ids);
  return out;
}

std::unique_ptr<MicrophoneCapture> MicrophoneCapture::Start(const std::string& device, std::function<void(const std::string&)> sound, std::function<void()> ended) {
  if (!SoundSystem()) return nullptr;
  int count = 0;
  SDL_AudioDeviceID* ids = SDL_GetAudioRecordingDevices(&count);
  SDL_AudioDeviceID chosen = SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
  for (int i = 0; ids && i < count; ++i) {
    if ("m" + std::to_string(ids[i]) == device) chosen = ids[i];
  }
  SDL_free(ids);
  if (count <= 0) return nullptr;
  const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, 48000};
  SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(chosen, &spec, nullptr, nullptr);
  if (!stream || !SDL_ResumeAudioStreamDevice(stream)) {
    std::fprintf(stderr, "microphone: %s\n", SDL_GetError());
    if (stream) SDL_DestroyAudioStream(stream);
    return nullptr;
  }
  return std::make_unique<SdlMicrophone>(stream, std::move(sound), std::move(ended));
}

}  // namespace solar::gui
