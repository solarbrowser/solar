/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <memory>

#include "solar/media/Player.h"

struct AVCodecParameters;
struct AVPacket;
struct AVRational;

namespace solar::media {

// A video decoder on the graphics card, wherever that is reached from (the page's process has none: it is the GPU's process's). It takes the packets a software decoder would take; its
// pictures stay where they are decoded (VideoFrame::held) and the player orders and times them as it does any.
class HardwareDecoder {
 public:
  virtual ~HardwareDecoder() = default;
  // `packet` null: the end, what is held is given out. `picture` is called for each picture that came, in order, with its time in the stream's units. False where the card cannot go
  // on: the player goes on in software.
  virtual bool Decode(const AVPacket* packet, const std::function<void(std::shared_ptr<VideoFrame>, int64_t)>& picture) = 0;
  virtual void Flush() = 0;
};

// Null where the card does not decode such a stream.
using HardwareDecoderFactory = std::function<std::unique_ptr<HardwareDecoder>(const AVCodecParameters& parameters, AVRational timeBase)>;
void SetHardwareDecoderFactory(HardwareDecoderFactory factory);
std::unique_ptr<HardwareDecoder> MakeHardwareDecoder(const AVCodecParameters& parameters, AVRational timeBase);

}  // namespace solar::media
