/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "solar/media/Hardware.h"

// Video decoding on the card for a page, over a connection of its own between the page's process and the GPU's. The GPU's process does not trust the page (what is read is checked, and
// the streams go to the card's driver inside the GPU's sandbox); each request is answered before the next is sent.
namespace solar::gui {

// The GPU's side: serves one page's connection until it ends. `fd` is taken over.
void ServeVideo(int fd);

// The page's side. `fd` is taken over.
media::HardwareDecoderFactory MakeRemoteVideoDecoderFactory(int fd);

}  // namespace solar::gui
