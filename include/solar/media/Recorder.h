/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "solar/media/Player.h"

// What a MediaRecorder writes: live sound (Opus) and pictures (VP8) encoded by FFmpeg into WebM or Ogg, as one stream of bytes that can be taken a piece at a time.
namespace solar::media {

class Recorder {
 public:
  struct Setup {
    uint32_t sound = 0;                    // a live sound's stream number (AudioGraph.h), 0: none
    std::shared_ptr<VideoSource> picture;  // null: none
    bool ogg = false;                      // else WebM
    int audioBitsPerSecond = 0, videoBitsPerSecond = 0;  // 0: the usual
  };
  // Records on a thread of its own from now on. Null where FFmpeg or an encoder is missing.
  static std::unique_ptr<Recorder> Start(const Setup& setup);
  // Whether the encoders are there.
  static bool CanRecord(bool picture);
  virtual ~Recorder() = default;
  // The bytes written since the last call.
  virtual std::string Take() = 0;
  // What is paused is left out: the recording goes on from where it was.
  virtual void Pause(bool paused) = 0;
  // Ends the recording and gives the rest of its bytes.
  virtual std::string Finish() = 0;
};

}  // namespace solar::media
