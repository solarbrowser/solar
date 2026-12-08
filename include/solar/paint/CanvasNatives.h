/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "CanvasSurface.h"
#include "solar/dom/Damage.h"
#include "solar/css/Style.h"
#include "solar/dom/Node.h"
#include "solar/web/FetchHost.h"

namespace solar::paint {

// What a realm keeps for its canvases: the surfaces and the decoded images, each by a number the script holds (CanvasNatives.cpp and WebGl.cpp both use it).
struct Natives {
  Natives(Quanta::Context& c, web::FetchHost& h) : ctx(&h.context()), host(&h) {}
  Quanta::Context* ctx;
  web::FetchHost* host;
  std::map<uint32_t, std::shared_ptr<CanvasSurface>> surfaces;
  std::map<uint32_t, sk_sp<SkImage>> images;
  std::map<uint32_t, std::vector<dom::Element*>> elements;
  std::set<uint32_t> queued;
  // Something to do before a surface's picture is made (a WebGL context copies its drawing buffer into the surface), and what to let go of when the realm goes.
  std::map<uint32_t, std::function<void()>> beforePublish;
  std::vector<std::function<void()>> onRelease;
  uint32_t next = 1;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);

  // The picture to draw with. A file is only decoded when it is first drawn: most pictures a page loads never reach a canvas, and as pixels they were most of its memory.
  // A very big one stays a file and is decoded where it is drawn.
  sk_sp<SkImage> Pixels(uint32_t id) {
    const auto found = images.find(id);
    if (found == images.end()) return nullptr;
    sk_sp<SkImage>& image = found->second;
    constexpr int64_t kKeepEncodedAbove = 4 * 1024 * 1024;  // bytes of pixels
    if (image->isLazyGenerated() && static_cast<int64_t>(image->width()) * image->height() * 4 <= kKeepEncodedAbove) {
      if (sk_sp<SkImage> raster = image->makeRasterImage(nullptr)) image = std::move(raster);
    }
    return image;
  }
  // What was drawn is shown a moment later: one task for all of it.
  void Touch(uint32_t id) {
    const auto found = surfaces.find(id);
    if (found == surfaces.end() || !found->second->dirty || queued.count(id)) return;
    queued.insert(id);
    host->config().loop->Post([this, id, alive = alive] {
      if (!*alive) return;
      queued.erase(id);
      const auto surface = surfaces.find(id);
      if (surface == surfaces.end()) return;
      if (const auto before = beforePublish.find(id); before != beforePublish.end()) before->second();
      surface->second->Publish();
      const auto attached = elements.find(id);
      if (attached == elements.end()) return;
      // (An element that was destroyed since -- the collector took it, and its destructor took it out of the registry -- is not touched: this list kept its address only.)
      auto& list = attached->second;
      bool shown = false;
      for (auto at = list.begin(); at != list.end();) {
        if (!CanvasOf(*at)) {
          at = list.erase(at);
          continue;
        }
        shown = true;
        ++at;
      }
      // (The picture is asked of the surface when the list is drawn: nothing of the tree, the styles or the sizes is another, so none is made again for it, only a new frame.)
      if (shown) css::NoteDrawChange();
    });
  }
  void Release() {
    *alive = false;
    for (auto& release : onRelease) release();
    onRelease.clear();
    beforePublish.clear();
    for (auto& [id, list] : elements) for (dom::Element* element : list) DetachCanvas(element);
    elements.clear();
    surfaces.clear();
    images.clear();
  }
};


Natives* NativesOf(Quanta::Context& ctx);

}  // namespace solar::paint
