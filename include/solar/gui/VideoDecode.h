/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "solar/media/Hardware.h"

// Video decoding on the card for a page (the pictures are kept in the GPU's process, which is what draws them), over a connection of its own between the page's process and the GPU's. The GPU's process does not trust the page (what is read is checked, and
// the streams go to the card's driver inside the GPU's sandbox); each request is answered before the next is sent.
namespace solar::gui {

// The GPU's side: serves one page's connection until it ends. `fd` is taken over; `token` is the page's, by which its drawing finds the pictures kept for it.
void ServeVideo(int fd, uint64_t token);
// A picture kept for a page, for drawing it (null where there is none of the number).
std::shared_ptr<const media::VideoFrame> HeldFrame(uint64_t token, uint64_t id);
// How many pictures of the card the pages hold here, and their bytes (for SOLAR_GPU_MEMORY).
void HeldFramesSize(size_t& count, size_t& bytes);

// The page's side. `fd` is taken over.
media::HardwareDecoderFactory MakeRemoteVideoDecoderFactory(int fd);

}  // namespace solar::gui
