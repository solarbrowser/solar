/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <cstring>
#include <chrono>
#include "solar/css/StyleRecord.h"
#include "solar/layout/Layout.h"
#include "solar/layout/Svg.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <functional>
#include <set>
#include <sstream>

#include "solar/layout/Internal.h"
#include "solar/dom/MediaHook.h"
#include "solar/css/Logical.h"
#include "solar/css/MediaQuery.h"
#include "solar/css/Animation.h"
#include "solar/css/Style.h"
#include "solar/dom/Range.h"

namespace solar::layout {

long g_previewBudget = 0;
void SetPreviewBudget(long elements) { g_previewBudget = elements; }


namespace {

void ScrolledBy(const Tree& tree, const Box* start, bool includeStart, double& dx, double& dy);

// The content boxes of the containers, for the container queries. True if one is not what style was made with.
// What the boxes keep of how they were laid out, which is only for a layout made again: a page that is read and not changed is never laid out again, and these were
// a tenth of its boxes' memory. So the first layout of a document lets go of them, and the second is made from the boxes alone and keeps them.
// But the way each box was laid out in last, the one what is under it is in, is kept: without it the first change made to a page that was read (a click) laid out all of
// it again (48 ms on a feed of 600 posts, 2 ms after), and the store with one way in it is the size it was.
void DropMemos(Box& box) {
  static const bool dropAll = std::getenv("SOLAR_DROP_FIRST_MEMOS") != nullptr;
  if (box.memoStore) {
    Box::MemoStore& store = *box.memoStore;
    const bool keep = !dropAll && box.memoDesc >= 0 && box.MemoValid(box.memoDesc) && !box.memoInconsistent;
    if (keep && box.memoDesc == 1) store.first = *store.Second();
    if (store.extra) {
      store.extra->second.reset();
      // (A table cell's contents stay where its table moved them: that is kept with the way they were laid out in, as long as it is.)
      if (!store.extra->placed && !(keep && store.extra->cellShift != 0)) store.extra.reset();
    }
    if (keep) {
      box.memoDesc = 0;
    } else {
      store.first.valid = false;
      box.memoDesc = -1;
      if (!store.extra) box.memoStore.reset();
    }
  } else {
    box.memoDesc = -1;
  }
  for (auto& child : box.children) DropMemos(*child);
}

// The boxes a damaged tree still holds, and what was worked out of them: what is kept is what is not of its boxes (how far things are scrolled, the room of the scrollbars).
void DropBoxes(Tree& tree) {
  tree.root.reset();
  tree.paintCache.reset();
  tree.hitCache.reset();
  std::vector<Box*>().swap(tree.memoInconsistent);
  std::vector<std::unique_ptr<Box>>().swap(tree.detached);
  tree.overflowCached = false;
  tree.overflowFor = nullptr;
}

bool UpdateContainerSizes(Tree& tree, std::vector<dom::Element*>& changedContainers) {
  bool changed = false;
  const auto walk = [&](auto&& self, const Box& box) -> void {
    if (box.kind == Box::Kind::Block && box.node && box.node->IsElement() && box.style && box.style->sizeContainer) {
      dom::Element* element = static_cast<dom::Element*>(box.node);
      const double w = std::max(0.0, box.width - box.border.Horizontal() - box.padding.Horizontal());
      const double h = std::max(0.0, box.height - box.border.Vertical() - box.padding.Vertical());
      // (A container of inline-size is asked of in the inline axis only: for the other the queries have nothing, and the layout is not made again for it.)
      const bool vertical = box.style->writingMode != WritingMode::HorizontalTb;
      const bool wDiffers = std::fabs(element->X().containerWidth - w) > 0.005, hDiffers = std::fabs(element->X().containerHeight - h) > 0.005;
      if (wDiffers || hDiffers) {
        element->MakeX().containerWidth = w;
        element->MakeX().containerHeight = h;
        if (box.style->sizeContainerBothAxes || (vertical ? hDiffers : wDiffers)) {
          changedContainers.push_back(element);
          changed = true;
        }
      }
    }
    for (const auto& child : box.children) self(self, *child);
  };
  if (tree.root) walk(walk, *tree.root);
  return changed;
}

// content-visibility: auto: the contents matter to the user when the box is near the viewport (within half of it on each side) or has the focus in it.
// True if one is not what the last layout was made with.
bool UpdateContentVisibility(Tree& tree, dom::Document* document, bool& eventsPending) {
  bool changed = false;
  double scrollX = 0, scrollY = 0;
  const auto root = tree.scroll.find(document);
  if (root != tree.scroll.end()) {
    scrollX = root->second.first;
    scrollY = root->second.second;
  }
  const double left = scrollX - tree.viewportWidth / 2, right = scrollX + tree.viewportWidth * 1.5;
  const double top = scrollY - tree.viewportHeight / 2, bottom = scrollY + tree.viewportHeight * 1.5;
  const auto walk = [&](auto&& self, const Box& box) -> void {
    if (box.kind == Box::Kind::Block && box.node && box.node->IsElement() && box.style && box.style->contentVisibilityAuto) {
      dom::Element* element = static_cast<dom::Element*>(box.node);
      if (element->contentVisibilityReported != (element->contentVisible ? 0 : 1)) eventsPending = true;
      const Rect r = AbsoluteBorderBox(box);
      bool relevant = r.x <= right && r.x + r.width >= left && r.y <= bottom && r.y + r.height >= top;
      for (dom::Node* focus = document->FocusedInView(); focus && !relevant; focus = dom::ParentOf(focus)) relevant = focus == element;
      // A selection with something of the element in it.
      if (!relevant && dom::ParentOf(element)) {
        if (const dom::Range* selection = dom::SelectionRangeOf(document); selection && !selection->Collapsed() && selection->startNode && selection->endNode) {
          uint32_t index = 0;
          for (const dom::Node* n = dom::PreviousSiblingOf(element); n; n = dom::PreviousSiblingOf(n)) ++index;
          relevant = dom::ComparePoints(selection->startNode, selection->startOffset, dom::ParentOf(element), index + 1) < 0 &&
                     dom::ComparePoints(selection->endNode, selection->endOffset, dom::ParentOf(element), index) > 0;
        }
      }
      if (relevant != element->contentVisible) {
        element->contentVisible = relevant;
        changed = true;
      }
    }
    for (const auto& child : box.children) self(self, *child);
  };
  if (tree.root) walk(walk, *tree.root);
  return changed;
}

}  // namespace

namespace {

// (Debugging) The tree made from what the tree before had is the tree made from nothing.
bool SameBoxes(const Box& a, const Box& b, std::string& where) {
  const auto name = [](const Box& x) { return x.element() ? x.element()->localName : std::string(x.anonymous ? "(anonymous)" : x.pseudo.empty() ? "(text)" : x.pseudo.str()); };
  const auto differ = [&](const char* what) {
    if (getenv("SOLAR_VERIFY_DUMP")) {
      for (const Box* x : {&a, &b}) {
        std::fprintf(stderr, "--- %s\n", name(*x).c_str());
        const std::function<void(const Box&, int)> dump = [&](const Box& n, int depth) {
          std::fprintf(stderr, "%*s%s kind=%d y=%.1f h=%.1f inl=%d\n", depth * 2, "", name(n).c_str(), (int)n.kind, n.y, n.height, (int)n.inlineLevel);
          for (const auto& c : n.children) dump(*c, depth + 1);
        };
        for (const auto& c : x->children) dump(*c, 1);
      }
    }
    where = name(a) + " " + what + " (" + std::to_string(a.x) + "," + std::to_string(a.y) + "," + std::to_string(a.width) + "," + std::to_string(a.height) + ") vs (" + std::to_string(b.x) + "," +
            std::to_string(b.y) + "," + std::to_string(b.width) + "," + std::to_string(b.height) + ")";
    return false;
  };
  if (a.kind != b.kind || a.node != b.node || a.anonymous != b.anonymous || a.inlineLevel != b.inlineLevel) return differ("kind");
  // (The deepest box that differs is the one to look at: what is inside is compared first.)
  if (a.children.size() == b.children.size()) {
    for (size_t i = 0; i < a.children.size(); ++i) {
      if (!SameBoxes(*a.children[i], *b.children[i], where)) return false;
    }
  }
  const auto close = [](double p, double q) { return std::fabs(p - q) < 0.001 || (std::isnan(p) && std::isnan(q)); };
  if (!close(a.x, b.x) || !close(a.y, b.y) || !close(a.width, b.width) || !close(a.height, b.height)) return differ("geometry");
  const Edges ea[3] = {a.margin, a.border, a.padding}, eb[3] = {b.margin, b.border, b.padding};
  for (int i = 0; i < 3; ++i) {
    if (!close(ea[i].top, eb[i].top) || !close(ea[i].right, eb[i].right) || !close(ea[i].bottom, eb[i].bottom) || !close(ea[i].left, eb[i].left)) return differ("edges");
  }
  if (!close(a.topPositive, b.topPositive) || !close(a.topNegative, b.topNegative) || !close(a.bottomPositive, b.bottomPositive) || !close(a.bottomNegative, b.bottomNegative) || a.collapsedThrough != b.collapsedThrough) return differ("margins");
  if (!close(a.ownWidth, b.ownWidth) || !close(a.ownHeight, b.ownHeight) || !close(a.R().rubyOver, b.R().rubyOver) || !close(a.R().rubyUnder, b.R().rubyUnder)) return differ("own/ruby");
  if (a.fragments.size() != b.fragments.size()) return differ("fragments");
  for (size_t i = 0; i < a.fragments.size(); ++i) {
    if (!close(a.fragments[i].x, b.fragments[i].x) || !close(a.fragments[i].y, b.fragments[i].y) || !close(a.fragments[i].width, b.fragments[i].width) || !close(a.fragments[i].height, b.fragments[i].height)) return differ("fragment");
  }
  if (a.lines.size() != b.lines.size()) return differ("lines");
  for (size_t i = 0; i < a.lines.size(); ++i) {
    if (a.lines[i].items.size() != b.lines[i].items.size() || !close(a.lines[i].rect.y, b.lines[i].rect.y) || !close(a.lines[i].rect.x, b.lines[i].rect.x) || !close(a.lines[i].rect.width, b.lines[i].rect.width)) return differ("line");
    if (!close(a.lines[i].rect.height, b.lines[i].rect.height) || !close(a.lines[i].baseline, b.lines[i].baseline)) return differ("line height");
    for (size_t k = 0; k < a.lines[i].items.size(); ++k) {
      const Rect& p = a.lines[i].items[k].rect;
      const Rect& q = b.lines[i].items[k].rect;
      if (!close(p.x, q.x) || !close(p.y, q.y) || !close(p.width, q.width) || !close(p.height, q.height)) return differ("line item");
    }
  }
  if (!close(a.baseline, b.baseline)) return differ("baseline");
  if (!close(a.firstBaseline, b.firstBaseline) || !close(a.staticX, b.staticX) || !close(a.staticY, b.staticY) || !close(a.Scrollbar().top, b.Scrollbar().top) || !close(a.Scrollbar().left, b.Scrollbar().left) || !close(a.Scrollbar().right, b.Scrollbar().right) || !close(a.Scrollbar().bottom, b.Scrollbar().bottom)) return differ("baseline/static/scrollbar");
  if (a.style != b.style && (a.style->display != b.style->display)) return differ("display");
  if (a.style && b.style && a.style != b.style && (a.style->color != b.style->color || a.style->backgroundColor != b.style->backgroundColor)) return differ("color");
  if (!close(a.StickyX(), b.StickyX()) || !close(a.StickyY(), b.StickyY()) || !close(a.ShiftX(), b.ShiftX()) || !close(a.ShiftY(), b.ShiftY())) return differ("shift");
  if (a.children.size() != b.children.size()) return differ("children");
  for (size_t i = 0; i < a.children.size(); ++i) {
    if (!SameBoxes(*a.children[i], *b.children[i], where)) return false;
  }
  return true;
}

}  // namespace

Tree* UpdateLayout(Quanta::Context& ctx, dom::Document* document);

namespace {

void VerifyAgainstFresh(Quanta::Context& ctx, dom::Document* document, Tree& tree) {
  Tree fresh;
  fresh.viewportWidth = tree.viewportWidth;  // (with the room the scrollbars took of the tree that is looked at)
  fresh.viewportHeight = tree.viewportHeight;
  LayoutContext lc{ctx, fresh, fresh.viewportWidth, fresh.viewportHeight};
  BuildTree(lc, document, nullptr);
  LayoutRoot(lc);
  fresh.scroll = tree.scroll;
  ApplySticky(fresh);
  std::string where;
  if (!SameBoxes(*tree.root, *fresh.root, where)) std::fprintf(stderr, "VERIFY mismatch: %s\n", where.c_str());
}

}  // namespace

const char* g_layoutCause = "?";
void SetLayoutCause(const char* cause) { g_layoutCause = cause; }
double g_layoutMs = 0;
namespace {
struct LayoutTotals { uint64_t calls = 0; ~LayoutTotals() { if (std::getenv("SOLAR_LAYOUT_DEBUG")) std::fprintf(stderr, "layout total: %.0f ms in %llu real layouts\n", g_layoutMs, (unsigned long long)calls); } } g_totals;
}
double LayoutMillis() { return g_layoutMs; }

namespace {
int g_layoutFrozen = 0;

// Whether the document has a few thousand elements (counted up to there).
bool ManyElements(const dom::Document* document) {
  constexpr int kMany = 2000;
  int count = 0;
  const dom::Node* node = dom::FirstChildOf(document);
  while (node) {
    if (node->IsElement() && ++count >= kMany) return true;
    if (const dom::Node* child = dom::FirstChildOf(node)) { node = child; continue; }
    while (node && node != document && !dom::NextSiblingOf(node)) node = dom::ParentOf(node);
    if (!node || node == document) break;
    node = dom::NextSiblingOf(node);
  }
  return false;
}
}

LayoutFreeze::LayoutFreeze() { ++g_layoutFrozen; }
LayoutFreeze::~LayoutFreeze() { --g_layoutFrozen; }

namespace {

// The boxes of elements whose animation changed only how they are drawn are given the style they draw with now (opacity, transform, its background color); what else is read at
// paint time is read from the style then. False when a box is of a kind that is not for this (its style makes a stacking context or a containing block differently now).
bool RefreshDrawn(Quanta::Context& ctx, dom::Document* document, Tree& tree, const std::vector<dom::Document::DrawAnimated>& entries) {
  // (Every style is read before any box is touched: reading one can ask a container's size, which lays out again and takes the boxes away.)
  std::vector<std::shared_ptr<const BoxStyle>> styles(entries.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    if (BoxesOf(tree, entries[i].element).empty()) continue;
    styles[i] = ReadStyle(ctx, entries[i].element, entries[i].pseudo);
    if (!styles[i] || document->layoutTree.get() != &tree) return false;
  }
  for (size_t i = 0; i < entries.size(); ++i) {
    const dom::Document::DrawAnimated& entry = entries[i];
    const std::shared_ptr<const BoxStyle>& fresh = styles[i];
    if (!fresh) continue;
    for (Box* box : BoxesOf(tree, entry.element)) {
      if (box->pseudo != entry.pseudo) continue;  // (the boxes of the element are not the ones of its pseudo-elements)
      if (!box->style) return false;
      if (box->style->containsPositioned != fresh->containsPositioned || box->style->stackingContext != fresh->stackingContext) return false;
      const auto patched = [&](const BoxStyle& old) {
        auto copy = std::make_shared<BoxStyle>(old);
        copy->opacity = fresh->opacity;
        copy->filtered = fresh->filtered;
        copy->clipPath = fresh->clipPath;
        copy->transform = fresh->transform;
        copy->translate = fresh->translate;
        copy->rotate = fresh->rotate;
        copy->scale = fresh->scale;
        copy->backgroundColor = fresh->backgroundColor;
        return copy;
      };
      auto copy = patched(*box->style);
      if (box->style->physicalStyle) copy->physicalStyle = patched(*box->style->physicalStyle);
      box->style = std::move(copy);
    }
  }
  return true;
}

}  // namespace

Tree* UpdateLayout(Quanta::Context& ctx, dom::Document* document) {
  if (dom::g_refreshControls && g_layoutFrozen == 0) dom::g_refreshControls(document);
  if (g_layoutFrozen > 0 && document->layoutTree && document->layoutTree->root) return document->layoutTree.get();
  struct ClearKept {
    ~ClearKept() { ClearPreparedText(); }  // (what was kept of inline contents is for one layout: see Inline.cpp)
  } clearKept;
  struct Timing {
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    int& depth;
    ~Timing() { if (--depth == 0) g_layoutMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(); }
  };
  static int layoutDepth = 0;
  ++layoutDepth;
  Timing timing{std::chrono::steady_clock::now(), layoutDepth};
  // Layout works on the tree as it was committed; what script changes while it works is for the next frame.
  dom::CommittedViewScope view;
  css::MediaEnvironment environment = css::EnvironmentFor(document);
  // The viewport of a frame is the room its element has, which is whatever style says of it.
  if (dom::Element* frame = document->frameElement; frame && frame->nodeDocument && frame->nodeDocument != document) {
    static int depth = 0;
    if (depth < 8) {
      ++depth;
      Tree* outer = UpdateLayout(ctx, frame->nodeDocument);
      --depth;
      // (None when the document around is being laid out now, and asked again from a script of this one: its size is what it was, and the boxes are not there to read.)
      if (outer) for (const Box* b : BoxesOf(*outer, frame)) {
        if (b->kind != Box::Kind::Block) continue;
        environment.width = std::max(0.0, b->width - b->border.Horizontal() - b->padding.Horizontal());
        environment.height = std::max(0.0, b->height - b->border.Vertical() - b->padding.Vertical());
        if (environment.width != document->frameViewportWidth || environment.height != document->frameViewportHeight) {
          document->frameViewportWidth = environment.width;
          document->frameViewportHeight = environment.height;
          // (Told from a task: no script runs from inside layout.)
          if (Quanta::Embed::Realm* realm = document->realm) realm->EnqueueTask("resize", [realm] { realm->Evaluate("dispatchEvent(new Event(\"resize\"))", "resize"); });
        }
        break;
      }
    }
  }
  const auto versionNow = [&] {
    uint64_t v = (((dom::DocumentVersion() * 1000003 + css::StyleVersion()) * 1000003 + css::LayoutAnimationVersion()) * 1000003 + dom::StateVersion()) * 1000003 + static_cast<uint64_t>(environment.width * 7 + environment.height);
    // What is relevant to the user of content-visibility: auto depends on the focus and the selection.
    if (document->contentVisibilityAutoSeen) {
      v = v * 1000003 + reinterpret_cast<uintptr_t>(document->focusedElement);
      if (const dom::Range* selection = dom::SelectionRangeOf(document)) {
        v = v * 1000003 + reinterpret_cast<uintptr_t>(selection->startNode) + selection->startOffset * 31;
        v = v * 1000003 + reinterpret_cast<uintptr_t>(selection->endNode) + selection->endOffset * 37;
      }
    }
    return v;
  };
  // What animations changed only in how elements are drawn is given to the boxes there are, without a layout; when the tree is not good as it is (or a box cannot take it),
  // the pending elements are let go and layout is made.
  if (!document->drawAnimated.empty()) {
    std::vector<dom::Document::DrawAnimated> pending = std::move(document->drawAnimated);
    document->drawAnimated.clear();
    Tree* current = document->layoutTree.get();
    if (current && current->root && current->builtFor == versionNow() && !current->damaged) {
      if (!RefreshDrawn(ctx, document, *current, pending)) css::NoteAnimatedStyleChange(true, false);  // (a box that cannot: layout is made again)
    }
  }
  if (document->layoutTree && document->layoutTree->builtFor == versionNow() && document->layoutTree->root && (!document->layoutTree->truncated || g_previewBudget > 0)) return document->layoutTree.get();
  // (What script or a frame asks, not what a style asks for the size of a container.)
  if (css::StyleRecording() && layoutDepth == 1 && std::strcmp(g_layoutCause, "style-hook") != 0) css::RecordLayout(document, g_layoutCause);
  static std::set<const dom::Document*> inside;
  // (Asked for again while it is being made, from a style that needs the size of a container: what is there is answered.)
  if (inside.count(document)) return document->layoutTree && !document->layoutTree->damaged ? document->layoutTree.get() : nullptr;
  inside.insert(document);
  // (A tree is as good as the version it was begun at: what changes while it is made — animations are brought up to date by asking for the style — makes it old.)
  const uint64_t versionAtStart = versionNow();
  std::shared_ptr<Tree> tree;
  const std::shared_ptr<Tree> previous = document->layoutTree;
  // The styles that depend on the size of containers are made from the sizes of the last pass; layout is done again until they stop changing.
  bool eventsPending = false;
  bool containersEverChanged = false;  // (for css::NoteSizingEffect)
  // The strict way (a box is left as it was only when the way it was laid out last is the way it is asked now) is for the boxes a layout found unsettled, for the rest of that layout: the
  // flags were kept for good, and a page whose cards were measured in two ways once (a flex row that measures its items and then stretches them) laid out every box of them again at each
  // change of the page, from a text of a card (77 ms in a thousand cards) to the class of a block (79): without them 5 and 3.
  static const bool keepStrict = std::getenv("SOLAR_KEEP_STRICT") != nullptr;
  // (Only after a layout that made a box strict, or the one after it: otherwise there is no flag to let go of, and the walk was a twelfth of a small change.)
  static const bool walkAlways = std::getenv("SOLAR_STRICT_WALK_ALWAYS") != nullptr;
  const bool strictRecent = document->layoutStrictRecent != 0 || walkAlways;
  document->layoutStrictRecent = static_cast<uint8_t>((document->layoutStrictRecent << 1) & 3);
  if (!keepStrict && strictRecent && previous && previous->root) {
    // (A box that was made strict by the last layout stays so for this one; a box that was strict before that is not, unless the last layout found it unsettled again.)
    const auto walk = [&](auto&& self, Box& box) -> void {
      if (box.memoStrictFresh) box.memoStrictFresh = false;
      else box.memoStrict = false;
      if (box.node && box.node->IsElement()) {
        dom::Element* element = static_cast<dom::Element*>(box.node);
        if (element->layoutMemoStrictFresh) element->layoutMemoStrictFresh = false;
        else element->layoutMemoStrict = false;
      }
      for (auto& child : box.children) self(self, *child);
    };
    walk(walk, *previous->root);
  }
  bool passReuseOff = false;  // (while an animation of sizes runs, every style is made again after a pass)
  std::shared_ptr<Tree> passBefore;  // the tree of the pass before in this layout: the boxes of what did not change in the styles after it are kept
  for (int pass = 0; pass < 5; ++pass) {
    passBefore = tree;
    tree = std::make_shared<Tree>();
    tree->keepScrollbars = pass > 0;
    double barWidth = 0, barHeight = 0;
    css::ViewportAuto autos;
    const auto v0 = std::chrono::steady_clock::now();
    css::ViewportScrollbars(ctx, document, barWidth, barHeight, &autos);
    if (std::getenv("SOLAR_LAYOUT_DEBUG")) std::fprintf(stderr, "  viewport scrollbars %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - v0).count());
    // An overflow of auto has a scrollbar when the contents overflow: the layout is done again with the room it takes.
    // (Where the page had a scrollbar the last time it was laid out, it is laid out with it: that is what it comes to nearly always, and a layout without it that
    // has to be done again with it was a second layout of every change of a page that is long.)
    double extraWidth = 0, extraHeight = 0;
    bool seeded = false;
    if (pass == 0 && previous && autos.thickness > 0 && (previous->extraWidth > 0 || previous->extraHeight > 0) && !std::getenv("SOLAR_NO_SEED_SCROLLBARS")) {
      extraWidth = autos.y && barWidth == 0 ? previous->extraWidth : 0;
      extraHeight = autos.x && barHeight == 0 ? previous->extraHeight : 0;
      seeded = extraWidth > 0 || extraHeight > 0;
    }
    // The first layout of a page has no last time to go by. A page of thousands of elements is longer than the window nearly always, so it is begun with the
    // vertical scrollbar: a long page was laid out twice from nothing (the second time with the scrollbar), which was a third of its first layout. A guess that is
    // wrong is what every long page cost before (the layout is made again without it).
    if (pass == 0 && !seeded && !(previous && previous->root) && autos.y && barWidth == 0 && autos.thickness > 0 && ManyElements(document) && !std::getenv("SOLAR_NO_SEED_SCROLLBARS")) {
      extraWidth = autos.thickness;
      seeded = true;
    }
    std::shared_ptr<Tree> attemptBefore;  // the tree of the attempt before, with other room for the scrollbars: its boxes are taken over (the styles are the same)
    static const bool noAttemptReuse = std::getenv("SOLAR_NO_ATTEMPT_REUSE") != nullptr;
    for (int attempt = 0;; ++attempt) {
      if (attempt > 0) attemptBefore = tree, tree = std::make_shared<Tree>(), tree->keepScrollbars = pass > 0;
      tree->viewportWidth = environment.width - barWidth - extraWidth;
      tree->viewportHeight = environment.height - barHeight - extraHeight;
      LayoutContext lc{ctx, *tree, tree->viewportWidth, tree->viewportHeight};
      const auto t0 = std::chrono::steady_clock::now();
      Tree* const reuseFrom = attempt == 0 && pass == 0 && previous && previous->root ? previous.get() : (attempt == 0 && pass > 0 && passBefore && passBefore->root && !passReuseOff && !std::getenv("SOLAR_NO_PASS_REUSE") ? passBefore.get() :
        (attempt > 0 && attemptBefore && attemptBefore->root && !attemptBefore->strictMemo && !noAttemptReuse ? attemptBefore.get() : nullptr));
      // The first layout of a document keeps nothing for the layouts after it (see DropMemos).
      tree->firstLayout = !document->layoutTree || document->layoutTree->truncated;
      tree->paintFrom = reuseFrom && reuseFrom == previous.get() ? previous->serial : 0;
      if (tree->paintFrom) tree->overflowPartsBefore = previous->overflowParts;
      BuildTree(lc, document, reuseFrom);
      // What is left of a tree whose boxes were taken over is nobody's: nothing reads a damaged tree, and its boxes (with their lines and glyphs) were held
      // through the whole layout of the new one, two trees of a page at once where every style changed (a font size: 352 MB at the peak of a long article).
      if (reuseFrom && reuseFrom->damaged) DropBoxes(*reuseFrom);
      const auto t1 = std::chrono::steady_clock::now();
      LayoutRoot(lc);
      // A box that was given back its size from one way it was laid out, and was left with what is under it as another way left it, and was not asked in that other way after: it
      // is marked (it is left as it was only in the way its contents are in from then on), and the layout is made once more on the same tree, where those boxes lay out what is under
      // them as they are asked. (Should something still be unsettled, it is made once more without boxes kept from before and with none left as they were in another way.)
      const auto unsettledBoxes = [&]() -> std::vector<Box*> {
        std::vector<Box*> out;
        for (Box* b : tree->memoInconsistent) {
          if (b->memoInconsistent) out.push_back(b);
        }
        return out;
      };
      int rounds = 0, inPlaceRounds = 0;
      for (;;) {
        std::vector<Box*> unsettled = unsettledBoxes();
        if (unsettled.empty()) break;
        static const bool debugMemo = std::getenv("SOLAR_LAYOUT_DEBUG") != nullptr;
        if (debugMemo) std::fprintf(stderr, "  layout made again: %zu boxes left unsettled (round %d)\n", unsettled.size(), rounds);
        if (++rounds > 8) {
          if (debugMemo) std::fprintf(stderr, "  layout made again from the start\n");
          tree = std::make_shared<Tree>();
          tree->keepScrollbars = pass > 0;
          tree->strictMemo = true;
          tree->viewportWidth = environment.width - barWidth - extraWidth;
          tree->viewportHeight = environment.height - barHeight - extraHeight;
          LayoutContext strict{ctx, *tree, tree->viewportWidth, tree->viewportHeight};
          BuildTree(strict, document, nullptr);
          LayoutRoot(strict);
          break;
        }
        // A box left so is laid out again where it is, as it was last asked (the way whose size it was given): what is under it is then laid out that way too. Not an
        // anonymous one (the lines of a block that also has blocks in it, laid out again alone, were left where the block's lines were laid out from another way); not one
        // with something under it that is placed by a box around it, or in another writing mode, or sticky, nor one in another writing mode than the page's (what is under it
        // is turned into the physical frame by the boxes around it); nor one whose layout comes to another size than that way's. (The boxes around it are as they are: a
        // round laid out from the root, where they were left as they were, would not reach it, and it would be left with its size from one way and what is under it from
        // the other.)
        static const bool noInPlace = std::getenv("SOLAR_NO_SETTLE_IN_PLACE") != nullptr;
        std::vector<Box*> stillUnsettled;
        for (Box* b : unsettled) {
          if (!b->memoInconsistent) continue;  // (a box can be in the list more than once: settled the first time)
          bool settled = false;
          const int asked = b->memoDesc >= 0 ? 1 - b->memoDesc : -1;
          const LayoutMemo* way = asked >= 0 ? b->MemoAt(asked) : nullptr;
          bool horizontal = true;
          for (const Box* p = b; p; p = p->parent) horizontal = horizontal && p->Mode() == WritingMode::HorizontalTb && !p->style->IsMulticol();
          if (!noInPlace && way && way->valid && horizontal && b->kind == Box::Kind::Block && !b->inlineLevel && !b->anonymous && !b->style->IsOutOfFlow() && !b->style->IsFloating() &&
              !(b->FeaturesBelow() & (Box::kOutOfFlow | Box::kVertical | Box::kSticky))) {
            const LayoutMemo key = *way;
            const Coord x = b->x, y = b->y;
            Bfc own;
            LayoutContext one{ctx, *tree, tree->viewportWidth, tree->viewportHeight};
            one.bfc = &own;
            one.forceWidth = key.forceWidth;
            one.forceHeight = key.forceHeight;
            one.availOverride = key.availOverride;
            one.inlineCbHeight = key.inlineCbHeight;
            one.keepOwnFrame = key.keepOwnFrame;
            const bool wasStrict = b->memoStrict;
            b->memoStrict = true;  // (it is not given back the way its contents are not in: it is laid out)
            LayoutBlockLevel(one, *b, key.cbWidth, key.cbHeight, key.shrinkToFit);
            b->memoStrict = wasStrict;
            if (b->memoDesc == asked && !b->memoInconsistent && b->width.v == key.width.v && b->height.v == key.height.v) {
              b->x = x;
              b->y = y;
              ConvertSubtree(*tree, *b);
              settled = true;
            }
          }
          if (!settled) stillUnsettled.push_back(b);
        }
        const bool someSettled = stillUnsettled.size() < unsettled.size();
        unsettled.swap(stillUnsettled);
        if (someSettled) {
          tree->paintFrom = 0;  // (what is under the boxes laid out again is new)
          tree->overflowPartsBefore.reset();
        }
        // (A box laid out again may leave one under it so in turn: they are looked for again, a few times.)
        if (unsettled.empty() || (someSettled && ++inPlaceRounds <= 8)) continue;
        // The others: the boxes around them are laid out again in the round.
        for (Box* b : unsettled) {
          for (Box* p = b->parent; p; p = p->parent) {
            p->InvalidateMemos();
            p->memoDesc = -1;
          }
        }
        // (The boxes under it that were kept for two ways too are as likely to be left so: they are marked now, not one level at each round.)
        std::vector<Box*> stack;
        if (!unsettled.empty()) document->layoutStrictRecent |= 1;
        for (Box* b : unsettled) {
          b->memoStrict = true;
          b->memoStrictFresh = true;
          if (b->node && b->node->IsElement()) {
            static_cast<dom::Element*>(b->node)->layoutMemoStrict = true;
            static_cast<dom::Element*>(b->node)->layoutMemoStrictFresh = true;
          }
          stack.push_back(b);
        }
        while (!stack.empty()) {
          Box* b = stack.back();
          stack.pop_back();
          for (auto& child : b->children) {
            Box* c = child.get();
            if (c->kind != Box::Kind::Block) continue;
            if (!c->memoStrict && c->MemoValid(0) && c->MemoValid(1)) {
              c->memoStrict = true;
              c->memoStrictFresh = true;
              if (c->node && c->node->IsElement()) {
                static_cast<dom::Element*>(c->node)->layoutMemoStrict = true;
                static_cast<dom::Element*>(c->node)->layoutMemoStrictFresh = true;
              }
            }
            stack.push_back(c);
          }
        }
        tree->memoInconsistent.clear();
        tree->paintFrom = 0;  // (a box left as it was in this round may have been laid out anew in the one before)
        tree->overflowPartsBefore.reset();
        LayoutRoot(lc);
      }
      if (std::getenv("SOLAR_LAYOUT_DEBUG")) std::fprintf(stderr, "[%.0f ms] layout pass %d attempt %d [doc %llu style %llu cache %llu author %llu anim %llu state %llu cascades %llu] (%s): build %.1f ms, layout %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count() - 0, pass, attempt, (unsigned long long)dom::DocumentVersion(), (unsigned long long)css::StyleVersion(), (unsigned long long)css::StyleCacheVersion(), (unsigned long long)css::SheetsVersion(), (unsigned long long)css::AnimationVersion(), (unsigned long long)dom::StateVersion(), (unsigned long long)css::BuildCountForDebug(), g_layoutCause, std::chrono::duration<double, std::milli>(t1 - t0).count(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count());
      if (std::getenv("SOLAR_LAYOUT_DEBUG")) std::fprintf(stderr, "  %s\n", css::ValidateStatsForDebug().c_str());
      tree->extraWidth = extraWidth;
      tree->extraHeight = extraHeight;
      if (attempt >= 2 || autos.thickness <= 0 || (!autos.x && !autos.y) || !tree->root) break;
      const Rect overflow = ScrollableOverflow(*tree, *tree->root, document->DocumentElement());
      const bool needY = autos.y && barWidth == 0 && overflow.Bottom() > tree->viewportHeight + 0.01;
      const bool needX = autos.x && barHeight == 0 && overflow.Right() > tree->viewportWidth + 0.01;
      const double wantWidth = needY ? autos.thickness : 0, wantHeight = needX ? autos.thickness : 0;
      if (std::getenv("SOLAR_LAYOUT_DEBUG")) std::fprintf(stderr, "  scrollbars: overflow %.0fx%.0f viewport %.0fx%.0f want %.0f/%.0f had %.0f/%.0f seeded %d\n", overflow.Right(), overflow.Bottom(), tree->viewportWidth, tree->viewportHeight, wantWidth, wantHeight, extraWidth, extraHeight, (int)seeded);
      if (seeded && attempt == 0) {
        // Begun with the room the scrollbars took the time before: it stays, or it is what the contents ask for now (which may be less).
        if (wantWidth == extraWidth && wantHeight == extraHeight) break;
        extraWidth = wantWidth;
        extraHeight = wantHeight;
        continue;
      }
      if (wantWidth <= extraWidth && wantHeight <= extraHeight) break;
      extraWidth = std::max(extraWidth, wantWidth);
      extraHeight = std::max(extraHeight, wantHeight);
    }
    std::vector<dom::Element*> changedContainers;
    const bool containers = document->containerQueriesSeen && UpdateContainerSizes(*tree, changedContainers);
    // (What the scroll position was is kept for the new tree, as the relevance of boxes is worked out from it.)
    if (document->layoutTree) {
      for (const auto& entry : document->layoutTree->scroll) tree->scroll.emplace(entry);
    }
    const bool visibility = document->contentVisibilityAutoSeen && UpdateContentVisibility(*tree, document, eventsPending);
    if (!containers && !visibility) break;
    if (containers) {
      containersEverChanged = true;
      // (While an animation of sizes runs the styles are all made again, as they always were: that is what the animations of containers are looked at in. Otherwise only those that asked of one.)
      if (css::AnyAnimationAffectsSizes()) { css::NoteStyleChange(); passReuseOff = true; }
      else { css::NoteContainerSizesChanged(); css::MarkContainerUsersForRebuild(changedContainers); }
    }
  }
  if (document->containerQueriesSeen && css::AnyAnimationAffectsSizes()) css::NoteSizingEffect(containersEverChanged);
  inside.erase(document);
  // The events of the elements whose contents were skipped or not are sent in a frame of their own.
  if (eventsPending && document->contentVisibilityWake) {
    static bool waking = false;
    if (!waking) {
      waking = true;
      dom::CommittedViewSuspend suspend;  // (script runs on the tree as script sees it)
      Quanta::Embed::Call(ctx, Quanta::Embed::FromObject(document->contentVisibilityWake), Quanta::Embed::Undefined());
      waking = false;
    }
  }
  tree->builtFor = versionAtStart;
  if (document->layoutTree) {
    for (const auto& entry : document->layoutTree->scroll) {
      if (entry.first == document || tree->boxesOf.count(entry.first)) tree->scroll[entry.first] = entry.second;
    }
  }
  ApplySticky(*tree);
  if (tree->firstLayout && tree->root) DropMemos(*tree->root);
  document->layoutTree = tree;
  g_layoutCause = "?";
  ++g_totals.calls;
  if (getenv("SOLAR_VERIFY") && previous && (previous->damaged || getenv("SOLAR_NOREUSE"))) VerifyAgainstFresh(ctx, document, *tree);
  return tree.get();
}

const std::vector<Box*>& BoxesOf(Tree& tree, const dom::Node* node) {
  static const std::vector<Box*> none;
  const auto found = tree.boxesOf.find(node);
  return found == tree.boxesOf.end() ? none : found->second;
}

namespace {

// The box whose border box the coordinates of this box's x and y are in.
const Box* CoordinateParent(const Box& box) {
  const Box* p = box.parent;
  if (box.inlineLevel) {
    while (p && p->kind != Box::Kind::Block) p = p->parent;
  }
  return p;
}

}  // namespace

Rect AbsoluteBorderBox(const Box& box) {
  double x = box.x, y = box.y;
  for (const Box* p = CoordinateParent(box); p; p = CoordinateParent(*p)) {
    x += p->x;
    y += p->y;
  }
  return {x, y, box.width, box.height};
}

namespace {

Rect Origin(const Box& block) {
  Rect r = AbsoluteBorderBox(block);
  return r;
}

}  // namespace

namespace {

// The transforms of a box and the boxes around it, as one matrix in document coordinates; false if none of them is transformed.
bool CumulativeTransform(const Box& box, Matrix& out, const Box* stop = nullptr) {
  // (Asked of every box by the scrollable overflow: the room for the chain is kept, and where a box is — a walk up of its own — is looked for only for one that is transformed.)
  static thread_local std::vector<const Box*> chain;
  chain.clear();
  for (const Box* b = &box; b && b != stop; b = CoordinateParent(*b)) chain.push_back(b);
  std::reverse(chain.begin(), chain.end());
  Matrix total;
  bool any = false;
  for (size_t i = 0; i < chain.size(); ++i) {
    const Box& b = *chain[i];
    if (b.kind != Box::Kind::Block || !b.style) continue;
    const Box* parent = i > 0 ? chain[i - 1] : nullptr;
    Matrix own;
    const bool transformed = TransformOf(b, own);
    // The parent's perspective acts on this box.
    Matrix perspective;
    bool hasPerspective = false;
    if (parent && parent->style && parent->style->perspective != "none") {
      Matrix p;
      if (ParseTransformList("perspective(" + parent->style->perspective.str() + ")", 0, 0, p)) {
        const Rect pabs = AbsoluteBorderBox(*parent);
        double ox = parent->width / 2, oy = parent->height / 2;
        const std::vector<std::string> parts = [&] {
          std::vector<std::string> v;
          std::string word;
          for (char c : parent->style->perspectiveOrigin.str() + " ") { if (c == ' ') { if (!word.empty()) v.push_back(word); word.clear(); } else word += c; }
          return v;
        }();
        const auto px = [&](const std::string& t, double basis, double& out2) {
          char* end = nullptr;
          const double v = std::strtod(t.c_str(), &end);
          if (end == t.c_str()) return;
          out2 = std::string(end) == "%" ? basis * v / 100 : v;
        };
        if (parts.size() >= 2) { px(parts[0], parent->width, ox); px(parts[1], parent->height, oy); }
        Matrix to, back;
        to.m[12] = pabs.x + ox; to.m[13] = pabs.y + oy;
        back.m[12] = -(pabs.x + ox); back.m[13] = -(pabs.y + oy);
        perspective = to * p * back;
        hasPerspective = true;
      }
    }
    if (!transformed && !hasPerspective) continue;
    if (parent && parent->style && !parent->style->preserve3d) {
      // Not preserving 3D: what came before is flattened into the plane.
      total.m[2] = total.m[6] = total.m[8] = total.m[9] = total.m[11] = total.m[14] = 0;
      total.m[10] = 1;
    }
    if (hasPerspective) total = total * perspective;
    if (transformed) {
      const Rect abs = AbsoluteBorderBox(b);
      Matrix to, back;
      to.m[12] = abs.x; to.m[13] = abs.y;
      back.m[12] = -abs.x; back.m[13] = -abs.y;
      total = total * to * own * back;
    }
    any = true;
  }
  out = total;
  return any;
}

}  // namespace

bool TransformBelow(const Box& box, const Box* stop, Matrix& out) { return CumulativeTransform(box, out, stop); }

std::vector<Rect> ClientRects(Tree& tree, dom::Element* element) {
  std::vector<Rect> out;
  for (Box* box : BoxesOf(tree, element)) {
    if (box->kind == Box::Kind::Inline || box->kind == Box::Kind::Text) {
      const Box* container = box->parent;
      while (container && container->kind != Box::Kind::Block) container = container->parent;
      if (!container) continue;
      const Rect origin = Origin(*container);
      for (const Rect& f : box->fragments) out.push_back({origin.x + f.x, origin.y + f.y, f.width, f.height});
    } else if (box->kind == Box::Kind::LineBreak) {
      continue;
    } else if (box->fragments.size() > 1) {
      // A block cut into columns has a piece in each.
      const Rect origin = AbsoluteBorderBox(*box);
      for (const Rect& f : box->fragments) out.push_back({origin.x + f.x, origin.y + f.y, f.width, f.height});
    } else {
      out.push_back(AbsoluteBorderBox(*box));
    }
    // Scrolled ancestors move what is in them -- except a box that is fixed: it stays where it is in the viewport, and only the scrolling of what is its containing block (an ancestor
    // with a transform, say) moves it. (YouTube's page header is fixed and moves itself with a transform as the page scrolls; its rectangle was asked for what the scrolling moved.)
    double dx = 0, dy = 0;
    ScrolledBy(tree, box, false, dx, dy);
    const size_t added = box->kind == Box::Kind::Inline || box->kind == Box::Kind::Text || box->fragments.size() > 1 ? box->fragments.size() : 1;
    Matrix matrix;
    const Box* holder = box;
    if (box->kind != Box::Kind::Block) {
      holder = box->parent;
      while (holder && holder->kind != Box::Kind::Block) holder = holder->parent;
    }
    if (holder && CumulativeTransform(*holder, matrix)) {
      for (size_t i = out.size() - added; i < out.size(); ++i) {
        double xs[4], ys[4];
        matrix.Map(out[i].x, out[i].y, xs[0], ys[0]);
        matrix.Map(out[i].x + out[i].width, out[i].y, xs[1], ys[1]);
        matrix.Map(out[i].x, out[i].y + out[i].height, xs[2], ys[2]);
        matrix.Map(out[i].x + out[i].width, out[i].y + out[i].height, xs[3], ys[3]);
        double l = xs[0], r = xs[0], t = ys[0], b = ys[0];
        for (int k = 1; k < 4; ++k) { l = std::min(l, xs[k]); r = std::max(r, xs[k]); t = std::min(t, ys[k]); b = std::max(b, ys[k]); }
        out[i] = {l, t, r - l, b - t};
      }
    }
    if (dx != 0 || dy != 0) {
      for (size_t i = out.size() - added; i < out.size(); ++i) {
        out[i].x -= dx;
        out[i].y -= dy;
      }
    }
  }
  return out;
}

namespace {

void Dump(const Box& box, int depth, std::ostringstream& out) {
  out << std::string(depth * 2, ' ');
  const char* kind = box.kind == Box::Kind::Block ? (box.inlineLevel ? "atomic" : "block") : box.kind == Box::Kind::Inline ? "inline" : box.kind == Box::Kind::Text ? "text" : "br";
  out << kind;
  if (box.node && box.node->IsElement()) out << " <" << static_cast<const dom::Element*>(box.node)->localName << ">";
  if (box.anonymous) out << " (anonymous)";
  if (box.kind == Box::Kind::Text) {
    out << " \"" << box.processed.str() << "\"";
  } else if (box.kind != Box::Kind::Inline) {
    out << " [" << box.x << "," << box.y << " " << box.width << "x" << box.height << "]";
  }
  if (box.kind == Box::Kind::Inline) {
    for (const Rect& r : box.fragments) out << " {" << r.x << "," << r.y << " " << r.width << "x" << r.height << "}";
  }
  out << "\n";
  for (const Line& line : box.lines) {
    out << std::string(depth * 2 + 2, ' ') << "line [" << line.rect.x << "," << line.rect.y << " " << line.rect.width << "x" << line.rect.height << "] baseline " << line.baseline << "\n";
  }
  for (const auto& c : box.children) Dump(*c, depth + 1, out);
}

}  // namespace

std::string DumpTree(const Tree& tree) {
  std::ostringstream out;
  if (tree.root) Dump(*tree.root, 0, out);
  return out.str();
}

namespace {

std::string Px(double v) {
  if (std::fabs(v) < 1e-9) return "0px";
  char buffer[64];
  std::snprintf(buffer, sizeof buffer, "%.6g", v);
  return std::string(buffer) + "px";
}

}  // namespace

namespace {

std::string Num(double v) {
  if (std::fabs(v) < 5e-7) return "0";
  char buffer[64];
  std::snprintf(buffer, sizeof buffer, "%.6g", v);
  return buffer;
}

}  // namespace

bool UsedValue(Tree& tree, dom::Element* element, const std::string& property, std::string& out) {
  const std::vector<Box*>& boxes = BoxesOf(tree, element);
  if (boxes.empty()) return false;
  Box* box = nullptr;
  for (Box* b : boxes) if (b->kind == Box::Kind::Block) { box = b; break; }
  if (!box) box = boxes[0];
  const bool isInline = box->kind != Box::Kind::Block;  // a non-replaced inline: width and height are not used values
  static const char* const sides[4] = {"top", "right", "bottom", "left"};
  // A min or max size that was an anchor-size() with no anchor is the size it falls back to, or the initial one.
  if (box->R().anchoredStyle && (property == "min-width" || property == "min-height" || property == "max-width" || property == "max-height")) {
    const BoxStyle& given = box->style->Physical();
    const BoxStyle& resolved = box->R().anchoredStyle->Physical();
    const Length& was = property == "min-width" ? given.minWidth : property == "min-height" ? given.minHeight : property == "max-width" ? given.maxWidth : given.maxHeight;
    const Length& now = property == "min-width" ? resolved.minWidth : property == "min-height" ? resolved.minHeight : property == "max-width" ? resolved.maxWidth : resolved.maxHeight;
    if (was.IsAnchor()) {
      const bool isMax = property.rfind("max-", 0) == 0;
      if (now.kind == Length::Kind::Px) out = Px(now.value);
      else if (now.kind == Length::Kind::Percent) out = Num(now.value) + "%";
      else if (now.kind == Length::Kind::None || (isMax && now.IsAuto())) out = "none";
      else out = "0px";
      return true;
    }
  }
  for (int i = 0; i < 4; ++i) {
    const std::string side = sides[i];
    if (property == "margin-" + side) {
      const double v = i == 0 ? box->margin.top : i == 1 ? box->margin.right : i == 2 ? box->margin.bottom : box->margin.left;
      out = Px(v);
      return true;
    }
    if (property == "padding-" + side) {
      // (The room of a scrollbar is in the padding of the box, and not in the padding that was asked for.)
      const double v = i == 0 ? box->padding.top - box->Scrollbar().top : i == 1 ? box->padding.right - box->Scrollbar().right : i == 2 ? box->padding.bottom - box->Scrollbar().bottom : box->padding.left - box->Scrollbar().left;
      out = Px(v);
      return true;
    }
    if (property == side && !isInline && (box->style->position == Position::Absolute || box->style->position == Position::Fixed)) {
      out = Px(AbsoluteInset(*box, i, tree.viewportWidth, tree.viewportHeight));
      return true;
    }
    if (property == side && !isInline && box->style->position == Position::Sticky) {
      // The offsets of a sticky box are as they were given, in pixels (a percentage is of the containing block).
      const Length& given = box->style->Physical().inset[i];
      if (given.IsAuto()) return false;
      // (A percentage is of the content box of the scroll container the box sticks in, or of the viewport.)
      const Box* holder = box->parent;
      while (holder && (holder->kind != Box::Kind::Block || !holder->parent || (holder->style->Physical().overflowX == Overflow::Visible && holder->style->Physical().overflowY == Overflow::Visible))) holder = holder->parent;
      if (holder && !holder->parent) holder = nullptr;
      const double basis = !holder ? (i % 2 == 0 ? tree.viewportHeight : tree.viewportWidth) : (i % 2 == 0 ? holder->height - holder->border.Vertical() - holder->padding.Vertical()
                                                       : holder->width - holder->border.Horizontal() - holder->padding.Horizontal());
      const double v = std::isnan(basis) && given.kind != Length::Kind::Px ? std::nan("") : given.Resolve(std::isnan(basis) ? 0 : basis);
      if (!std::isnan(v)) { out = Px(v); return true; }
      return false;
    }
    if (property == side && (box->style->position == Position::Relative || box->style->position == Position::Sticky)) {
      const bool horizontal = i == 1 || i == 3;
      const double shift = horizontal ? box->ShiftX() : box->ShiftY();
      const bool first = i == 0 || i == 3;  // top and left
      out = Px(first ? shift : -shift);
      return true;
    }
  }
  if ((property == "grid-template-columns" || property == "grid-template-rows") && box->R().gridLines) {
    // The used tracks of a grid container, with the names of the lines.
    const int axis = property == "grid-template-columns" ? 1 : 0;
    const GridLines& g = *box->R().gridLines;
    // A subgrid has the lines of the grid above: its used value is subgrid, and the names of each line it spans.
    if (box->SubgridRead(axis).active) {
      std::string text = "subgrid";
      const size_t lines = box->SubgridRead(axis).sizes.size() + 1;
      for (size_t line = 0; line < lines; ++line) {
        text += " [";
        if (line < g.names[axis].size()) {
          for (size_t k = 0; k < g.names[axis][line].size(); ++k) text += (k ? " " : "") + g.names[axis][line][k];
        }
        text += "]";
      }
      out = text;
      return true;
    }
    // All the tracks, the implicit ones before and after the explicit ones too.
    const size_t before = static_cast<size_t>(g.implicitBefore[axis]);
    const size_t count = g.start[axis].size();
    if (count == 0) return false;
    std::string text;
    const auto names = [&](size_t index) {
      if (index < before) return;
      const size_t line = index - before;
      if (line >= g.names[axis].size() || g.names[axis][line].empty()) return;
      if (!text.empty()) text += ' ';
      text += '[';
      for (size_t k = 0; k < g.names[axis][line].size(); ++k) text += (k ? " " : "") + g.names[axis][line][k];
      text += ']';
    };
    for (size_t i = 0; i < count; ++i) {
      names(i);
      if (!text.empty()) text += ' ';
      text += Px(g.end[axis][i] - g.start[axis][i]);
    }
    names(count);
    out = text;
    return true;
  }
  // A number for the line height is a length once the font size is known; normal stays what it is.
  if (property == "line-height" && !box->style->lineHeight.IsAuto() && box->style->lineHeightNumber >= 0) {
    out = Px(box->style->lineHeight.value);
    return true;
  }
  if (property == "transform") {
    if (isInline || box->style->transform == "none") return false;
    Matrix m;
    if (!ParseTransformList(box->style->transform, box->width, box->height, m)) return false;
    if (m.Is2d()) out = "matrix(" + Num(m.m[0]) + ", " + Num(m.m[1]) + ", " + Num(m.m[4]) + ", " + Num(m.m[5]) + ", " + Num(m.m[12]) + ", " + Num(m.m[13]) + ")";
    else {
      out = "matrix3d(";
      for (int i = 0; i < 16; ++i) out += (i ? ", " : "") + Num(m.m[i]);
      out += ")";
    }
    return true;
  }
  if (property == "min-width" || property == "min-height") {
    const Length& l = property == "min-width" ? box->style->minWidth : box->style->minHeight;
    // (In a flex or grid container an auto minimum size is the content-based one, which stays auto.)
    const Box* parent = box->parent;
    const bool item = parent && parent->style && (parent->style->display == Display::Flex || parent->style->display == Display::InlineFlex ||
                                                  parent->style->display == Display::Grid || parent->style->display == Display::InlineGrid);
    // (In a flex or grid container an auto minimum size is the content-based one, which stays auto.)
    if (l.IsAuto() && !item) { out = "0px"; return true; }
    return false;
  }
  if (isInline) return false;
  if (property == "width") {
    out = Px(box->style->boxSizing == BoxSizing::BorderBox ? box->width : box->ContentWidth() + box->Scrollbar().Horizontal());
    return true;
  }
  if (property == "height") {
    out = Px(box->style->boxSizing == BoxSizing::BorderBox ? box->height : box->ContentHeight() + box->Scrollbar().Vertical());
    return true;
  }
  return false;
}

bool ResolvedHook(Quanta::Context& ctx, dom::Element* element, const std::string& given, const std::string&, std::string& out) {
  if (!element->nodeDocument || !dom::ShadowIncludingRoot(element)->IsDocument()) return false;
  std::string property = given;
  // A logical property is the physical one of the element's writing mode and direction.
  const std::string physical = css::PhysicalOf(given, {css::ComputedValue(ctx, element, "writing-mode"), css::ComputedValue(ctx, element, "direction")});
  if (!physical.empty()) property = physical;
  static const char* const names[] = {"width", "height", "min-width", "min-height", "max-width", "max-height", "margin-top", "margin-right", "margin-bottom", "margin-left", "padding-top",
                                      "padding-right", "padding-bottom", "padding-left", "top", "right", "bottom", "left", "transform", "grid-template-columns", "grid-template-rows", "line-height"};
  bool relevant = false;
  for (const char* n : names) if (property == n) relevant = true;
  if (!relevant) return false;
  // Only a grid container has used tracks: for the rest the computed value is the answer, and no layout is needed to know it.
  if (property == "grid-template-columns" || property == "grid-template-rows") {
    const std::string display = css::ComputedValue(ctx, element, "display");
    if (display != "grid" && display != "inline-grid" && display != "grid-lanes" && display != "inline-grid-lanes") return false;
  }
  Tree* tree = UpdateLayout(ctx, element->nodeDocument);
  return tree && UsedValue(*tree, element, property, out);
}

void LayoutForStyle(Quanta::Context& ctx, dom::Document* document) { UpdateLayout(ctx, document); }

void InstallResolvedHook() {
  css::SetResolvedValueHook(ResolvedHook);
  css::SetLayoutHook(LayoutForStyle);
}

}  // namespace solar::layout

namespace solar::layout {

namespace {

bool Contains(const Rect& r, double x, double y) { return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height; }

bool IsPositionedBox(const Box& b) { return b.style && b.style->position != Position::Static; }

// z-index as a number; auto is 0 for ordering.
int ZOf(const Box& b) {
  const std::string& z = b.style->zIndex;
  if (z == "auto" || z.empty()) return 0;
  return std::atoi(z.c_str());
}

// Boxes in the order they are painted, bottom first, for the stacking context rooted at `root`; with `pseudo`, for a box that is only painted as if it were one (positioned
// without a z-index, a float, an atomic inline), whose positioned descendants belong to the context above.
void PaintOrder(const Box& root, std::vector<const Box*>& out, bool pseudo = false) {
  std::vector<std::pair<int, const Box*>> negative, positive;
  std::vector<const Box*> zero, blocks, floats, inlines;
  const auto place = [&](const Box& c, bool context) {
    const int z = ZOf(c);
    if (z < 0 && context) negative.push_back({z, &c});
    else if (z > 0 && context) positive.push_back({z, &c});
    else zero.push_back(&c);
  };
  // The positioned descendants of a box that is no context of its own.
  const std::function<void(const Box&)> hoist = [&](const Box& b) {
    for (const auto& childPtr : b.children) {
      const Box& c = *childPtr;
      const bool context = IsStackingContext(c);
      if (c.kind == Box::Kind::Block && c.inlineLevel) {
        if (!context) hoist(c);
        continue;
      }
      if (IsPositionedBox(c) || context) place(c, context);
      if (!context) hoist(c);
    }
  };
  const std::function<void(const Box&)> walk = [&](const Box& b) {
    for (const auto& childPtr : b.children) {
      const Box& c = *childPtr;
      const bool context = IsStackingContext(c);
      if (IsPositionedBox(c) || context) {
        if (pseudo) continue;
        place(c, context);
        if (!context) hoist(c);
        continue;
      }
      const bool atomic = c.kind == Box::Kind::Block && c.inlineLevel;
      if (c.style->IsFloating() || atomic) {
        (c.style->IsFloating() ? floats : inlines).push_back(&c);  // an atomic inline paints as a whole
        if (!pseudo) hoist(c);
        continue;
      }
      if (c.kind == Box::Kind::Block) blocks.push_back(&c);
      else inlines.push_back(&c);
      walk(c);
    }
  };
  out.push_back(&root);
  walk(root);
  std::stable_sort(negative.begin(), negative.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::stable_sort(positive.begin(), positive.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  for (const auto& n : negative) PaintOrder(*n.second, out);
  for (const Box* b : blocks) out.push_back(b);
  for (const Box* f : floats) PaintOrder(*f, out, true);
  for (const Box* i : inlines) {
    if (i->kind == Box::Kind::Block) PaintOrder(*i, out, !IsStackingContext(*i));
    else out.push_back(i);
  }
  for (const Box* z : zero) PaintOrder(*z, out, !IsStackingContext(*z));
  for (const auto& p : positive) PaintOrder(*p.second, out);
}

// Whether a point is inside every ancestor's clip.
// How far the scrolling of the boxes around `start` has moved it: a box that is fixed stays where it is in the viewport, and only the scrolling of what is its containing block (an
// ancestor with a transform, say) moves it. (`includeStart`: the scrolling of `start` itself moves what it holds, as the lines of a block.)
void ScrolledBy(const Tree& tree, const Box* start, bool includeStart, double& dx, double& dy) {
  const auto addScroll = [&](const Box* q) {
    if (!q->node) return;
    const auto found = tree.scroll.find(q->node);
    if (found != tree.scroll.end()) { dx += found->second.first; dy += found->second.second; }
  };
  // (A fixed box that is anchored to an element is put where the anchor is in the page, and the page scrolling moves it with the anchor.)
  const auto isFixed = [](const Box* q) { return q->kind == Box::Kind::Block && q->style && q->style->position == Position::Fixed && !q->R().anchoredStyle; };
  for (const Box* p = start; p; p = p->parent) {
    // (What a box scrolls moves what it holds, a fixed box too: it is what is above it that does not move it.)
    if (p != start || includeStart) addScroll(p);
    if (isFixed(p)) {
      for (const Box* q = p->parent; q; q = q->parent) {
        if (q->style && q->style->containsPositioned) {
          for (const Box* r = p->parent; r; r = r->parent) {
            addScroll(r);
            if (r == q) break;
          }
          break;
        }
      }
      break;
    }
  }
}

bool Clipped(Tree& tree, const Box& box, double x, double y) {
  for (const Box* p = box.parent; p; p = p->parent) {
    if (!p->style || p->kind != Box::Kind::Block) continue;
    if (p->style->Physical().overflowX == Overflow::Visible && p->style->Physical().overflowY == Overflow::Visible) continue;
    Rect r = AbsoluteBorderBox(*p);
    double dx = 0, dy = 0;
    ScrolledBy(tree, p, false, dx, dy);
    r.x += p->border.left - dx;
    r.y += p->border.top - dy;
    r.width -= p->border.Horizontal();
    r.height -= p->border.Vertical();
    if (p->style->Physical().overflowX != Overflow::Visible && (x < r.x || x >= r.x + r.width)) return true;
    if (p->style->Physical().overflowY != Overflow::Visible && (y < r.y || y >= r.y + r.height)) return true;
  }
  return false;
}


// ---- Image maps: the area of the map of an image that holds a point (https://html.spec.whatwg.org/multipage/image-maps.html) ----

// The rules for parsing a list of floating-point numbers: a number for each run of what is not a delimiter (a bad one is 0).
std::vector<double> AreaNumbers(const std::string& text) {
  std::vector<double> out;
  size_t i = 0;
  const auto delimiter = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ',' || c == ';'; };
  while (i < text.size()) {
    while (i < text.size() && delimiter(text[i])) ++i;
    if (i >= text.size()) break;
    size_t end = i;
    while (end < text.size() && !delimiter(text[end])) ++end;
    const std::string token = text.substr(i, end - i);
    i = end;
    char* stop = nullptr;
    double value = 0;
    const bool startsLikeNumber = !token.empty() && (std::isdigit(static_cast<unsigned char>(token[0])) || token[0] == '.' || token[0] == '-');
    if (startsLikeNumber) {
      value = std::strtod(token.c_str(), &stop);
      if (stop == token.c_str() || !std::isfinite(value)) value = 0;
    }
    out.push_back(value);
  }
  return out;
}

bool AreaHolds(const dom::Element* area, double x, double y) {
  std::string shape;
  if (const dom::Attr* a = area->FindAttribute("shape")) for (char c : a->Value()) shape += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  std::string coords;
  if (const dom::Attr* a = area->FindAttribute("coords")) coords = a->Value();
  if (shape == "default") return true;
  const std::vector<double> n = AreaNumbers(coords);
  if (shape == "circle" || shape == "circ") return n.size() >= 3 && n[2] >= 0 && (x - n[0]) * (x - n[0]) + (y - n[1]) * (y - n[1]) <= n[2] * n[2];
  if (shape == "poly" || shape == "polygon") {
    if (n.size() < 6) return false;
    int winding = 0;
    const size_t points = n.size() / 2;
    for (size_t i = 0; i < points; ++i) {
      const double ax = n[2 * i], ay = n[2 * i + 1], bx = n[2 * ((i + 1) % points)], by = n[2 * ((i + 1) % points) + 1];
      const double side = (bx - ax) * (y - ay) - (x - ax) * (by - ay);
      if (ay <= y) { if (by > y && side > 0) ++winding; }
      else if (by <= y && side < 0) --winding;
    }
    return winding != 0;
  }
  if (n.size() < 4) return false;
  const double x1 = std::min(n[0], n[2]), x2 = std::max(n[0], n[2]), y1 = std::min(n[1], n[3]), y2 = std::max(n[1], n[3]);
  return x >= x1 && x <= x2 && y >= y1 && y <= y2;
}

const dom::Element* FindMap(const dom::Node* node, const std::string& name) {
  for (const dom::Node* n = node; n; n = dom::NextSiblingOf(n)) {
    if (n->IsElement()) {
      const dom::Element* e = static_cast<const dom::Element*>(n);
      if (e->IsHtml("map")) {
        const dom::Attr* named = e->FindAttribute("name");
        const dom::Attr* id = e->FindAttribute("id");
        if ((named && named->Value() == name) || (!named && id && id->Value() == name)) return e;
      }
    }
    if (const dom::Element* found = FindMap(dom::FirstChildOf(n), name)) return found;
  }
  return nullptr;
}

const dom::Element* FirstAreaHolding(const dom::Node* node, double x, double y) {
  for (const dom::Node* n = node; n; n = dom::NextSiblingOf(n)) {
    if (n->IsElement() && static_cast<const dom::Element*>(n)->IsHtml("area") && AreaHolds(static_cast<const dom::Element*>(n), x, y)) return static_cast<const dom::Element*>(n);
    if (const dom::Element* found = FirstAreaHolding(dom::FirstChildOf(n), x, y)) return found;
  }
  return nullptr;
}

// The area an image with a usemap has at a point of the window, or none.
dom::Element* AreaOfImageAt(const Box& box, double x, double y, double scrollX, double scrollY) {
  if (!box.node || !box.node->IsElement()) return nullptr;
  const dom::Element* image = static_cast<const dom::Element*>(box.node);
  if (!image->IsHtml("img")) return nullptr;
  const dom::Attr* usemap = image->FindAttribute("usemap");
  if (!usemap || usemap->Value().size() < 2 || usemap->Value()[0] != '#') return nullptr;
  const dom::Element* map = FindMap(dom::FirstChildOf(image->nodeDocument), usemap->Value().substr(1));
  if (!map) return nullptr;
  const Rect r = AbsoluteBorderBox(box);
  const double localX = x - (r.x - scrollX + box.border.left + box.padding.left), localY = y - (r.y - scrollY + box.border.top + box.padding.top);
  return const_cast<dom::Element*>(FirstAreaHolding(dom::FirstChildOf(map), localX, localY));
}

// The point of the page that a transform brought to (x, y) of the window, i.e. where the point is in the box before its transform (what is under the pointer is what is drawn there).
// A transform that is not flat is taken for what it does to the plane.
bool UnmapPoint(const Matrix& m, double x, double y, double& ox, double& oy) {
  const double a = m.m[0], b = m.m[1], c = m.m[4], d = m.m[5], e = m.m[12], f = m.m[13];
  const double det = a * d - b * c;
  if (std::fabs(det) < 1e-12) return false;
  ox = (d * (x - e) - c * (y - f)) / det;
  oy = (-b * (x - e) + a * (y - f)) / det;
  return true;
}

}  // namespace

namespace {

// What asking for a point needs of each box that can be hit: the topmost first, each with where it is in the page. Making it walks the whole tree and up
// from every box, so it is kept while the layout and the scrolling are what they were (a page may ask for thousands of points in a row).
struct HitList {
  struct Entry {
    const Box* box;
    Rect rect;          // of a block; of an inline or a text, only the origin its fragments are placed from
    double dx, dy;      // what scrolling adds to a point to bring it to the box
    bool transformed;
    Matrix matrix;
  };
  uint64_t builtFor = 0;
  size_t scrolled = 0;
  std::vector<Entry> entries;
};

size_t ScrollStamp(const Tree& tree) {
  size_t stamp = tree.scroll.size();
  for (const auto& [node, at] : tree.scroll) {
    // (summed: the order of the map is not part of it)
    stamp += std::hash<const void*>()(node) * 31 + std::hash<double>()(at.first) * 17 + std::hash<double>()(at.second);
  }
  return stamp;
}

const HitList& HitListOf(Tree& tree) {
  const size_t stamp = ScrollStamp(tree);
  if (tree.hitCache) {
    const HitList& kept = *static_cast<const HitList*>(tree.hitCache.get());
    if (tree.builtFor != 0 && kept.builtFor == tree.builtFor && kept.scrolled == stamp) return kept;
  }
  auto list = std::make_shared<HitList>();
  list->builtFor = tree.builtFor;
  list->scrolled = stamp;
  std::vector<const Box*> order;
  PaintOrder(*tree.root, order);
  list->entries.reserve(order.size());
  for (size_t i = order.size(); i-- > 0;) {
    const Box& b = *order[i];
    if (b.style->visibility != Visibility::Visible || b.style->pointerEventsNone) continue;
    bool skipped = false;
    for (const Box* p = b.parent; p; p = p->parent) if (p->style && p->style->skipContents) skipped = true;
    if (skipped) continue;
    HitList::Entry entry{&b, {}, 0, 0, false, {}};
    const Box* placed = &b;
    if (b.kind == Box::Kind::Inline || b.kind == Box::Kind::Text) {
      placed = b.parent;
      while (placed && placed->kind != Box::Kind::Block) placed = placed->parent;
      if (!placed) continue;
    } else if (b.kind != Box::Kind::Block) {
      continue;
    }
    entry.rect = AbsoluteBorderBox(*placed);
    ScrolledBy(tree, placed, placed != &b, entry.dx, entry.dy);
    entry.transformed = CumulativeTransform(*placed, entry.matrix) && entry.matrix.Is2d();
    list->entries.push_back(entry);
  }
  tree.hitCache = list;
  return *list;
}

}  // namespace

std::vector<dom::Element*> ElementsAtPoint(Tree& tree, double x, double y) {
  std::vector<dom::Element*> hits;
  if (x < 0 || y < 0 || x >= tree.viewportWidth || y >= tree.viewportHeight || !tree.root) return hits;
  const auto add = [&](dom::Node* node) {
    // (a text node directly in a shadow root is stood for by the host)
    while (node && !node->IsElement()) {
      dom::Node* up = dom::ParentOf(node);
      if (up && up->IsFragment() && static_cast<dom::DocumentFragment*>(up)->isShadowRoot) up = static_cast<dom::DocumentFragment*>(up)->host;
      node = up;
    }
    if (!node) return;
    dom::Element* element = static_cast<dom::Element*>(node);
    if (std::find(hits.begin(), hits.end(), element) == hits.end()) hits.push_back(element);
  };
  for (const HitList::Entry& entry : HitListOf(tree).entries) {
    const Box& b = *entry.box;
    double px = x + entry.dx, py = y + entry.dy;  // (the point in the page)
    if (entry.transformed) {
      double ux = 0, uy = 0;
      if (!UnmapPoint(entry.matrix, px, py, ux, uy)) continue;
      px = ux;
      py = uy;
    }
    bool inside = false;
    if (b.kind == Box::Kind::Block) {
      inside = Contains(entry.rect, px, py);
    } else {
      for (const Rect& f : b.fragments) {
        if (Contains({entry.rect.x + f.x, entry.rect.y + f.y, f.width, f.height}, px, py)) inside = true;
      }
    }
    if (!inside || Clipped(tree, b, x, y)) continue;
    const Box* owner = &b;
    while (owner && !owner->node) owner = owner->parent;
    if (owner && owner->node && owner->node->IsDocument()) continue;
    // (In an svg the point is on one of its parts, which is not a box of the layout: it, and what it is in, come before the svg.)
    if (owner == &b && b.kind == Box::Kind::Block && b.replaced && owner->node->IsElement()) {
      dom::Element* svg = static_cast<dom::Element*>(owner->node);
      if (svg->namespaceUri == dom::kSvgNamespace && svg->localName == "svg" && svg->nodeDocument->context) {
        const double left = b.border.left + b.padding.left, top = b.border.top + b.padding.top;
        const double width = entry.rect.width - left - b.border.right - b.padding.right, height = entry.rect.height - top - b.border.bottom - b.padding.bottom;
        for (dom::Node* part = SvgPartAt(*svg->nodeDocument->context, svg, px - entry.rect.x - left, py - entry.rect.y - top, width, height); part && part != svg; part = part->parentNode) add(part);
      }
    }
    if (owner && b.kind == Box::Kind::Block) {
      double dx = 0, dy = 0;
      ScrolledBy(tree, &b, false, dx, dy);
      // (A point on an image with a map is on the area of the map that holds it.)
      if (dom::Element* area = AreaOfImageAt(*owner, x, y, dx, dy)) add(area);
    }
    if (owner) add(owner->node);
  }
  // Over the canvas, the root element is what is there.
  if (tree.root && !tree.root->children.empty() && tree.root->node && tree.root->node->IsDocument()) {
    dom::Element* html = static_cast<dom::Document*>(tree.root->node)->DocumentElement();
    if (html && std::find(hits.begin(), hits.end(), html) == hits.end()) hits.push_back(html);
  }
  return hits;
}

dom::Element* ViewportElement(dom::Document* document) {
  dom::Element* root = document ? document->DocumentElement() : nullptr;
  if (!root || document->mode != dom::Document::Mode::Quirks) return root;
  for (dom::Node* child = dom::FirstChildOf(root); child; child = dom::NextSiblingOf(child)) {
    if (child->IsElement() && static_cast<dom::Element*>(child)->IsHtml("body")) return static_cast<dom::Element*>(child);
  }
  return nullptr;
}

void ScrollBounds(Tree& tree, dom::Element* element, double& minX, double& minY, double& maxX, double& maxY) {
  minX = minY = maxX = maxY = 0;
  if (!tree.root) return;
  dom::Document* document = element ? element->nodeDocument : (tree.root->node && tree.root->node->IsDocument() ? static_cast<dom::Document*>(tree.root->node) : nullptr);
  if (!document) return;
  const Box* scroller = nullptr;
  if (!element || element == ViewportElement(document)) {
    scroller = tree.root.get();
  } else {
    for (const Box* b : BoxesOf(tree, element)) if (b->kind == Box::Kind::Block) { scroller = b; break; }
    if (!scroller) return;
    const BoxStyle& p = scroller->style->Physical();
    const auto scrolls = [](Overflow o) { return o != Overflow::Visible && o != Overflow::Clip; };
    if (!scrolls(p.overflowX) && !scrolls(p.overflowY)) return;
  }
  const Rect overflow = ScrollableOverflow(tree, *scroller, scroller == tree.root.get() ? document->DocumentElement() : nullptr);
  const double clientW = scroller == tree.root.get() ? tree.viewportWidth : scroller->width - scroller->border.Horizontal() - scroller->Scrollbar().Horizontal();
  const double clientH = scroller == tree.root.get() ? tree.viewportHeight : scroller->height - scroller->border.Vertical() - scroller->Scrollbar().Vertical();
  minX = std::min(0.0, overflow.x);
  minY = std::min(0.0, overflow.y);
  maxX = std::max(0.0, overflow.Right() - clientW);
  maxY = std::max(0.0, overflow.Bottom() - clientH);
  if (scroller != tree.root.get()) {
    const BoxStyle& p = scroller->style->Physical();
    if (p.overflowX == Overflow::Visible || p.overflowX == Overflow::Clip) minX = maxX = 0;
    if (p.overflowY == Overflow::Visible || p.overflowY == Overflow::Clip) minY = maxY = 0;
  }
}

void ScrollRange(Tree& tree, dom::Element* element, double& maxX, double& maxY) {
  double minX, minY;
  ScrollBounds(tree, element, minX, minY, maxX, maxY);
}

}  // namespace solar::layout
