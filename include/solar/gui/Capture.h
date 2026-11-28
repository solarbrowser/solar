/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// The cameras and microphones, as the window's process has them (SDL's camera and audio APIs: PipeWire or V4L2 on Linux, Media Foundation and WASAPI on Windows, AVFoundation and
// CoreAudio on macOS). A page's process opens none: it is given the pictures and the sound of what the user allowed.
namespace solar::gui {

struct CaptureDevice {
  std::string id, label;
};
std::vector<CaptureDevice> Cameras();
std::vector<CaptureDevice> Microphones();

// A camera that is running, on a thread of its own, until it is destroyed.
class CameraCapture {
 public:
  // `picture` is called on that thread, at most 30 times a second, with B, G, R, A pictures (width * height * 4 bytes) no larger than width by height (the camera's shape kept); `ended` where the camera stops by itself. Null where there is no camera or
  // it cannot be opened; `device` is an id of Cameras(), or empty for the first.
  static std::unique_ptr<CameraCapture> Start(const std::string& device, int width, int height, std::function<void(int, int, const std::string&)> picture, std::function<void()> ended);
  virtual ~CameraCapture() = default;
};

// A microphone that is recording, on a thread of its own, until it is destroyed.
class MicrophoneCapture {
 public:
  // `sound` is called on that thread with what was heard since it last was: mono 32-bit floats, 48000 a second. Null where there is no microphone or it cannot be opened;
  // `device` is an id of Microphones(), or empty for the system's default.
  static std::unique_ptr<MicrophoneCapture> Start(const std::string& device, std::function<void(const std::string&)> sound, std::function<void()> ended);
  virtual ~MicrophoneCapture() = default;
};

}  // namespace solar::gui
