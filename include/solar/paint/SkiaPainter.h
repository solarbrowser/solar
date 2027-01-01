/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <memory>

#include "solar/paint/DisplayList.h"

class SkCanvas;

namespace solar::paint {

// Runs a display list on a Skia canvas. It keeps what it makes of the fonts (a typeface for each face), so one is made for a page and kept.
class SkiaPainter {
 public:
  SkiaPainter();
  ~SkiaPainter();
  SkiaPainter(const SkiaPainter&) = delete;
  SkiaPainter& operator=(const SkiaPainter&) = delete;

  // Draws the list as the viewport is scrolled by `scrollX`, `scrollY` (the list's own scroll for the first form).
  void Draw(const DisplayList& list, SkCanvas& canvas);
  void Draw(const DisplayList& list, SkCanvas& canvas, double scrollX, double scrollY);
  // What was kept of a page that is left (decoded pictures, typefaces) is let go.
  void Forget();
  // True once after a drawing that let go of pictures the page no longer has (so that whoever holds the GPU's cache can give back their textures).
  bool TakeLetGo();
  // What it keeps of pictures (for SOLAR_MEMORY): how many, the bytes of their decodes (whole and smaller) and of the files they were decoded from.
  void Held(size_t& pictures, size_t& decodedBytes, size_t& encodedBytes) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace solar::paint
