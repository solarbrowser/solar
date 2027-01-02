/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// Block layout (https://www.w3.org/TR/CSS22/visudet.html, https://www.w3.org/TR/CSS22/box.html#collapsing-margins), floats
// (https://www.w3.org/TR/CSS22/visuren.html#floats) and absolute positioning (https://www.w3.org/TR/CSS22/visuren.html#absolute-positioning).
#include <functional>
#include <algorithm>
#include <unordered_set>
#include <cstdio>
#include <cstdlib>
#include <cmath>

#include "solar/layout/Internal.h"

namespace solar::layout {
namespace {
bool NoItemMemo() {
  static const bool off = getenv("SOLAR_NO_ITEM_MEMO") != nullptr;
  return off;
}
bool BlockDebug() {
  static const bool on = getenv("SOLAR_DEBUG") != nullptr;
  return on;
}
}  // namespace


void ShiftContents(Box& box, double dy) {
  for (auto& c : box.children) {
    if (c->kind == Box::Kind::Block && c->style->IsOutOfFlow() && !c->style->IsFloating()) continue;
    c->y += dy;
  }
  for (Line& line : box.lines) {
    line.rect.y += dy;
    for (LineItem& item : line.items) {
      item.rect.y += dy;
      if (item.kind == LineItem::Kind::Atomic && item.box) {}
    }
  }
  for (auto& c : box.children) {
    if (c->kind == Box::Kind::Inline || c->kind == Box::Kind::Text) {
      for (Rect& r : c->fragments) r.y += dy;
      // inline boxes' children too
      std::function<void(Box&)> deep = [&](Box& b) {
        for (auto& g : b.children) {
          if (g->kind == Box::Kind::Inline || g->kind == Box::Kind::Text) for (Rect& r : g->fragments) r.y += dy;
          if (g->kind == Box::Kind::Inline) deep(*g);
        }
      };
      deep(*c);
    }
  }
}


namespace {

// Physical directions of the axes of a writing mode: (1,0) is rightwards, (0,1) downwards.
struct DirP {
  int x, y;
};
DirP FrameXP(WritingMode m) { return m == WritingMode::HorizontalTb ? DirP{1, 0} : m == WritingMode::SidewaysLr ? DirP{0, -1} : DirP{0, 1}; }
DirP InlineStartDirP(WritingMode m, Direction d) {
  const DirP a = FrameXP(m);
  return d == Direction::Ltr ? a : DirP{-a.x, -a.y};
}
int DotP(DirP a, DirP b) { return a.x * b.x + a.y * b.y; }

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kEps = 0.0005;

// Margins that meet: the largest positive and the most negative; they collapse to their sum.
struct MarginSet {
  double positive = 0, negative = 0;
  void Add(double m) {
    if (m > 0) positive = std::max(positive, m);
    else negative = std::min(negative, m);
  }
  void Add(const MarginSet& o) {
    positive = std::max(positive, o.positive);
    negative = std::min(negative, o.negative);
  }
  double Sum() const { return positive + negative; }
};

bool Known(double v) { return !std::isnan(v); }

// A length for a width, or NaN if it is not a number of px (auto, an intrinsic keyword, a percentage of nothing).
double ResolveSize(const Length& l, double basis) {
  switch (l.kind) {
    case Length::Kind::Px: return l.value;
    case Length::Kind::Percent: return Known(basis) ? basis * l.value / 100 : kNaN;
    case Length::Kind::Calc: {
      if (!Known(basis)) return kNaN;
      double v = 0;
      return EvaluateCalc(l.calc, basis, v) ? v : kNaN;
    }
    default: return kNaN;
  }
}

void ResolveEdges(Box& box, double cbWidth) {
  const BoxStyle& s = *box.style;
  box.border = {s.border[0], s.border[1], s.border[2], s.border[3]};
  box.padding = {std::max(0.0, s.padding[0].Resolve(cbWidth)), std::max(0.0, s.padding[1].Resolve(cbWidth)), std::max(0.0, s.padding[2].Resolve(cbWidth)),
                 std::max(0.0, s.padding[3].Resolve(cbWidth))};
}

// The margin on a side, 0 when it is auto (the caller handles auto where it matters).
double MarginOf(const BoxStyle& s, int side, double cbWidth) { return s.margin[side].IsAuto() ? 0 : s.margin[side].Resolve(cbWidth); }

double ExtrasHorizontal(const Box& b) { return b.border.Horizontal() + b.padding.Horizontal(); }
double ExtrasVertical(const Box& b) { return b.border.Vertical() + b.padding.Vertical(); }

bool IsRootBox(const Box& box) { return box.parent && box.parent->parent == nullptr; }

// The direction of the box a box is in: what start and end mean for its margins, floats and clearance.
Direction CbDirection(const Box& b) {
  const Box* p = b.parent;
  while (p && p->kind != Box::Kind::Block) p = p->parent;
  return p ? p->style->direction : Direction::Ltr;
}

bool IsFloat(const Box& b) { return b.style->IsFloating() && !b.style->IsOutOfFlow(); }
bool IsPositionedOutOfFlow(const Box& b) { return b.style->IsOutOfFlow(); }

bool FloatsLeft(const BoxStyle& s, Direction cb) {
  const bool rtl = cb == Direction::Rtl;
  return s.floating == Float::Left || (s.floating == Float::InlineStart && !rtl) || (s.floating == Float::InlineEnd && rtl);
}

}  // namespace

// ---- Floats ----

void Bfc::Band(double y, double height, double& left, double& right) const {
  left = -std::numeric_limits<double>::infinity();
  right = std::numeric_limits<double>::infinity();
  for (const FloatRecord& f : floats) {
    const bool overlaps = height > 0 ? (f.top < y + height - kEps && f.bottom > y + kEps) : (f.top <= y + kEps && f.bottom > y + kEps);
    if (!overlaps || f.bottom <= f.top + kEps) continue;
    if (f.isLeft) left = std::max(left, f.right);
    else right = std::min(right, f.left);
  }
}

double Bfc::NextEdge(double y, double height) const {
  double next = std::numeric_limits<double>::infinity();
  for (const FloatRecord& f : floats) {
    const bool overlaps = height > 0 ? (f.top < y + height - kEps && f.bottom > y + kEps) : (f.top <= y + kEps && f.bottom > y + kEps);
    if (overlaps && f.bottom > f.top + kEps) next = std::min(next, f.bottom);
  }
  return std::isinf(next) ? y : next;
}

double Bfc::ClearY(bool left, bool right) const {
  double y = -std::numeric_limits<double>::infinity();
  for (const FloatRecord& f : floats) {
    if ((f.isLeft && left) || (!f.isLeft && right)) y = std::max(y, f.bottom);
  }
  return y;
}

FloatRecord PlaceFloat(LayoutContext& lc, Box& box, double cbLeft, double cbWidth, double minY, double cbHeight) {
  ++lc.floatEvents;
  const double savedBoxY = lc.boxY, savedCbX = lc.cbX;
  lc.boxY = minY;
  lc.cbX = cbLeft;
  LayoutBlockLevel(lc, box, cbWidth, cbHeight, true);
  lc.boxY = savedBoxY;
  lc.cbX = savedCbX;
  const double mw = box.margin.left + box.width + box.margin.right;
  const double mh = box.margin.top + box.height + box.margin.bottom;
  const bool isLeft = FloatsLeft(*box.style, CbDirection(box));
  double y = minY;
  for (const FloatRecord& f : lc.bfc->floats) y = std::max(y, f.top);
  double bandLeft = cbLeft, bandRight = cbLeft + cbWidth;
  for (int tries = 0; tries < 1000; ++tries) {
    double l, r;
    lc.bfc->Band(y, mh, l, r);
    bandLeft = std::max(cbLeft, l);
    bandRight = std::min(cbLeft + cbWidth, r);
    const bool intruded = bandLeft > cbLeft + kEps || bandRight < cbLeft + cbWidth - kEps;
    if (mw <= bandRight - bandLeft + kEps || !intruded) break;
    const double next = lc.bfc->NextEdge(y, mh);
    if (next <= y + kEps) break;
    y = next;
  }
  FloatRecord record;
  record.box = &box;
  record.isLeft = isLeft;
  record.top = y;
  record.bottom = y + mh;
  if (isLeft) {
    record.left = bandLeft;
    record.right = bandLeft + mw;
  } else {
    record.right = bandRight;
    record.left = bandRight - mw;
  }
  lc.bfc->floats.push_back(record);
  lc.bfc->lowest = std::max(lc.bfc->lowest, record.bottom);
  return record;
}


// ---- Replaced boxes ----

void ReplacedContentSize(const Box& box, double cbWidth, double cbHeight, double& w, double& h, bool ignoreWidth) {
  const BoxStyle& s = *box.style;
  // The natural size and the attributes, but for what size containment says: it has none of its own, and contain-intrinsic-size is the size instead.
  double nw = box.R().naturalWidth, nh = box.R().naturalHeight, nr = box.R().naturalRatio, aw = box.R().attrWidth, ah = box.R().attrHeight;
  if (s.containSizeInline) { nw = s.containIntrinsicWidthSet ? s.containIntrinsicWidth.value : 0; nr = 0; aw = -1; }
  if (s.containSizeBlock) { nh = s.containIntrinsicHeightSet ? s.containIntrinsicHeight.value : 0; nr = 0; ah = -1; }
  const bool contained = s.containSizeInline || s.containSizeBlock;
  const bool borderBox = s.boxSizing == BoxSizing::BorderBox;
  const double extrasH = ExtrasHorizontal(box), extrasV = ExtrasVertical(box);
  double cssW = ignoreWidth ? kNaN : ResolveSize(s.width, cbWidth), cssH = ResolveSize(s.height, cbHeight);
  if (Known(cssW) && borderBox) cssW = std::max(0.0, cssW - extrasH);
  if (Known(cssH) && borderBox) cssH = std::max(0.0, cssH - extrasV);
  // stretch: the margin box fills the containing block.
  if (s.width.kind == Length::Kind::Stretch && Known(cbWidth)) cssW = std::max(0.0, cbWidth - MarginOf(s, 3, cbWidth) - MarginOf(s, 1, cbWidth) - extrasH);
  if (s.height.kind == Length::Kind::Stretch && Known(cbHeight)) cssH = std::max(0.0, cbHeight - MarginOf(s, 0, cbWidth) - MarginOf(s, 2, cbWidth) - extrasV);
  double ratio = nr;
  if (!contained) {
    if (ratio <= 0 && nw > 0 && nh > 0 && !box.R().defaultSize) ratio = nw / nh;
    if (ratio <= 0 && aw > 0 && ah > 0) ratio = aw / ah;
  }
  if (s.aspectRatio > 0 && !s.aspectRatioAuto) ratio = s.aspectRatio;
  // An explicit ratio is of the box that box-sizing says: the sizes it gives are those of the border box.
  const bool borderRatio = borderBox && s.aspectRatio > 0 && !s.aspectRatioAuto;
  const auto heightFromWidth = [&](double width) { return borderRatio ? std::max(0.0, (width + extrasH) / ratio - extrasV) : width / ratio; };
  const auto widthFromHeight = [&](double height) { return borderRatio ? std::max(0.0, (height + extrasV) * ratio - extrasH) : height * ratio; };
  const bool widthAuto = !Known(cssW), heightAuto = !Known(cssH);
  w = cssW;
  h = cssH;
  if (widthAuto && heightAuto) {
    if (nw >= 0 && nh >= 0) { w = nw; h = nh; }
    else if (nw >= 0) { w = nw; h = ratio > 0 ? w / ratio : 150; }
    else if (nh >= 0) { h = nh; w = ratio > 0 ? h * ratio : 300; }
    else if (ratio > 0) { w = Known(cbWidth) ? std::max(0.0, cbWidth - MarginOf(s, 3, cbWidth) - MarginOf(s, 1, cbWidth) - extrasH) : 300; h = w / ratio; }  // (a ratio alone: as wide as there is room)
    else { w = 300; h = 150; }
    if (s.aspectRatio > 0 && !s.aspectRatioAuto && nw >= 0) h = w / ratio;
  } else if (widthAuto) {
    w = ratio > 0 ? widthFromHeight(h) : (nw >= 0 ? nw : 300);
  } else if (heightAuto) {
    h = ratio > 0 ? heightFromWidth(w) : (nh >= 0 ? nh : 150);
  }
  // min and max keep the ratio of what was automatic.
  // The size the image has by itself, which the intrinsic keywords come to.
  const double naturalW = nw >= 0 ? nw : (ratio > 0 && nh >= 0 ? nh * ratio : 300);
  const double naturalH = nh >= 0 ? nh : (ratio > 0 && nw >= 0 ? nw / ratio : 150);
  const auto content = [&](const Length& l, double basis) {
    if (l.kind == Length::Kind::Stretch) return Known(cbWidth) ? std::max(0.0, cbWidth - MarginOf(s, 3, cbWidth) - MarginOf(s, 1, cbWidth) - extrasH) : kNaN;
    if (l.kind == Length::Kind::MinContent || l.kind == Length::Kind::MaxContent || l.kind == Length::Kind::FitContent) return naturalW;
    double v = ResolveSize(l, basis);
    if (Known(v) && borderBox) v = std::max(0.0, v - extrasH);
    return v;
  };
  const auto contentV = [&](const Length& l, double basis) {
    if (l.kind == Length::Kind::Stretch) return Known(cbHeight) ? std::max(0.0, cbHeight - MarginOf(s, 0, cbWidth) - MarginOf(s, 2, cbWidth) - extrasV) : kNaN;
    if (l.kind == Length::Kind::MinContent || l.kind == Length::Kind::MaxContent || l.kind == Length::Kind::FitContent) return naturalH;
    double v = ResolveSize(l, basis);
    if (Known(v) && borderBox) v = std::max(0.0, v - extrasV);
    return v;
  };
  const double maxW = content(s.maxWidth, cbWidth), minW = content(s.minWidth, cbWidth);
  const double maxH = contentV(s.maxHeight, cbHeight), minH = contentV(s.minHeight, cbHeight);
  for (int pass = 0; pass < 2; ++pass) {
    if (Known(maxW) && w > maxW) { w = maxW; if (heightAuto && ratio > 0) h = heightFromWidth(w); }
    if (Known(minW) && w < minW) { w = minW; if (heightAuto && ratio > 0) h = heightFromWidth(w); }
    if (Known(maxH) && h > maxH) { h = maxH; if (widthAuto && ratio > 0) w = widthFromHeight(h); }
    if (Known(minH) && h < minH) { h = minH; if (widthAuto && ratio > 0) w = widthFromHeight(h); }
  }
}

namespace {
// How deep the sizes of contents being worked out are: a box laid out for them (a box in another writing mode, whose size is its layout's) is laid out where its parent is not.
thread_local int g_sizingDepth = 0;
// The boxes whose contents' sizes were worked out in this layout, of those that do not keep them from one layout to the next because something in another writing mode
// is under them: within the layout they stay what they were (what they come from, the room the page gives, does not change in it), and working them out again after the
// box was laid out laid out what is under it to measure it, where it was placed already, and left it so.
thread_local std::unordered_set<const Box*> g_sizedThisLayout;
}  // namespace

void ComputeContentSizes(LayoutContext& lc, Box& box) {
  if (box.minContent >= 0) return;
  struct Depth {
    Depth() { ++g_sizingDepth; }
    ~Depth() { --g_sizingDepth; }
  } depth;
  box.minContent = box.maxContent = 0;
  const BoxStyle& s = *box.style;
  if ((box.FeaturesBelow() & (Box::kVertical | Box::kScroller | Box::kIframe)) == Box::kVertical) g_sizedThisLayout.insert(&box);
  if (box.replaced) {
    ResolveEdges(box, 0);
    double w, h;
    ReplacedContentSize(box, kNaN, kNaN, w, h);
    box.minContent = box.maxContent = w;
    // (With a ratio alone it can be made as small as its room: a flex or grid track is not held open at 300.)
    if (box.R().naturalWidth < 0 && box.R().naturalHeight < 0 && box.R().naturalRatio > 0 && s.width.IsAuto() && s.height.IsAuto()) box.minContent = 0;
    return;
  }
  if (s.containSizeInline && (!IsGridDisplay(s.display) || s.gridLanes)) {  // its contents count for nothing
    const dom::Element* element = box.element();
    // (content-visibility: auto keeps the block size it had, not the inline size, as the engines that sized the tests do.)
    if (s.containIntrinsicWidthAuto && s.skipContents && element && element->X().lastRenderedWidth >= 0) {
      box.minContent = box.maxContent = element->X().lastRenderedWidth;
      return;
    }
    box.minContent = box.maxContent = s.containIntrinsicWidthSet ? s.containIntrinsicWidth.value : (box.R().emptyWidth >= 0 ? box.R().emptyWidth : 0);
    return;
  }
  if (box.formControl) {
    box.minContent = box.maxContent = box.R().naturalWidth;
    return;
  }
  if (s.display == Display::Ruby && !box.children.empty() && box.children[0]->R().rubyRole != 0) {
    { double mn = box.minContent, mx = box.maxContent; RubyContentSizes(lc, box, mn, mx); box.minContent = mn; box.maxContent = mx; }
    return;
  }
  if (IsFlexDisplay(s.display)) {
    { double mn = box.minContent, mx = box.maxContent; FlexContentSizes(lc, box, mn, mx); box.minContent = mn; box.maxContent = mx; }
    return;
  }
  if (IsGridDisplay(s.display)) {
    { double mn = box.minContent, mx = box.maxContent; GridContentSizes(lc, box, mn, mx); box.minContent = mn; box.maxContent = mx; }
    return;
  }
  if (IsTableDisplay(s.display) && !box.replaced) {
    { double mn = box.minContent, mx = box.maxContent; TableContentSizes(lc, box, mn, mx); box.minContent = mn; box.maxContent = mx; }
    return;
  }
  if (box.hasInlineContent) {
    { double mn = box.minContent, mx = box.maxContent; InlineContentSizes(lc, box, mn, mx); box.minContent = mn; box.maxContent = mx; }
    return;
  }
  for (auto& child : box.children) {
    if (child->style->IsOutOfFlow() || child->outsideMarker) continue;
    ComputeContentSizes(lc, *child);
    const BoxStyle& cs = *child->style;
    ResolveEdges(*child, 0);
    ReserveScrollbarsFor(*child);
    double extras = ExtrasHorizontal(*child) + MarginOf(cs, 1, 0) + MarginOf(cs, 3, 0);
    double mn = child->minContent, mx = child->maxContent;
    // (The natural width of a text area has the room of a scrollbar in it, which is not there twice when it has one.)
    if (child->formControl && child->Scrollbar().Horizontal() > 0) { mn = std::max(0.0, mn - child->Scrollbar().Horizontal()); mx = std::max(0.0, mx - child->Scrollbar().Horizontal()); }
    const double fixed = ResolveSize(cs.width, kNaN);
    if (Known(fixed)) {
      const double w = cs.boxSizing == BoxSizing::BorderBox ? std::max(0.0, fixed - ExtrasHorizontal(*child)) : fixed;
      mn = mx = w;
    } else if (cs.width.kind == Length::Kind::MinContent) {
      mn = mx = child->minContent;
    } else if (cs.width.kind == Length::Kind::MaxContent) {
      mn = mx = child->maxContent;
    } else if (cs.width.kind == Length::Kind::Percent || cs.width.kind == Length::Kind::Calc) {
      mn = 0;  // a percentage of an unknown width contributes nothing to the minimum
    }
    const double maxW = ResolveSize(cs.maxWidth, kNaN);
    if (Known(maxW)) { mn = std::min(mn, maxW); mx = std::min(mx, maxW); }
    else if (cs.maxWidth.kind == Length::Kind::MinContent) { mn = std::min(mn, double(child->minContent)); mx = std::min(mx, double(child->minContent)); }
    else if (cs.maxWidth.kind == Length::Kind::MaxContent) { mn = std::min(mn, double(child->maxContent)); mx = std::min(mx, double(child->maxContent)); }
    else if (cs.maxWidth.kind == Length::Kind::FitContent) { mn = std::min(mn, double(child->minContent)); mx = std::min(mx, double(child->maxContent)); }
    const double minW = ResolveSize(cs.minWidth, kNaN);
    if (Known(minW)) { mn = std::max(mn, minW); mx = std::max(mx, minW); }
    else if (cs.minWidth.kind == Length::Kind::MinContent) { mn = std::max(mn, double(child->minContent)); mx = std::max(mx, double(child->minContent)); }
    else if (cs.minWidth.kind == Length::Kind::MaxContent) { mn = std::max(mn, double(child->maxContent)); mx = std::max(mx, double(child->maxContent)); }
    else if (cs.minWidth.kind == Length::Kind::FitContent) { mn = std::max(mn, double(child->minContent)); mx = std::max(mx, double(child->maxContent)); }
    box.minContent = std::max(double(box.minContent), mn + extras);
    box.maxContent = std::max(double(box.maxContent), mx + extras);
  }
}

namespace {

double QuickMarginTop(const Box& child, double cbWidth) { return MarginOf(*child.style, 0, cbWidth); }

// A guess at the margins that end up at the top of a child: its own, and those of the first children that collapse through its top as LayoutBlockLevelOnce
// collapses them (no border or padding between, no formatting context of its own, block children, the first of them in the flow). It is only a guess (the
// child's layout says), but a page whose body starts with a heading was laid out twice when it had floats: the body's top is the heading's margin.
void GuessTopMargins(const Box& child, double cbWidth, MarginSet& into) {
  const Box* b = &child;
  for (int depth = 0; b && depth < 32; ++depth) {
    const BoxStyle& s = *b->style;
    into.Add(MarginOf(s, 0, cbWidth));
    const bool plainBlock = b->kind == Box::Kind::Block && !b->replaced && !IsFlexDisplay(s.display) && !IsGridDisplay(s.display) && !IsTableDisplay(s.display) &&
                            s.display != Display::TableCell && !s.IsMulticol();
    if (!plainBlock || b->hasInlineContent || s.CreatesBlockFormattingContext() || IsRootBox(*b) || b->forceBfc || s.border[0] != 0 || s.padding[0].Resolve(cbWidth) > 0) return;
    if (s.alignContent.kind != Align::Kind::Normal && s.alignContent.kind != Align::Kind::Stretch && s.alignContent.kind != Align::Kind::Auto) return;
    const Box* next = nullptr;
    for (const auto& c : b->children) {
      if (c->outsideMarker || c->style->IsOutOfFlow()) continue;
      if (c->style->IsFloating() || c->style->clear != Clear::None) return;
      next = c.get();
      break;
    }
    b = next;
  }
}

// The block children of a box, placed one under another with margins collapsing; floats are placed beside them.
// (px, py) is the box's content origin in the coordinates of the block formatting context.
void LayoutBlockChildren(LayoutContext& lc, Box& P, double contentWidth, double heightBasis, bool topOpen, bool bottomOpen, double px, double py, double& contentHeight,
                         size_t first = 0, size_t last = static_cast<size_t>(-1)) {
  double y = 0;
  MarginSet pending;
  bool atTop = true;
  MarginSet escapedTop;
  bool placedAny = false;
  double lastBaseline = -1;
  const double originX = P.ContentLeft(), originY = P.ContentTop();
  size_t childIndex = 0;
  for (auto& childPtr : P.children) {
    const size_t thisIndex = childIndex++;
    if (thisIndex < first || thisIndex >= last) continue;
    Box& child = *childPtr;
    if (child.outsideMarker) continue;
    if (IsPositionedOutOfFlow(child)) {
      child.staticX = originX;
      child.staticY = originY + y + (atTop && topOpen ? 0 : pending.Sum());
      continue;
    }
    if (IsFloat(child)) {
      const FloatRecord rec = PlaceFloat(lc, child, px, contentWidth, py + y + pending.Sum(), heightBasis);
      child.x = rec.left - px + child.margin.left + originX;
      child.y = rec.top - py + child.margin.top + originY;
      // A float is not in the flow, but a relative offset moves it.
      continue;
    }
    const BoxStyle& cs = *child.style;
    // Clearance: the child's top border edge goes below the floats it clears.
    double estimateTop = (atTop && topOpen) ? py : py + y + pending.Sum() + QuickMarginTop(child, contentWidth);
    const double plainEstimate = estimateTop;
    bool cleared = false;
    if (cs.clear != Clear::None && !lc.bfc->floats.empty()) {
      const bool rtl = P.style->direction == Direction::Rtl;
      const bool left = cs.clear == Clear::Left || cs.clear == Clear::Both || (cs.clear == Clear::InlineStart && !rtl) || (cs.clear == Clear::InlineEnd && rtl);
      const bool right = cs.clear == Clear::Right || cs.clear == Clear::Both || (cs.clear == Clear::InlineStart && rtl) || (cs.clear == Clear::InlineEnd && !rtl);
      const double clearY = lc.bfc->ClearY(left, right);
      ++lc.floatEvents;
      if (clearY > estimateTop + kEps) {
        y = clearY - py;
        pending = MarginSet();
        estimateTop = clearY;
        cleared = true;
        atTop = false;
      }
    }
    // A box that is its own formatting context does not go under floats: beside them if it fits, else below.
    double availOverride = kNaN, shiftX = 0;
    const bool establishes = cs.CreatesBlockFormattingContext();
    if (establishes && !lc.bfc->floats.empty()) {
      for (int tries = 0; tries < 200; ++tries) {
        double l, r;
        lc.bfc->Band(estimateTop, 1, l, r);
        ++lc.floatEvents;
        const double bandLeft = std::max(px, l), bandRight = std::min(px + contentWidth, r);
        if (bandLeft <= px + kEps && bandRight >= px + contentWidth - kEps) break;
        const double room = bandRight - bandLeft;
        // A fixed width that does not fit goes below the next float's bottom.
        const double want = ResolveSize(cs.width, contentWidth);
        if (Known(want) && want + MarginOf(cs, 1, contentWidth) + MarginOf(cs, 3, contentWidth) > room + kEps) {
          const double next = lc.bfc->NextEdge(estimateTop, 1);
          if (next <= estimateTop + kEps) break;
          y += next - estimateTop;
          estimateTop = next;
          continue;
        }
        availOverride = room;
        shiftX = bandLeft - px;
        break;
      }
    }
    // Lay out at the estimated place; if the real place is another and floats mattered, lay out again there.
    const size_t floatCount = lc.bfc->floats.size();
    const uint64_t events = lc.floatEvents;
    // justify-self other than normal fits the box to its content and puts it where it says (unless a margin is auto).
    const Align::Kind justify = cs.justifySelf.kind;
    bool justified = justify != Align::Kind::Auto && justify != Align::Kind::Normal && justify != Align::Kind::Stretch && !cs.margin[1].IsAuto() && !cs.margin[3].IsAuto() &&
                     !Orthogonal(P.Mode(), child.Mode()) && !child.replaced && !establishes;
    if (Orthogonal(P.Mode(), child.Mode())) justified = justify != Align::Kind::Auto && justify != Align::Kind::Normal && justify != Align::Kind::Stretch && !cs.margin[1].IsAuto() && !cs.margin[3].IsAuto();
    if (justified && !Orthogonal(P.Mode(), child.Mode()) && child.replaced) justified = true;
    // Where it is laid out first, when neither clearance nor the floats moved it: with its top margin, and those that collapse through its top, collapsed into
    // the ones before it, as they will be. (Added to them, the guess was off by the smaller of the two for nearly every paragraph after another, and where the
    // context had a float anywhere, each such child was laid out again where it really was, and its children in it again: a long article with one float was
    // laid out twice over, four times at the second level. Clearance and the room beside floats still go by the guess they always did.)
    if (estimateTop == plainEstimate && !(atTop && topOpen)) {
      MarginSet guess = pending;
      GuessTopMargins(child, contentWidth, guess);
      estimateTop = py + y + guess.Sum();
    }
    lc.cbX = px + shiftX;
    lc.boxY = estimateTop;
    lc.availOverride = availOverride;
    LayoutBlockLevel(lc, child, contentWidth, heightBasis, justified);
    MarginSet top{child.topPositive, child.topNegative};
    MarginSet bottom{child.bottomPositive, child.bottomNegative};
    const bool throughNow = child.collapsedThrough;
    double actualTop;
    if (throughNow) {
      actualTop = py + y + pending.Sum();
    } else if (cleared) {
      actualTop = py + y;
    } else {
      MarginSet withTop = pending;
      withTop.Add(top);
      actualTop = (atTop && topOpen) ? py : py + y + withTop.Sum();
    }
    if (std::fabs(actualTop - estimateTop) > kEps && lc.floatEvents != events) {
      lc.bfc->floats.resize(floatCount);
      lc.bfc->lowest = 0;
      for (const FloatRecord& f : lc.bfc->floats) lc.bfc->lowest = std::max(lc.bfc->lowest, f.bottom);
      lc.cbX = px + shiftX;
      lc.boxY = actualTop;
      lc.availOverride = availOverride;
      LayoutBlockLevel(lc, child, contentWidth, heightBasis, justified);
      top = {child.topPositive, child.topNegative};
      bottom = {child.bottomPositive, child.bottomNegative};
    }
    const double relativeX = child.ShiftX(), relativeY = child.ShiftY();
    if (child.collapsedThrough) {
      pending.Add(top);
      pending.Add(bottom);
      child.x += originX + shiftX + relativeX;
      child.y = originY + y + pending.Sum() + relativeY;
      continue;
    }
    if (cleared) {
      child.y = originY + y + relativeY;
      y += child.height;
    } else {
      pending.Add(top);
      if (atTop && topOpen) {
        escapedTop = pending;
        child.y = originY + relativeY;
        y = child.height;
      } else {
        y += pending.Sum();
        child.y = originY + y + relativeY;
        y += child.height;
      }
    }
    atTop = false;
    placedAny = true;
    pending = bottom;
    if (child.baseline >= 0) lastBaseline = child.y - relativeY - originY + child.baseline;
    child.x += originX + shiftX + relativeX;
    if (justified) {
      // Aligned in the room the containing block has along its lines.
      const double free = contentWidth - shiftX - (child.margin.left + child.width + child.margin.right);
      const WritingMode pm = P.Mode();
      const DirP startToEnd = [&] {
        switch (justify) {
          case Align::Kind::SelfStart: case Align::Kind::SelfEnd: return InlineStartDirP(child.Mode(), cs.direction);
          case Align::Kind::Left: case Align::Kind::Right: return FrameXP(pm);
          default: return InlineStartDirP(pm, P.style->direction);
        }
      }();
      const bool wantStart = justify == Align::Kind::Start || justify == Align::Kind::SelfStart || justify == Align::Kind::Left || justify == Align::Kind::FlexStart ||
                             justify == Align::Kind::Baseline;
      const bool center = justify == Align::Kind::Center;
      const int d = DotP(startToEnd, FrameXP(pm));
      const bool low = d == 0 ? true : ((d > 0) == wantStart);
      double offset = 0;
      if (free < 0 && !cs.justifySelf.unsafe) {
        // does not fit: from its start
        offset = (DotP(InlineStartDirP(pm, P.style->direction), FrameXP(pm)) > 0) ? 0 : free;
      } else if (center) {
        offset = free / 2;
      } else if (!low) {
        offset = free;
      }
      child.x += offset;
    }
  }
  P.baseline = lastBaseline >= 0 ? lastBaseline + originY : -1;
  if (!placedAny && topOpen) {
    // Everything pending touches the box's top: it is the margin of the box's own, and of its bottom if that is open too.
    escapedTop = pending;
    if (bottomOpen) {
      P.bottomPositive = std::max(double(P.bottomPositive), pending.positive);
      P.bottomNegative = std::min(double(P.bottomNegative), pending.negative);
    }
    contentHeight = 0;
  } else if (bottomOpen) {
    P.bottomPositive = std::max(double(P.bottomPositive), pending.positive);
    P.bottomNegative = std::min(double(P.bottomNegative), pending.negative);
    contentHeight = placedAny ? y : 0;
  } else {
    contentHeight = y + pending.Sum();
  }
  // The margins that escaped the top join the box's own.
  P.topPositive = std::max(double(P.topPositive), escapedTop.positive);
  P.topNegative = std::min(double(P.topNegative), escapedTop.negative);
}

}  // namespace

// The block children [first, last) of a box laid out in a column `contentWidth` wide, from (0, 0) of the formatting context.
void LayoutBlockFlow(LayoutContext& lc, Box& box, double contentWidth, size_t first, size_t last, double& contentHeight) {
  LayoutBlockChildren(lc, box, contentWidth, kNaN, false, false, 0, 0, contentHeight, first, last);
}

namespace {

// The room the scrollbars and gutters of a box take, on the sides they are on: part of its padding (https://www.w3.org/TR/css-overflow-4/#scrollbar-gutter-property).
void ReserveScrollbars(Box& box) {
  box.SetScrollbar(Edges());
  if (box.replaced || box.kind != Box::Kind::Block) return;
  const BoxStyle& p = box.style->Physical();
  const auto scrollable = [](Overflow o) { return o != Overflow::Visible && o != Overflow::Clip; };
  if (!scrollable(p.overflowX) && !scrollable(p.overflowY)) return;
  if (IsTableDisplay(box.style->display)) return;
  const double thickness = p.scrollbarWidth == BoxStyle::ScrollbarWidth::Auto ? 15.0 : p.scrollbarWidth == BoxStyle::ScrollbarWidth::Thin ? 8.0 : 0.0;
  if (thickness == 0) return;
  const bool horizontalMode = p.writingMode == WritingMode::HorizontalTb;
  const bool rtl = p.direction == Direction::Rtl;
  double top = 0, right = 0, bottom = 0, left = 0;
  // The scrollbar of the vertical axis is on the right (the left, for right to left text in a horizontal mode); the one of the horizontal axis at the bottom.
  if ((scrollable(p.overflowY) && p.overflowY == Overflow::Scroll) || box.scrollbarForce[0]) (horizontalMode && rtl ? left : right) = thickness;
  if ((scrollable(p.overflowX) && p.overflowX == Overflow::Scroll) || box.scrollbarForce[1]) bottom = thickness;
  // A stable gutter keeps room at the end of the line whether or not there is something to scroll.
  if (p.gutterStable) {
    if (horizontalMode && scrollable(p.overflowY)) {
      (rtl ? left : right) = thickness;
      if (p.gutterBothEdges) (rtl ? right : left) = thickness;
    } else if (!horizontalMode && scrollable(p.overflowX)) {
      bottom = thickness;
      if (p.gutterBothEdges) top = thickness;
    }
  }
  const WritingMode mode = p.writingMode;
  double logical[4] = {0, 0, 0, 0};
  logical[LogicalSideOf(mode, 0)] += top;
  logical[LogicalSideOf(mode, 1)] += right;
  logical[LogicalSideOf(mode, 2)] += bottom;
  logical[LogicalSideOf(mode, 3)] += left;
  box.SetScrollbar({logical[0], logical[1], logical[2], logical[3]});
  box.padding.top += logical[0];
  box.padding.right += logical[1];
  box.padding.bottom += logical[2];
  box.padding.left += logical[3];
}

// How far the contents of a box reach, in the box's frame (relative to its border box).
void ContentReach(const Box& box, double ox, double oy, double& right, double& bottom) {
  for (const Line& line : box.lines) {
    for (const LineItem& item : line.items) {
      right = std::max(right, ox + item.rect.Right());
      bottom = std::max(bottom, oy + item.rect.Bottom());
    }
  }
  for (const auto& childPtr : box.children) {
    const Box& c = *childPtr;
    if (c.kind != Box::Kind::Block || (c.style->IsOutOfFlow() && !c.style->IsFloating())) continue;
    if (c.inlineLevel) continue;
    right = std::max(right, ox + c.x + c.width);
    bottom = std::max(bottom, oy + c.y + c.height);
    if (c.style->overflowX == Overflow::Visible && c.style->overflowY == Overflow::Visible) ContentReach(c, ox + c.x, oy + c.y, right, bottom);
  }
}

}  // namespace

void ReserveScrollbarsFor(Box& box) { ReserveScrollbars(box); }

void LayoutBlockLevelOnce(LayoutContext& lc, Box& box, double cbWidth, double cbHeight, bool shrinkToFit);

// A box whose overflow is auto has a scrollbar when its contents overflow it, which is known once they are laid out: then it is laid out again with room for it.
static void LayoutBlockLevelDetecting(LayoutContext& lc, Box& box, double cbWidth, double cbHeight, bool shrinkToFit) {
  const double forceWidth = lc.forceWidth, forceHeight = lc.forceHeight, availOverride = lc.availOverride;
  const bool keepOwnFrame = lc.keepOwnFrame;
  dom::Element* const element = box.node && box.node->IsElement() ? static_cast<dom::Element*>(box.node) : nullptr;
  // Without the keyword there is no last remembered size.
  if (element && element->X().lastRenderedWidth >= 0 && !box.style->containIntrinsicWidthAuto && !box.style->containIntrinsicHeightAuto && !box.style->contentVisibilityAuto) {
    if (element->extras) element->extras->lastRenderedWidth = element->extras->lastRenderedHeight = -1;
  }
  box.scrollbarForce[0] = box.scrollbarForce[1] = false;
  if (element && lc.tree.keepScrollbars) {
    box.scrollbarForce[0] = element->scrollbarSeen[0];
    box.scrollbarForce[1] = element->scrollbarSeen[1];
  }
  LayoutBlockLevelOnce(lc, box, cbWidth, cbHeight, shrinkToFit);
  const BoxStyle& p = box.style->Physical();
  if ((p.overflowX != Overflow::Auto && p.overflowY != Overflow::Auto) || box.replaced || box.kind != Box::Kind::Block) return;
  const WritingMode mode = box.Mode();
  const Box* frameBox = box.parent;
  while (frameBox && frameBox->kind != Box::Kind::Block) frameBox = frameBox->parent;
  if (!keepOwnFrame && frameBox && Orthogonal(frameBox->Mode(), mode)) return;
  for (int pass = 0; pass < 3; ++pass) {
    double right = 0, bottom = 0;
    ContentReach(box, 0, 0, right, bottom);
    const double contentRight = box.ContentLeft() + box.ContentWidth() + 0.01, contentBottom = box.ContentTop() + box.ContentHeight() + 0.01;
    const bool inlineOverflow = right > contentRight, blockOverflow = bottom > contentBottom;
    const bool horizontalMode = mode == WritingMode::HorizontalTb;
    const bool needVertical = (horizontalMode ? blockOverflow : inlineOverflow) && p.overflowY == Overflow::Auto;
    const bool needHorizontal = (horizontalMode ? inlineOverflow : blockOverflow) && p.overflowX == Overflow::Auto;
    if ((!needVertical || box.scrollbarForce[0]) && (!needHorizontal || box.scrollbarForce[1])) return;
    if (needVertical) box.scrollbarForce[0] = true;
    if (needHorizontal) box.scrollbarForce[1] = true;
    lc.forceWidth = forceWidth;
    lc.forceHeight = forceHeight;
    lc.availOverride = availOverride;
    lc.keepOwnFrame = keepOwnFrame;
    LayoutBlockLevelOnce(lc, box, cbWidth, cbHeight, shrinkToFit);
  }
}

namespace {

bool SameNumber(Coord a, double b) { const Coord c(b); return a.v == c.v || (std::isnan(a.v) && std::isnan(c.v)); }

// A box in a block container's flow, whose parent only places it (and does not reach into what is inside it afterwards), outside of multicol containers.
bool InlineAtomMemoOff() {
  static const bool off = std::getenv("SOLAR_NO_ATOM_MEMO") != nullptr;
  return off;
}

bool MemoEligible(const Box& box) {
  if (box.kind != Box::Kind::Block || box.outsideMarker || !box.parent) return false;
  if (box.style->IsOutOfFlow()) return false;
  if (box.inlineLevel) {
    // An atomic inline (an inline-block, inline-flex or inline-grid) is its own formatting context, laid out in the room its line gives it and put where the line says after:
    // how it is laid out depends on what it is asked alone, as a block's does. (Not a replaced one, which is quick to lay out, nor a table, whose wrapper is laid out by its own rules.)
    if (InlineAtomMemoOff() || box.replaced) return false;
    const Display own = box.style->display;
    if (own != Display::InlineBlock && own != Display::InlineFlowRoot && own != Display::InlineFlex && own != Display::InlineGrid) return false;
    // (Its width is fit to its contents, which follows the scrollbars of what is in it: not for one with something that scrolls by itself in it, as for a float.)
    if (!PlacedFromInputsAlone(box) || (box.FeaturesBelow() & Box::kOutOfFlow)) return false;
    const Box* container = box.parent;
    while (container && container->kind == Box::Kind::Inline) container = container->parent;
    if (!container || container->kind != Box::Kind::Block || container->style->writingMode != WritingMode::HorizontalTb) return false;
    switch (container->style->display) {
      case Display::Block: case Display::FlowRoot: case Display::ListItem: case Display::InlineBlock: case Display::InlineFlowRoot: break;
      default: return false;
    }
    for (const Box* p = container; p; p = p->parent) {
      if (p->style->IsMulticol()) return false;
    }
    return true;
  }
  if (box.parent->kind != Box::Kind::Block) return false;
  // (A float is laid out as a box of its own formatting context, as wide as its contents: how it is laid out does not depend on where it is put, which the parent works out after.)
  if (box.style->IsFloating()) {
    const Display d = box.parent->style->display;
    if (d != Display::Block && d != Display::FlowRoot && d != Display::ListItem) return false;
    // (The width of a float follows the scrollbars of what is in it, which a layout made again finds: not for one with something that scrolls by itself in it.)
    const std::function<bool(const Box&)> scrolls = [&](const Box& b) {
      const BoxStyle& st = b.style->Physical();
      if (st.overflowX == Overflow::Auto || st.overflowY == Overflow::Auto) return true;
      for (const auto& c : b.children) if (scrolls(*c)) return true;
      return false;
    };
    if (scrolls(box)) return false;
  }
  switch (box.parent->style->display) {
    case Display::Block: case Display::FlowRoot: case Display::ListItem: break;
    case Display::Flex: case Display::InlineFlex: case Display::Grid: case Display::InlineGrid: if (NoItemMemo()) return false; break;
    // A table's cells: what one holds is laid out in the width its columns give it (forceWidth), with the borders and the paddings the table gave it, which it is asked
    // with; the table sizes and places it after, and moves what it holds for vertical-align (see LayoutTable, which takes that back where a cell is given back). A page of
    // code in a table laid out every one of its cells again for each change anywhere in it: a line that was hovered was 80 million instructions.
    case Display::TableRow: {
      static const bool off = std::getenv("SOLAR_NO_CELL_MEMO") != nullptr;
      if (off || box.style->display != Display::TableCell) return false;
      break;
    }
    default: return false;
  }
  for (const Box* p = box.parent; p; p = p->parent) {
    if (p->style->IsMulticol()) return false;
  }
  // (A subgrid takes its tracks, and its items' baselines, from the grid around it: what is placed in it is not placed by it alone.)
  if (IsGridDisplay(box.parent->style->display)) {
    const auto subgrid = [](const BoxStyle& st) { return st.gridTemplateColumns.rfind("subgrid", 0) == 0 || st.gridTemplateRows.rfind("subgrid", 0) == 0; };
    if (subgrid(*box.parent->style) || subgrid(*box.style)) return false;
    for (const Box* p = box.parent->parent; p; p = p->parent) {
      if (!IsGridDisplay(p->style->display)) break;
      if (subgrid(*p->style)) return false;
    }
  }
  return true;
}

// A block container whose writing mode is not its parent's is an independent formatting context.
bool DiffersInWritingMode(const Box& box) { return box.parent && box.parent->kind == Box::Kind::Block && !box.anonymous && box.style->writingMode != box.parent->style->writingMode; }

bool Establishes(const Box& box) {
  const BoxStyle& s = *box.style;
  const bool plainBlock = !box.replaced && !IsFlexDisplay(s.display) && !IsGridDisplay(s.display) && !IsTableDisplay(s.display) && s.display != Display::TableCell;
  const bool contentAligned = plainBlock && s.alignContent.kind != Align::Kind::Normal && s.alignContent.kind != Align::Kind::Stretch && s.alignContent.kind != Align::Kind::Auto;
  return s.CreatesBlockFormattingContext() || IsRootBox(box) || box.forceBfc || contentAligned || s.display == Display::TableCell || DiffersInWritingMode(box);
}

}  // namespace

void ResetStatics(Box& box) {
  for (auto& c : box.children) {
    if (c->kind == Box::Kind::Block && c->style->IsOutOfFlow()) c->staticX = c->staticY = 0;
    else if (c->kind == Box::Kind::Inline) ResetStatics(*c);
  }
}

// Whether the box, or one under it, scrolls when its contents overflow (an overflow of auto): the scrollbars an earlier pass found stay in a layout made again (keepScrollbars) for those boxes only.
bool SubtreeHasAutoOverflow(const Box& box) {
  if (box.autoOverflowBelow >= 0) return box.autoOverflowBelow != 0;
  const BoxStyle& st = box.style->Physical();
  bool has = st.overflowX == Overflow::Auto || st.overflowY == Overflow::Auto;
  for (const auto& c : box.children) if (!has && SubtreeHasAutoOverflow(*c)) has = true;
  box.autoOverflowBelow = has ? 1 : 0;
  return has;
}

namespace {

// Whether nothing of the flex item or under it reads the height of its containing block (see Box::kHeights): asked again with another, it is laid out as it was.
bool CbHeightFree(const Box& box) {
  static const bool off = std::getenv("SOLAR_CB_HEIGHT_STRICT") != nullptr;
  // Only for a flex item, whose container gives it its height in the passes it is laid out in: a grid or a table hands its items heights that tell its passes apart.
  if (off || !box.parent || !IsFlexDisplay(box.parent->style->display) || (box.FeaturesBelow() & (Box::kHeights | Box::kOutOfFlow | Box::kVertical))) return false;
  const dom::Document* document = box.node ? box.node->nodeDocument : nullptr;
  return document && document->mode == dom::Document::Mode::NoQuirks;
}

// Whether the box is asked for the height it came to by itself when it was laid out that way, and nothing of it or under it tells a height that is given from one that is not
// (a flex item measured and then given its measure as its main size): it comes to the same.
bool ForcedAsItWas(const LayoutMemo& memo, const LayoutContext& lc, const Box& box) {
  if (Known(memo.forceHeight) || !Known(lc.forceHeight) || !CbHeightFree(box)) return false;
  const double content = memo.height - memo.border.Vertical() - memo.padding.Vertical() - memo.scrollbar.Vertical();
  return content == lc.forceHeight;
}

// Whether the box, laid out again in a viewport of another height, comes to the same: the height of the viewport reaches it only through the containing blocks it is given
// (which the memo compares), unless something under it is placed against the viewport or is in another writing mode. (A horizontal scrollbar that the first layout of a
// long page found it needs took fifteen pixels off the viewport's height, and the whole page was laid out again.)
bool ViewportHeightFree(const Box& box) {
  static const bool off = std::getenv("SOLAR_VIEWPORT_HEIGHT_STRICT") != nullptr;
  return !off && !(box.FeaturesBelow() & (Box::kOutOfFlow | Box::kVertical));
}

bool MemoMatches(const LayoutMemo& memo, LayoutContext& lc, const Box& box, double cbWidth, double cbHeight, bool shrinkToFit) {
  return memo.valid && memo.shrinkToFit == shrinkToFit && memo.keepOwnFrame == lc.keepOwnFrame && memo.keepScrollbars == (lc.tree.keepScrollbars && SubtreeHasAutoOverflow(box)) &&
         SameNumber(memo.cbWidth, cbWidth) && (SameNumber(memo.cbHeight, cbHeight) || CbHeightFree(box)) && SameNumber(memo.forceWidth, lc.forceWidth) &&
         (SameNumber(memo.forceHeight, lc.forceHeight) || ForcedAsItWas(memo, lc, box)) &&
         SameNumber(memo.availOverride, lc.availOverride) && SameNumber(memo.inlineCbHeight, box.style->IsMulticol() ? lc.inlineCbHeight : kNaN) && memo.viewportWidth == lc.viewportWidth && (memo.viewportHeight == lc.viewportHeight || ViewportHeightFree(box));
}

// Two ways of laying a box out that differ only in the width of its containing block, and came to the same box (its size, its edges, its baselines): what is under it is
// laid out the same in both, for it is laid out in the box's content box (nothing under it is placed by a box above it, nor in another writing mode, nor sticky). The
// box is then as it was laid out in either. (A flex row's items, measured and placed in a container of another width, were each laid out again where they were.)
bool SameWayForContents(const Box& box, const LayoutMemo& a, const LayoutMemo& b) {
  static const bool off = std::getenv("SOLAR_NO_SAME_WAY") != nullptr;
  if (off || !a.valid || !b.valid) return false;
  const auto same = [](Coord x, Coord y) { return x.v == y.v || (std::isnan(x.v) && std::isnan(y.v)); };
  const auto sameEdges = [&](const Edges& x, const Edges& y) { return same(x.top, y.top) && same(x.right, y.right) && same(x.bottom, y.bottom) && same(x.left, y.left); };
  if (a.shrinkToFit != b.shrinkToFit || a.keepOwnFrame != b.keepOwnFrame || a.keepScrollbars != b.keepScrollbars || !same(a.cbHeight, b.cbHeight) ||
      !same(a.forceWidth, b.forceWidth) || !same(a.forceHeight, b.forceHeight) || !same(a.availOverride, b.availOverride) || !same(a.inlineCbHeight, b.inlineCbHeight) ||
      !same(a.viewportWidth, b.viewportWidth) || !same(a.viewportHeight, b.viewportHeight))
    return false;
  if (!same(a.width, b.width) || !same(a.height, b.height) || !same(a.ownWidth, b.ownWidth) || !same(a.ownHeight, b.ownHeight) || !sameEdges(a.margin, b.margin) ||
      !sameEdges(a.border, b.border) || !sameEdges(a.padding, b.padding) || !sameEdges(a.scrollbar, b.scrollbar) || a.scrollbarForce[0] != b.scrollbarForce[0] ||
      a.scrollbarForce[1] != b.scrollbarForce[1] || a.collapsedThrough != b.collapsedThrough || !same(a.topPositive, b.topPositive) || !same(a.topNegative, b.topNegative) ||
      !same(a.bottomPositive, b.bottomPositive) || !same(a.bottomNegative, b.bottomNegative) || !same(a.baseline, b.baseline) || !same(a.firstBaseline, b.firstBaseline) ||
      !same(a.minContent, b.minContent) || !same(a.maxContent, b.maxContent) || !same(a.ownFirstBaseline, b.ownFirstBaseline) || !same(a.ownLastBaseline, b.ownLastBaseline) ||
      !same(a.staticX, b.staticX) || !same(a.staticY, b.staticY) || !same(a.shiftX, b.shiftX) || !same(a.shiftY, b.shiftY))
    return false;
  if (box.kind != Box::Kind::Block || box.inlineLevel || box.style->IsOutOfFlow() || box.style->IsFloating() || (box.FeaturesBelow() & (Box::kOutOfFlow | Box::kVertical | Box::kSticky)))
    return false;
  for (const Box* p = &box; p; p = p->parent) {
    if (p->Mode() != WritingMode::HorizontalTb || p->style->IsMulticol()) return false;
  }
  return true;
}

// A box whose layout does not read the width of its containing block, when its own width is given to it (a flex item's): no percentage in its width, its margins
// and paddings (those of the top and bottom are of that width too) or its limits, and nothing under it that is placed by a box above it, in another writing mode,
// sticky; nor replaced or a control, nor in columns. What is under it reads its own width, which is given. (The items of a flex row in a container of another width were
// laid out anew, the first time.)
bool CbWidthFree(const LayoutMemo& memo, LayoutContext& lc, const Box& box, double cbWidth, double cbHeight, bool shrinkToFit) {
  static const bool off = std::getenv("SOLAR_NO_CB_FREE") != nullptr;
  if (off || !memo.valid || !Known(lc.forceWidth) || box.kind != Box::Kind::Block || box.inlineLevel || box.replaced || box.formControl || box.anonymous) return false;
  const BoxStyle& s = *box.style;
  if (s.IsOutOfFlow() || s.IsFloating() || s.IsMulticol() || s.width.IsPercentage() || s.minWidth.IsPercentage() || s.maxWidth.IsPercentage() || s.containSizeInline) return false;
  for (int i = 0; i < 4; ++i) if (s.margin[i].IsPercentage() || s.padding[i].IsPercentage() || s.margin[i].IsAnchor() || s.padding[i].IsAnchor()) return false;
  if (box.FeaturesBelow() & (Box::kOutOfFlow | Box::kVertical | Box::kSticky)) return false;
  for (const Box* p = &box; p; p = p->parent) {
    if (p->Mode() != WritingMode::HorizontalTb || p->style->IsMulticol()) return false;
  }
  // (Everything else the way was asked with is as it was.)
  LayoutMemo same = memo;
  same.cbWidth = cbWidth;
  return MemoMatches(same, lc, box, cbWidth, cbHeight, shrinkToFit);
}

void RestoreFromMemo(Box& box, const LayoutMemo& memo) {
  box.x = memo.x; box.y = memo.y; box.width = memo.width; box.height = memo.height; box.ownWidth = memo.ownWidth; box.ownHeight = memo.ownHeight;
  box.margin = memo.margin; box.border = memo.border; box.padding = memo.padding; box.SetScrollbar(memo.scrollbar);
  box.scrollbarForce[0] = memo.scrollbarForce[0]; box.scrollbarForce[1] = memo.scrollbarForce[1];
  box.topPositive = memo.topPositive; box.topNegative = memo.topNegative; box.bottomPositive = memo.bottomPositive; box.bottomNegative = memo.bottomNegative;
  box.collapsedThrough = memo.collapsedThrough;
  box.staticX = memo.staticX; box.staticY = memo.staticY; box.SetShift(memo.shiftX, memo.shiftY);
  box.baseline = memo.baseline; box.firstBaseline = memo.firstBaseline; box.minContent = memo.minContent; box.maxContent = memo.maxContent;
  box.ownFirstBaseline = memo.ownFirstBaseline; box.ownLastBaseline = memo.ownLastBaseline;
}

void StoreInMemo(LayoutMemo& memo, const LayoutMemo& key, const Box& box) {
  memo = key;
  memo.valid = true;
  memo.x = box.x; memo.y = box.y; memo.width = box.width; memo.height = box.height; memo.ownWidth = box.ownWidth; memo.ownHeight = box.ownHeight;
  memo.margin = box.margin; memo.border = box.border; memo.padding = box.padding; memo.scrollbar = box.Scrollbar();
  memo.scrollbarForce[0] = box.scrollbarForce[0]; memo.scrollbarForce[1] = box.scrollbarForce[1];
  memo.topPositive = box.topPositive; memo.topNegative = box.topNegative; memo.bottomPositive = box.bottomPositive; memo.bottomNegative = box.bottomNegative;
  memo.collapsedThrough = box.collapsedThrough;
  memo.staticX = box.staticX; memo.staticY = box.staticY; memo.shiftX = box.ShiftX(); memo.shiftY = box.ShiftY();
  memo.baseline = box.baseline; memo.firstBaseline = box.firstBaseline; memo.minContent = box.minContent; memo.maxContent = box.maxContent;
  memo.ownFirstBaseline = box.ownFirstBaseline; memo.ownLastBaseline = box.ownLastBaseline;
}

}  // namespace

// A box is left as it was when it is asked to be laid out in a way it was laid out in before and nothing under it changed. It keeps the last two ways, and which of them the
// boxes under it are as laid out in now: asked in the way that one was, nothing under it needs to move; asked in the other, its own size and place are given back from that
// way and what is under it stays as the first left it, to be put right by the next time it is asked in that way (a parent that measures an item and then stretches it asks in
// two ways each time it is laid out, and the second is the one that counts). When a layout ends with such a box still not put right, it is made again the strict way.
void LayoutBlockLevel(LayoutContext& lc, Box& box, double cbWidth, double cbHeight, bool shrinkToFit) {
  static const bool disabled = std::getenv("SOLAR_NOMEMO") != nullptr;
  static const bool oneSlot = std::getenv("SOLAR_ONE_MEMO_SLOT") != nullptr;
  const bool eligible = !disabled && MemoEligible(box);
  const bool establishes = eligible && Establishes(box);
  const bool floatsEmpty = !lc.bfc || lc.bfc->floats.empty();
  // Floats that all end above where the box begins are nothing to its layout (no line of it is beside one, nothing in it is cleared past one): it is laid out as if
  // there were none, and kept or given back as such. A page with a float at its top (a sidebar, the picture at the head of an article) laid out every block after it
  // again at each change of the page: an article of 300 000 px, 53 ms for a class on its body. (Where it really goes is checked against where it was thought to go by
  // the box it is in: that it was laid out so counts as looking at the floats, and a box that goes higher is laid out again there.)
  static const bool noFloatsAbove = std::getenv("SOLAR_NO_FLOATS_ABOVE") != nullptr;
  const bool floatsAbove = !floatsEmpty && !noFloatsAbove && eligible && !establishes && !box.inlineLevel && !box.style->IsFloating() && lc.bfc->lowest <= lc.boxY - 0.01;
  const size_t floatsAtStart = lc.bfc ? lc.bfc->floats.size() : 0;
  int hit = -1;
  if (!box.memoStrict && box.node && box.node->IsElement() && static_cast<dom::Element*>(box.node)->layoutMemoStrict) {
    box.memoStrict = true;
    if (dom::Document* document = box.node->nodeDocument) document->layoutStrictRecent |= 1;  // (let go of at the next layout: see UpdateLayout)
  }  // (it was left unsettled before, as another box of the element)
  if (eligible && (floatsEmpty || establishes || floatsAbove)) {
    if (box.memoDesc >= 0 && MemoMatches(box.Memo(box.memoDesc), lc, box, cbWidth, cbHeight, shrinkToFit)) hit = box.memoDesc;
    else if (box.memoDesc >= 0 && !box.memoStrict && !lc.tree.strictMemo && CbWidthFree(box.Memo(box.memoDesc), lc, box, cbWidth, cbHeight, shrinkToFit)) {
      hit = box.memoDesc;
      box.Memo(hit).cbWidth = cbWidth;  // (it is the way it is asked in now)
    } else if (!lc.tree.strictMemo && !box.memoStrict && !oneSlot && !box.inlineLevel) {  // (an atomic inline is given back only as its contents are: the line may not ask it again)
      for (int j = 0; j < Box::kMemoSlots && hit < 0; ++j) {
        if (j != box.memoDesc && box.MemoAt(j) && MemoMatches(*box.MemoAt(j), lc, box, cbWidth, cbHeight, shrinkToFit)) hit = j;
      }
    }
  }
  if (hit >= 0) {
    RestoreFromMemo(box, box.Memo(hit));
    if (hit != box.memoDesc && SameWayForContents(box, box.Memo(hit), box.Memo(box.memoDesc))) {
      box.memoInconsistent = false;
    } else if (hit != box.memoDesc) {
      if (!box.memoInconsistent) lc.tree.memoInconsistent.push_back(&box);
      box.memoInconsistent = true;
    } else {
      box.memoInconsistent = false;
    }
    box.SetSticky(0, 0);
    box.hitSerial = static_cast<uint32_t>(lc.tree.serial);
    if (floatsAbove) ++lc.floatEvents;
    // (What a layout takes from the context for the box laid out is used up.)
    lc.forceWidth = lc.forceHeight = lc.availOverride = kNaN;
    lc.keepOwnFrame = false;
  } else {
    const uint64_t events = lc.floatEvents;
    box.converted = false;
    box.hitSerial = ~static_cast<uint32_t>(lc.tree.serial);  // (laid out anew in this tree: not as it was, should a round after leave it so)
    // Where the boxes taken out of the flow would have been is worked out again by this layout (what the last one left is in another frame by now).
    if (!box.style->IsOutOfFlow()) box.staticX = box.staticY = 0;
    ResetStatics(box);
    LayoutMemo key;
    key.cbWidth = cbWidth; key.cbHeight = cbHeight; key.forceWidth = lc.forceWidth; key.forceHeight = lc.forceHeight; key.availOverride = lc.availOverride; key.inlineCbHeight = box.style->IsMulticol() ? lc.inlineCbHeight : kNaN;  // (only what is laid out as an inline-block asks for it: a box in the flow sets its own for its inline content)
    key.viewportWidth = lc.viewportWidth; key.viewportHeight = lc.viewportHeight; key.shrinkToFit = shrinkToFit; key.keepOwnFrame = lc.keepOwnFrame; key.keepScrollbars = lc.tree.keepScrollbars && SubtreeHasAutoOverflow(box);
    LayoutBlockLevelDetecting(lc, box, cbWidth, cbHeight, shrinkToFit);
    box.memoInconsistent = false;  // (laid out as asked: what is under it is as it is now)
    if (eligible && ((floatsEmpty && lc.floatEvents == events) || establishes || (floatsAbove && lc.bfc->floats.size() == floatsAtStart))) {
      // The way it was laid out before this one stays, in the other slot; the one the contents were left in is the one that is not written over.
      int slot = 0;
      if (box.memoDesc >= 0) slot = (box.memoDesc + 1) % Box::kMemoSlots;
      else if (box.MemoValid(0)) slot = 1;
      if (oneSlot) slot = 0;
      for (int j = 0; j < Box::kMemoSlots; ++j) if (j != slot && oneSlot) box.Memo(j).valid = false;
      StoreInMemo(box.Memo(slot), key, box);
      box.memoDesc = static_cast<int8_t>(slot);
    } else {
      box.InvalidateMemos();
      box.memoDesc = -1;
    }
  }
  // A box laid out for the sizes of the contents of a box above it is laid out where the boxes between were not: what is under them is no longer as their last layout
  // left it, and they are not to be given back as if it were (a box in another writing mode in a grid in a grid was left as the outer grid measured it).
  static const bool noSizingMark = std::getenv("SOLAR_NO_SIZING_MARK") != nullptr;
  if (g_sizingDepth > 0 && !noSizingMark) {
    for (Box* p = box.parent; p && p->memoDesc >= 0; p = p->parent) p->memoDesc = -1;
  }
  if (box.node && box.node->IsElement() && !box.anonymous) {
    dom::Element* element = static_cast<dom::Element*>(box.node);
    element->scrollbarSeen[0] = box.scrollbarForce[0];
    element->scrollbarSeen[1] = box.scrollbarForce[1];
  }
}

void LayoutBlockLevelOnce(LayoutContext& lc, Box& box, double cbWidth, double cbHeight, bool shrinkToFit) {
  const BoxStyle& s = *box.style;
  // (Where the box is is worked out again, without what sticky positioning did to it.)
  box.SetSticky(0, 0);
  double forceWidth = lc.forceWidth, forceHeight = lc.forceHeight, availOverride = lc.availOverride;
  lc.forceWidth = lc.forceHeight = lc.availOverride = kNaN;
  const bool keepOwnFrame = lc.keepOwnFrame;
  lc.keepOwnFrame = false;
  // A box in another writing mode than the one it is in is laid out in its own: what it is given is turned round.
  if (!keepOwnFrame) {
    const Box* frameBox = box.parent;
    while (frameBox && frameBox->kind != Box::Kind::Block) frameBox = frameBox->parent;
    const WritingMode parentMode = frameBox ? frameBox->Mode() : WritingMode::HorizontalTb;
    if (Orthogonal(parentMode, s.writingMode)) {
      const double inlineSize = Known(cbHeight) ? cbHeight : (IsVertical(parentMode) ? lc.viewportWidth : lc.viewportHeight);
      cbHeight = cbWidth;
      cbWidth = inlineSize;
      std::swap(forceWidth, forceHeight);
      availOverride = kNaN;
      shrinkToFit = true;  // (The inline size of a box in another writing mode than its parent's is fit to its contents within the room there is.)
    }
  }
  Bfc* const savedBfc = lc.bfc;
  const double savedCbX = lc.cbX, savedBoxY = lc.boxY;
  const double savedContainerX = lc.containerX, savedContainerY = lc.containerY;

  ResolveEdges(box, cbWidth);
  ReserveScrollbars(box);
  const double extrasH = ExtrasHorizontal(box), sbH = box.Scrollbar().Horizontal(), sbV = box.Scrollbar().Vertical();
  const double extrasV = ExtrasVertical(box);
  const bool borderBox = s.boxSizing == BoxSizing::BorderBox;
  const bool autoLeft = s.margin[3].IsAuto(), autoRight = s.margin[1].IsAuto();
  double ml = MarginOf(s, 3, cbWidth), mr = MarginOf(s, 1, cbWidth);
  box.margin.top = MarginOf(s, 0, cbWidth);
  box.margin.bottom = MarginOf(s, 2, cbWidth);
  // The sizes of its contents stay from one layout to the next while nothing under it changes (the build forgets them for a box it changes and those around it), as
  // they are worked out from its styles and contents alone; not when they also come from how it or something under it was laid out: a scrollbar it was found to need, a box
  // in another writing mode (whose sizes come from its layout), an iframe, a replaced box or a control, contents whose first line is styled.
  static const bool noKeptSizes = std::getenv("SOLAR_NO_KEPT_SIZES") != nullptr;
  static const bool noLayoutSizes = std::getenv("SOLAR_NO_LAYOUT_SIZES") != nullptr;
  const uint8_t below = box.FeaturesBelow() & (Box::kScroller | Box::kVertical | Box::kIframe);
  const bool sizedHere = !noLayoutSizes && below == Box::kVertical && g_sizedThisLayout.count(&box);
  if (noKeptSizes || (below && !sizedHere) || box.replaced || box.formControl || s.containSizeInline || box.R().firstLineStyle) box.minContent = box.maxContent = -1;
  const double availableWidth = Known(availOverride) ? availOverride : cbWidth;

  // ---- width ----
  const auto contentFromSpecified = [&](double specified) { return borderBox ? std::max(0.0, specified - extrasH) : std::max(0.0, specified - sbH); };
  double width = kNaN;
  bool widthAuto = true;
  if (Known(forceWidth)) {
    width = forceWidth;
    widthAuto = false;
  } else if (box.replaced) {
    double rw, rh;
    ReplacedContentSize(box, cbWidth, cbHeight, rw, rh);
    width = rw;
    // A height it is given (stretched in a grid) with an automatic width gives the width by the ratio.
    if (Known(forceHeight) && s.width.IsAuto() && !s.containSizeInline) {
      double ratio = box.R().naturalRatio;
      if (ratio <= 0 && box.R().naturalWidth > 0 && box.R().naturalHeight > 0) ratio = box.R().naturalWidth / box.R().naturalHeight;
      if (s.aspectRatio > 0 && !s.aspectRatioAuto) ratio = s.aspectRatio;
      if (ratio > 0) width = std::max(0.0, forceHeight) * ratio;
    }
    widthAuto = false;
  } else if (s.width.kind == Length::Kind::MinContent || s.width.kind == Length::Kind::MaxContent || s.width.kind == Length::Kind::FitContent) {
    ComputeContentSizes(lc, box);
    if (s.width.kind == Length::Kind::MinContent) width = box.minContent;
    else if (s.width.kind == Length::Kind::MaxContent) width = box.maxContent;
    else width = std::min(std::max(double(box.minContent), availableWidth - ml - mr - extrasH), double(box.maxContent));
    widthAuto = false;
  } else if (s.width.kind == Length::Kind::Stretch && Known(availableWidth)) {
    // stretch: the margin box fills the containing block.
    width = std::max(0.0, availableWidth - ml - mr - extrasH);
    widthAuto = false;
  } else {
    const double specified = ResolveSize(s.width, cbWidth);
    if (Known(specified)) {
      width = contentFromSpecified(specified);
      widthAuto = false;
    }
  }
  const double stretchWidth = Known(availableWidth) ? std::max(0.0, availableWidth - ml - mr - extrasH) : kNaN;
  // What a keyword in the min or max width comes to, as a content width: NaN if it is not one.
  const auto keywordWidth = [&](const Length& l) -> double {
    if (l.kind == Length::Kind::Stretch) return stretchWidth;
    if (l.kind != Length::Kind::MinContent && l.kind != Length::Kind::MaxContent && l.kind != Length::Kind::FitContent) return kNaN;
    double mn, mx;
    if (box.replaced) {
      double rw, rh;
      ReplacedContentSize(box, cbWidth, cbHeight, rw, rh, true);
      mn = mx = rw;
    } else {
      ComputeContentSizes(lc, box);
      mn = box.minContent;
      mx = box.maxContent;
    }
    if (l.kind == Length::Kind::MinContent) return mn;
    if (l.kind == Length::Kind::MaxContent) return mx;
    return std::min(std::max(mn, Known(availableWidth) ? std::max(0.0, availableWidth - ml - mr - extrasH) : mx), mx);
  };
  const bool widthGiven = !widthAuto;  // (before a height and a ratio may make it)
  const auto clampWidth = [&](double w) {
    if (Known(forceWidth)) return w;
    const double maxW = ResolveSize(s.maxWidth, cbWidth);
    if (Known(maxW)) w = std::min(w, std::max(0.0, maxW - (borderBox ? extrasH : sbH)));
    else if (const double k = keywordWidth(s.maxWidth); Known(k)) w = std::min(w, k);
    const double minW = ResolveSize(s.minWidth, cbWidth);
    if (Known(minW)) w = std::max(w, std::max(0.0, minW - (borderBox ? extrasH : sbH)));
    else if (const double k = keywordWidth(s.minWidth); Known(k)) w = std::max(w, k);
    // The min and max heights carry over to the width through a ratio, where the width is not one that was given.
    if (s.aspectRatio > 0 && !s.aspectRatioAuto && !box.replaced && !widthGiven) {
      const auto transferred = [&](double h) {
        const double heightBox = std::max(borderBox ? h : h + extrasV, extrasV);
        return std::max(0.0, borderBox ? heightBox * s.aspectRatio - extrasH : (heightBox - extrasV) * s.aspectRatio);
      };
      const double maxH = ResolveSize(s.maxHeight, cbHeight);
      if (Known(maxH)) w = std::min(w, transferred(maxH));
      const double minH = ResolveSize(s.minHeight, cbHeight);
      if (Known(minH)) w = std::max(w, transferred(minH));
    }
    return w;
  };
  const bool isTable = IsTableDisplay(s.display) && !box.replaced;
  if (isTable && !Known(forceWidth)) {
    // A table is as wide as its columns want, within what there is, and never narrower than they can be.
    ComputeContentSizes(lc, box);
    const double available = std::max(0.0, availableWidth - ml - mr - extrasH);
    if (widthAuto) width = std::min(std::max(double(box.minContent), available), double(box.maxContent));
    else width = std::max(width, double(box.minContent));
    widthAuto = false;
    // Collapsed borders make the table's own border half of the collapsed ones; the width is as given.
  }
  // A ratio and a height that is given make the width (of the box that box-sizing says, which the border and the padding keep from being squashed to nothing).
  if (widthAuto && !Known(forceWidth) && !box.replaced && !isTable && s.aspectRatio > 0 && !s.aspectRatioAuto && (s.height.kind == Length::Kind::Px || s.height.IsPercentage())) {
    const double givenHeight = ResolveSize(s.height, cbHeight);
    if (Known(givenHeight)) {
      const double heightBox = std::max(borderBox ? givenHeight : givenHeight + extrasV, extrasV);
      const double widthBox = heightBox * s.aspectRatio;
      width = std::max(0.0, borderBox ? widthBox - extrasH : (heightBox - extrasV) * s.aspectRatio);
      widthAuto = false;
    }
  }
  if (widthAuto) {
    if (shrinkToFit || box.formControl) {
      ComputeContentSizes(lc, box);
      const double twice = box.formControl ? std::min(sbH, double(box.maxContent)) : 0;
      const double available = std::max(0.0, availableWidth - ml - mr - extrasH);
      width = std::min(std::max(box.minContent - twice, available), box.maxContent - twice);
    } else {
      width = std::max(0.0, availableWidth - ml - mr - extrasH);
    }
    width = clampWidth(width);
    if (!shrinkToFit) {
      const double rest = availableWidth - width - extrasH - ml - mr;
      if (rest != 0 && (autoLeft || autoRight) && (width != availableWidth - ml - mr - extrasH)) {
        if (autoLeft && autoRight) { ml = rest / 2; mr = rest / 2; if (rest < 0) { ml = 0; mr = rest; } }
        else if (autoLeft) ml = rest;
        else mr = rest;
      } else if (rest != 0 && !autoLeft && !autoRight && CbDirection(box) == Direction::Rtl) {
        ml += rest;
      } else if (rest != 0 && !autoLeft && !autoRight) {
        mr += rest;
      }
    }
  } else {
    width = clampWidth(width);
    if (!Known(forceWidth) && !shrinkToFit) {
      const double rest = availableWidth - width - extrasH - ml - mr;
      if (autoLeft && autoRight) {
        if (rest >= 0) { ml = rest / 2; mr = rest / 2; }
        else if (CbDirection(box) == Direction::Rtl) { ml = rest; mr = 0; }
        else { ml = 0; mr = rest; }
      } else if (autoLeft) {
        ml = rest;
      } else if (autoRight) {
        mr = rest;
      } else {
        if (CbDirection(box) == Direction::Rtl) ml += rest;
        else mr += rest;
      }
    }
  }
  box.margin.left = ml;
  box.margin.right = mr;
  box.width = width + extrasH;
  // The offset of the border box in the parent's content box is the left margin (a parent adds its own origin).
  box.x = ml;

  // ---- height basis for the children ----
  double specifiedHeight = Known(forceHeight) ? forceHeight : ResolveSize(s.height, cbHeight);
  if (Known(specifiedHeight) && !Known(forceHeight)) specifiedHeight = std::max(0.0, specifiedHeight - (borderBox ? extrasV : sbV));
  const double stretchHeight = Known(cbHeight) ? std::max(0.0, cbHeight - box.margin.top - box.margin.bottom - extrasV) : kNaN;
  if (!Known(forceHeight) && s.height.kind == Length::Kind::Stretch && Known(stretchHeight)) specifiedHeight = stretchHeight;
  // aspect-ratio gives a height from the width.
  double ratioHeight = kNaN;
  if (!box.replaced && s.aspectRatio > 0 && !Known(specifiedHeight) && !s.aspectRatioAuto) ratioHeight = borderBox ? std::max(0.0, (width + extrasH) / s.aspectRatio - extrasV) : width / s.aspectRatio;
  if (box.replaced && !Known(forceHeight)) {
    double rw, rh;
    ReplacedContentSize(box, cbWidth, cbHeight, rw, rh);
    // (when the width was forced, or is not what the style said once clamped, the height follows the ratio)
    if (Known(forceWidth) || std::fabs(width - rw) > 1e-9) {
      double ratio = box.R().naturalRatio;
      if (ratio <= 0 && box.R().naturalWidth > 0 && box.R().naturalHeight > 0) ratio = box.R().naturalWidth / box.R().naturalHeight;
      if (ratio <= 0 && box.R().attrWidth > 0 && box.R().attrHeight > 0) ratio = box.R().attrWidth / box.R().attrHeight;
      if (s.aspectRatio > 0 && !s.aspectRatioAuto) ratio = s.aspectRatio;
      const bool heightFixed = Known(ResolveSize(s.height, cbHeight)) || s.height.kind == Length::Kind::Stretch ;
      if (!heightFixed && ratio > 0) rh = width / ratio;
    }
    specifiedHeight = rh;
  }
  const double heightForChildren = Known(specifiedHeight) ? specifiedHeight : (Known(ratioHeight) ? ratioHeight : kNaN);

  // ---- contents ----
  box.collapsedThrough = false;
  box.baseline = -1;
  if (box.formControl && box.R().controlAscent >= 0) box.baseline = box.ContentTop() + box.R().controlAscent;
  double contentHeight = 0;
  // align-content other than normal puts the contents of a block container in the room it has, and makes it a formatting context.
  const bool plainBlock = !box.replaced && !IsFlexDisplay(s.display) && !IsGridDisplay(s.display) && !IsTableDisplay(s.display) && s.display != Display::TableCell;
  const bool contentAligned = plainBlock && s.alignContent.kind != Align::Kind::Normal && s.alignContent.kind != Align::Kind::Stretch && s.alignContent.kind != Align::Kind::Auto;
  const bool establishes = s.CreatesBlockFormattingContext() || IsRootBox(box) || box.forceBfc || contentAligned || s.display == Display::TableCell || DiffersInWritingMode(box);
  const bool heightIsAuto = !Known(specifiedHeight) && !Known(ratioHeight);
  const double minH = [&] {
    const double v = ResolveSize(s.minHeight, cbHeight);
    if (s.minHeight.kind == Length::Kind::Stretch && Known(stretchHeight)) return stretchHeight;
    return Known(v) ? std::max(0.0, v - (borderBox ? extrasV : sbV)) : 0.0;
  }();
  // A box's top margin is the first child's too if nothing is between them.
  const bool topOpen = !establishes && box.border.top == 0 && box.padding.top == 0;
  const bool bottomOpen = !establishes && box.border.bottom == 0 && box.padding.bottom == 0 && heightIsAuto && minH == 0;
  box.topPositive = std::max(0.0, double(box.margin.top));
  box.topNegative = std::min(0.0, double(box.margin.top));
  box.bottomPositive = std::max(0.0, double(box.margin.bottom));
  box.bottomNegative = std::min(0.0, double(box.margin.bottom));

  // The formatting context the contents are in, and where the content box is in it.
  Bfc ownBfc;
  double contentLeftBfc, contentTopBfc;
  if (establishes) {
    lc.bfc = &ownBfc;
    contentLeftBfc = 0;
    contentTopBfc = 0;
  } else {
    contentLeftBfc = lc.cbX + ml + box.border.left + box.padding.left;
    contentTopBfc = lc.boxY + box.border.top + box.padding.top;
  }
  lc.containerX = contentLeftBfc;
  lc.containerY = contentTopBfc;
  Bfc fallback;
  if (!lc.bfc) lc.bfc = &fallback;

  bool hasContent = false;
  if (box.replaced) {
    contentHeight = Known(specifiedHeight) ? specifiedHeight : 0;
    hasContent = true;
  } else if (s.display == Display::Ruby && !box.children.empty() && box.children[0]->R().rubyRole != 0) {
    lc.cbX = contentLeftBfc;
    LayoutRuby(lc, box, width, contentHeight);
    hasContent = true;
  } else if (IsFlexDisplay(s.display)) {
    lc.cbX = contentLeftBfc;
    LayoutFlex(lc, box, width, heightForChildren, contentHeight);
    for (auto& c : box.children) if (!c->style->IsOutOfFlow()) hasContent = true;
  } else if (IsTableDisplay(s.display) && !box.replaced) {
    lc.cbX = contentLeftBfc;
    LayoutTable(lc, box, width, heightForChildren, contentHeight);
    for (auto& c : box.children) if (!c->style->IsOutOfFlow()) hasContent = true;
  } else if (IsGridDisplay(s.display)) {
    lc.cbX = contentLeftBfc;
    LayoutGrid(lc, box, width, heightForChildren, contentHeight);
    for (auto& c : box.children) if (!c->style->IsOutOfFlow()) hasContent = true;
  } else if (s.IsMulticol() && plainBlock) {
    lc.cbX = contentLeftBfc;
    LayoutMulticol(lc, box, width, heightForChildren, contentHeight);
    hasContent = !box.children.empty();
  } else if (box.hasInlineContent) {
    double baseline = -1;
    lc.inlineCbHeight = heightForChildren;
    contentHeight = LayoutInlineContent(lc, box, width, baseline);
    box.baseline = baseline >= 0 ? box.ContentTop() + baseline : -1;
    hasContent = !box.lines.empty();
  } else {
    lc.cbX = contentLeftBfc;
    LayoutBlockChildren(lc, box, width, heightForChildren, topOpen, bottomOpen, contentLeftBfc, contentTopBfc, contentHeight);
    for (auto& c : box.children) {
      if (!c->style->IsOutOfFlow() && !c->style->IsFloating() && !c->collapsedThrough) hasContent = true;
    }
  }
  if (!IsFlexDisplay(s.display) && !IsGridDisplay(s.display) && !(s.display == Display::Ruby && box.baseline >= 0)) {
    box.firstBaseline = -1;
    if (box.hasInlineContent && !box.lines.empty()) {
      box.firstBaseline = box.lines[0].rect.y + box.lines[0].baseline;
    } else if (!box.hasInlineContent) {
      for (auto& c : box.children) {
        if (c->style->IsOutOfFlow() || c->collapsedThrough || c->firstBaseline < 0) continue;
        box.firstBaseline = c->y + c->firstBaseline;
        break;
      }
    }
  }
  // A list item's marker sits outside, level with its first line.
  for (auto& c : box.children) {
    if (!c->outsideMarker) continue;
    lc.forceWidth = lc.forceHeight = kNaN;
    lc.cbX = 0;
    lc.boxY = 0;
    LayoutBlockLevel(lc, *c, width, kNaN, true);
    const double markerBaseline = c->firstBaseline >= 0 ? c->firstBaseline : c->height;
    const double itemBaseline = box.firstBaseline >= 0 ? box.firstBaseline - 0 : box.ContentTop() + markerBaseline;
    c->x = box.ContentLeft() - c->width;
    c->y = itemBaseline - markerBaseline;
    c->margin = Edges();
  }
  // A box that is its own formatting context holds the floats in it.
  if (establishes && heightIsAuto) contentHeight = std::max(contentHeight, ownBfc.lowest - contentTopBfc);
  double usedHeight;
  if (Known(specifiedHeight)) usedHeight = specifiedHeight;
  else if (Known(ratioHeight)) usedHeight = ratioHeight;
  else if (s.containSizeBlock && (!IsGridDisplay(s.display) || s.gridLanes) && (s.containIntrinsicHeightAuto || s.contentVisibilityAuto) && s.skipContents && box.element() && box.element()->X().lastRenderedHeight >= 0) usedHeight = box.element()->X().lastRenderedHeight;
  else usedHeight = s.containSizeBlock && (!IsGridDisplay(s.display) || s.gridLanes) ? (s.containIntrinsicHeightSet ? s.containIntrinsicHeight.value : (box.R().emptyHeight >= 0 ? box.R().emptyHeight : box.formControl ? box.R().naturalHeight : 0)) : (box.formControl ? box.R().naturalHeight : contentHeight);
  if (!Known(forceHeight)) {
    const double maxH = ResolveSize(s.maxHeight, cbHeight);
    if (Known(maxH)) usedHeight = std::min(usedHeight, std::max(0.0, maxH - (borderBox ? extrasV : sbV)));
    else if (s.maxHeight.kind == Length::Kind::Stretch && Known(stretchHeight)) usedHeight = std::min(usedHeight, stretchHeight);
    // The intrinsic keywords in the block axis are the height of the contents.
    const auto intrinsicKeyword = [](const Length& l) { return l.kind == Length::Kind::MinContent || l.kind == Length::Kind::MaxContent || l.kind == Length::Kind::FitContent; };
    if (intrinsicKeyword(s.maxHeight)) usedHeight = std::min(usedHeight, contentHeight);
    usedHeight = std::max(usedHeight, minH);
    if (intrinsicKeyword(s.minHeight)) usedHeight = std::max(usedHeight, contentHeight);
  }
  usedHeight = std::max(0.0, usedHeight);
  box.height = usedHeight + extrasV;
  if (contentAligned || (s.display == Display::TableCell && false)) {
    const double free = usedHeight - contentHeight;
    double offset = 0;
    switch (s.alignContent.kind) {
      case Align::Kind::End: case Align::Kind::FlexEnd: case Align::Kind::LastBaseline: offset = free; break;
      case Align::Kind::Center: case Align::Kind::SpaceAround: case Align::Kind::SpaceEvenly: offset = free / 2; break;
      default: break;
    }
    if (free < 0 && !s.alignContent.unsafe) offset = 0;
    if (offset != 0) ShiftContents(box, offset);
  }

  // Layout containment: the box has no baseline of its own to give (https://www.w3.org/TR/css-contain-2/#containment-layout).
  if (s.containLayout) box.baseline = box.firstBaseline = -1;
  // Empty: the margins collapse through it.
  box.collapsedThrough = !establishes && !box.replaced && heightIsAuto && usedHeight == 0 && box.border.Vertical() == 0 && box.padding.Vertical() == 0 && minH == 0 && !hasContent;
  if (box.collapsedThrough) {
    // Its top and bottom margins, and those that came out of it, are one set.
    const double positive = std::max(box.topPositive, box.bottomPositive), negative = std::min(box.topNegative, box.bottomNegative);
    box.topPositive = box.bottomPositive = positive;
    box.topNegative = box.bottomNegative = negative;
  }

  // position: relative moves the box and its contents, and nothing else.
  double shiftX = 0, shiftY = 0;
  if (s.position == Position::Relative) {
    const double left = ResolveSize(s.inset[3], cbWidth), right = ResolveSize(s.inset[1], cbWidth);
    const double top = ResolveSize(s.inset[0], cbHeight), bottom = ResolveSize(s.inset[2], cbHeight);
    if (Known(left)) shiftX = left;
    else if (Known(right)) shiftX = -right;
    if (CbDirection(box) == Direction::Rtl && Known(left) && Known(right)) shiftX = -right;
    if (Known(top)) shiftY = top;
    else if (Known(bottom)) shiftY = -bottom;
  box.SetShift(shiftX, shiftY);
  }

  // The baselines of a scroll container are kept within its border box: what overflows it does not count.
  if (s.overflowY != Overflow::Visible && s.overflowY != Overflow::Clip && !box.replaced) {
    if (box.firstBaseline >= 0) box.firstBaseline = std::min(std::max(double(box.firstBaseline), 0.0), double(box.height));
    if (box.baseline >= 0) box.baseline = std::min(std::max(double(box.baseline), 0.0), double(box.height));
  }
  box.ownFirstBaseline = box.firstBaseline;
  box.ownLastBaseline = box.baseline;
  // In vertical-lr the line is over at the right but the block starts at the left: from the start of the block a baseline is as far as the line is thick without the room over it.
  if (box.Mode() == WritingMode::VerticalLr && plainBlock) {
    if (box.hasInlineContent && !box.lines.empty()) {
      const Line& first = box.lines.front();
      const Line& last = box.lines.back();
      box.ownFirstBaseline = first.rect.y + first.rect.height - first.baseline;
      box.ownLastBaseline = last.rect.y + last.rect.height - last.baseline;
    } else if (!box.hasInlineContent) {
      box.ownFirstBaseline = box.ownLastBaseline = -1;
      for (auto& c : box.children) {
        if (c->style->IsOutOfFlow() || c->collapsedThrough || c->ownFirstBaseline < 0 || Orthogonal(box.Mode(), c->Mode())) continue;
        if (box.ownFirstBaseline < 0) box.ownFirstBaseline = c->y + c->ownFirstBaseline;
        box.ownLastBaseline = c->y + c->ownLastBaseline;
      }
    }
  }
  if (keepOwnFrame) {
    box.ownWidth = box.width;
    box.ownHeight = box.height;
  } else {
    AdaptToParentFrame(box);
  }
  lc.bfc = savedBfc;
  lc.cbX = savedCbX;
  lc.boxY = savedBoxY;
  lc.containerX = savedContainerX;
  lc.containerY = savedContainerY;
}

// ---- Positioned boxes ----

namespace {

struct CbRect {
  double x, y, width, height;
  const Box* box = nullptr;  // the box it is the padding box of, when it is one
};

bool IsPositioned(const Box& b) { return b.style->position != Position::Static; }

// (`known`: a box whose border box is already worked out, as `knownRect`: used if it is the one.)
CbRect ContainingBlockOf(LayoutContext& lc, const Box& box, const Box* known = nullptr, const Rect* knownRect = nullptr) {
  const bool fixed = box.style->position == Position::Fixed;
  for (const Box* p = box.parent; p; p = p->parent) {
    if (p->parent == nullptr) break;  // the initial containing block
    if (!(fixed ? p->style->containsPositioned : (IsPositioned(*p) || p->style->containsPositioned))) continue;
    if (p->kind == Box::Kind::Block) {
      const Rect r = p == known && knownRect ? *knownRect : AbsoluteBorderBox(*p);
      return {r.x + p->border.left, r.y + p->border.top, r.width - p->border.Horizontal(), r.height - p->border.Vertical(), p};
    }
    // An inline box: the box around its fragments.
    const Box* container = p->parent;
    while (container && container->kind != Box::Kind::Block) container = container->parent;
    if (!container || p->fragments.empty()) continue;
    const Rect origin = AbsoluteBorderBox(*container);
    double l = 1e18, t = 1e18, r = -1e18, b = -1e18;
    for (const Rect& f : p->fragments) {
      l = std::min(l, f.x);
      t = std::min(t, f.y);
      r = std::max(r, f.Right());
      b = std::max(b, f.Bottom());
    }
    return {origin.x + l + p->border.left, origin.y + t + p->border.top, r - l - p->border.Horizontal(), b - t - p->border.Vertical()};
  }
  return {0, 0, lc.viewportWidth, lc.viewportHeight, nullptr};
}

// The inset of an absolutely positioned box on a side (top, right, bottom, left) as getComputedStyle gives it: an offset that is not auto is the length in
// pixels, one that is auto is the distance that came out from the padding edge of the containing block to the margin edge of the box.
}  // namespace

double AbsoluteInset(const Box& box, int side, double viewportWidth, double viewportHeight) {
  const Box* holder = nullptr;
  double cx = 0, cy = 0, cw = viewportWidth, ch = viewportHeight;
  const bool fixed = box.style->position == Position::Fixed;
  for (const Box* p = box.parent; p; p = p->parent) {
    if (p->parent == nullptr) break;
    if (!(fixed ? p->style->containsPositioned : (IsPositioned(*p) || p->style->containsPositioned))) continue;
    if (p->kind != Box::Kind::Block) continue;
    const Rect r = AbsoluteBorderBox(*p);
    cx = r.x + p->border.left;
    cy = r.y + p->border.top;
    cw = r.width - p->border.Horizontal();
    ch = r.height - p->border.Vertical();
    holder = p;
    break;
  }
  (void)holder;
  const Length& given = (box.R().anchoredStyle ? box.R().anchoredStyle->Physical() : box.style->Physical()).inset[side];
  const double basis = side % 2 == 0 ? ch : cw;
  if (!given.IsAuto()) {
    const double v = ResolveSize(given, basis);
    if (Known(v)) return v;
  }
  const Rect r = AbsoluteBorderBox(box);
  switch (side) {
    case 0: return r.y - box.margin.top - cy;
    case 1: return cx + cw - (r.x + r.width + box.margin.right);
    case 2: return cy + ch - (r.y + r.height + box.margin.bottom);
    default: return r.x - box.margin.left - cx;
  }
}

namespace {

// ---- Alignment of positioned boxes (css-align-3 §5.3, css-flexbox-1 §4.1, css-grid-1 §9) ----

// Physical directions of the axes of a writing mode: (1,0) is rightwards, (0,1) downwards.
struct Dir {
  int x, y;
};
Dir Negate(Dir d) { return {-d.x, -d.y}; }
int Dot(Dir a, Dir b) { return a.x * b.x + a.y * b.y; }
// The way x (the lines, left to right) and y (block-start to block-end) of a frame run.
Dir FrameX(WritingMode m) { return m == WritingMode::HorizontalTb ? Dir{1, 0} : m == WritingMode::SidewaysLr ? Dir{0, -1} : Dir{0, 1}; }
Dir FrameY(WritingMode m) {
  switch (m) {
    case WritingMode::HorizontalTb: return {0, 1};
    case WritingMode::VerticalRl: case WritingMode::SidewaysRl: return {-1, 0};
    default: return {1, 0};
  }
}
Dir InlineStartDir(WritingMode m, Direction d) { return d == Direction::Ltr ? FrameX(m) : Negate(FrameX(m)); }

enum class Side { None, Start, Center, End };

Side SideOf(Align::Kind kind, bool inlineAxis, Direction direction, Direction own = Direction::Ltr) {
  switch (kind) {
    case Align::Kind::Auto: case Align::Kind::Normal: case Align::Kind::Stretch: return Side::None;
    case Align::Kind::Start: return inlineAxis && direction == Direction::Rtl ? Side::End : Side::Start;
    case Align::Kind::SelfStart: return inlineAxis && own == Direction::Rtl ? Side::End : Side::Start;
    case Align::Kind::End: return inlineAxis && direction == Direction::Rtl ? Side::Start : Side::End;
    case Align::Kind::SelfEnd: return inlineAxis && own == Direction::Rtl ? Side::Start : Side::End;
    case Align::Kind::FlexStart: case Align::Kind::Baseline: case Align::Kind::SpaceBetween: return Side::Start;
    case Align::Kind::LastBaseline: return Side::End;
    case Align::Kind::FlexEnd: return Side::End;
    case Align::Kind::Center: case Align::Kind::SpaceAround: case Align::Kind::SpaceEvenly: return Side::Center;
    case Align::Kind::Left: return inlineAxis ? Side::Start : Side::None;
    case Align::Kind::Right: return inlineAxis ? Side::End : Side::None;
  }
  return Side::None;
}

// Where in its static-position rectangle (or inset-modified containing block) the box goes along one axis. A flex container's
// children are aligned as if each were the only item.
Side StaticSide(const Box& a, const Box* parent, bool inlineAxis, WritingMode cbMode, Direction cbDirection, bool orthogonalToCb) {
  if (!parent || (parent->Mode() != a.Mode() && !orthogonalToCb)) {
    if (!parent) return Side::None;
  }
  const BoxStyle& ps = *parent->style;
  const BoxStyle& s = *a.style;
  if (IsFlexDisplay(ps.display)) {
    const bool row = ps.flexDirection == FlexDirection::Row || ps.flexDirection == FlexDirection::RowReverse;
    bool reversed = ps.flexDirection == FlexDirection::RowReverse || ps.flexDirection == FlexDirection::ColumnReverse;
    if (row && ps.direction == Direction::Rtl) reversed = !reversed;
    if (inlineAxis == row) {  // the main axis
      // As on the cross axis: an inset that is given places the box (`bottom: 0` of a fixed bar in a column container puts it at the bottom edge); only the
      // static position of a box with auto insets on this axis is aligned by justify-content.
      const Align::Kind own = (inlineAxis ? s.justifySelf : s.alignSelf).kind;
      if (own == Align::Kind::Auto || own == Align::Kind::Normal) {
        const bool mainVertical = row == IsVertical(parent->Mode());
        if (!s.inset[mainVertical ? 0 : 3].IsAuto() || !s.inset[mainVertical ? 2 : 1].IsAuto()) return Side::None;
      }
      const Align::Kind k = ps.justifyContent.kind;
      switch (k) {
        case Align::Kind::Normal: case Align::Kind::Stretch: case Align::Kind::FlexStart: case Align::Kind::SpaceBetween: return reversed ? Side::End : Side::Start;
        case Align::Kind::FlexEnd: return reversed ? Side::Start : Side::End;
        default: {
          const Side side = SideOf(k, inlineAxis, ps.direction);
          return side == Side::None ? Side::Start : side;
        }
      }
    }
    Align::Kind k = s.alignSelf.kind == Align::Kind::Auto ? ps.alignItems.kind : s.alignSelf.kind;
    // An inset that is given to a box whose alignment is not its own (align-self) is what places it, as in a block: only the static position is aligned.
    if (s.alignSelf.kind == Align::Kind::Auto || s.alignSelf.kind == Align::Kind::Normal) {
      const bool crossVertical = row == !IsVertical(parent->Mode());
      if (!s.inset[crossVertical ? 0 : 3].IsAuto() || !s.inset[crossVertical ? 2 : 1].IsAuto()) return Side::None;
    }
    // (The cross axis of a column is the inline axis, whose start is on the right in rtl.)
    const bool wrapReverse = (ps.flexWrap == FlexWrap::WrapReverse) != (!row && ps.direction == Direction::Rtl);
    if (k == Align::Kind::Normal || k == Align::Kind::Stretch || k == Align::Kind::Auto) k = Align::Kind::FlexStart;
    if (k == Align::Kind::FlexStart) return wrapReverse ? Side::End : Side::Start;
    if (k == Align::Kind::FlexEnd) return wrapReverse ? Side::Start : Side::End;
    const Side side = SideOf(k, inlineAxis, ps.direction);
    return side == Side::None ? Side::Start : side;
  }
  // (justify-self is about the lines of the containing block, which are this box's block axis when the two are orthogonal.)
  const bool cbInline = inlineAxis != orthogonalToCb;
  Align self = cbInline ? s.justifySelf : s.alignSelf;
  if (self.kind == Align::Kind::Auto && IsGridDisplay(ps.display)) {
    // As in a flex container: the container's alignment is for the static position. A box with an inset on the axis is placed, and stretched, by its insets.
    const bool vertical = inlineAxis == IsVertical(a.Mode());
    if (!s.inset[vertical ? 0 : 3].IsAuto() || !s.inset[vertical ? 2 : 1].IsAuto()) return Side::None;
    self = cbInline ? ps.justifyItems : ps.alignItems;
  }
  const Align::Kind kind = self.kind;
  if (kind == Align::Kind::Auto || kind == Align::Kind::Normal || kind == Align::Kind::Stretch) return Side::None;
  if (kind == Align::Kind::Center || kind == Align::Kind::SpaceAround || kind == Align::Kind::SpaceEvenly || kind == Align::Kind::AnchorCenter) return Side::Center;
  const WritingMode own = a.Mode();
  const Dir axis = inlineAxis ? FrameX(own) : FrameY(own);
  // Which end of the containing block's axis (or of the box's own) the box hugs, and which way that axis runs.
  Dir startToEnd = cbInline ? InlineStartDir(cbMode, cbDirection) : FrameY(cbMode);
  bool wantStart = true;
  switch (kind) {
    case Align::Kind::End: case Align::Kind::FlexEnd: case Align::Kind::LastBaseline: wantStart = false; break;
    case Align::Kind::SelfStart: startToEnd = inlineAxis ? InlineStartDir(own, s.direction) : FrameY(own); break;
    case Align::Kind::SelfEnd: startToEnd = inlineAxis ? InlineStartDir(own, s.direction) : FrameY(own); wantStart = false; break;
    case Align::Kind::Left: startToEnd = FrameX(cbMode); break;
    case Align::Kind::Right: startToEnd = FrameX(cbMode); wantStart = false; break;
    case Align::Kind::PhysLeft: startToEnd = Dir{1, 0}; break;
    case Align::Kind::PhysRight: startToEnd = Dir{1, 0}; wantStart = false; break;
    case Align::Kind::PhysTop: startToEnd = Dir{0, 1}; break;
    case Align::Kind::PhysBottom: startToEnd = Dir{0, 1}; wantStart = false; break;
    default: break;
  }
  const int d = Dot(startToEnd, axis);
  if (d == 0) return Side::Start;
  return ((d > 0) == wantStart) ? Side::Start : Side::End;
}

double Place(Side side, double start, double end, double outer, double cbSize, bool mirrored, bool safe, bool unsafe) {
  if (mirrored) {
    const Side flipped = side == Side::Start ? Side::End : side == Side::End ? Side::Start : side;
    return cbSize - Place(flipped, cbSize - end, cbSize - start, outer, cbSize, false, safe, unsafe) - outer;
  }
  const double free = (end - start) - outer;
  double pos = start;
  if (side == Side::Center) pos = start + free / 2;
  else if (side == Side::End) pos = start + free;
  if (free < 0 && safe) return start;
  (void)unsafe;
  (void)cbSize;
  return pos;  // (the box is not kept within the containing block, as the engines that sized the tests have it)
}

}  // namespace

// Whether how a box taken out of the flow is placed comes from what it is placed from alone (see PlacedMemo): not where something in it scrolls (its scrollbars come from the
// layouts before), sticks, is a frame, or is in another writing mode (what is under it is turned into the physical frame as it is placed).
bool PlacedFromInputsAlone(const Box& box) {
  return !(box.FeaturesBelow() & (Box::kScroller | Box::kSticky | Box::kIframe | Box::kVertical)) && !SubtreeHasAutoOverflow(box);
}

namespace {

bool SamePlacing(const PlacedMemo& a, const PlacedMemo& b) {
  return a.cbX == b.cbX && a.cbY == b.cbY && a.cbWidth == b.cbWidth && a.cbHeight == b.cbHeight && a.style == b.style && a.staticLeft == b.staticLeft &&
         a.staticTop == b.staticTop && a.spL == b.spL && a.spR == b.spR && a.spT == b.spT && a.spB == b.spB && a.originX == b.originX && a.originY == b.originY &&
         a.viewportWidth == b.viewportWidth && a.viewportHeight == b.viewportHeight && a.inlineSide == b.inlineSide && a.blockSide == b.blockSide && a.cbMode == b.cbMode &&
         a.cbDirection == b.cbDirection && a.orthogonal == b.orthogonal;
}

void PlaceOneAt(LayoutContext& lc, Box& a);

// An absolutely positioned box: placed in its containing block (with what depends on its anchors worked out first), and, when its margin box
// does not fit in the containing block the insets leave, with the next of its position-try-fallbacks that does.
void PlaceOne(LayoutContext& lc, Box& a) {
  if (!NeedsAnchors(*a.style)) {
    if (a.rare) a.rare->anchoredStyle = nullptr;
    PlaceOneAt(lc, a);
    return;
  }
  const std::shared_ptr<const BoxStyle> own = a.style;
  const CbRect cb = ContainingBlockOf(lc, a);
  const std::vector<PositionTryOption> options = PositionTryOptions(*own);
  // One try: the style the option makes, the box placed with it, whether it fits, and the size of the containing block the insets leave it.
  struct Try {
    bool fits = true;
    double width = 0, height = 0;
  };
  const auto attempt = [&](const PositionTryOption* option) {
    Try outcome;
    const AnchorResult result = ResolveAnchorStyle(lc, a, cb.x, cb.y, cb.width, cb.height, option);
    a.style = result.style ? result.style : own;
    lc.anchorKnown = result.anchor;
    lc.anchorX = result.anchorX; lc.anchorY = result.anchorY; lc.anchorWidth = result.anchorWidth; lc.anchorHeight = result.anchorHeight;
    lc.areaKnown = result.area;
    lc.areaX = result.areaX; lc.areaY = result.areaY; lc.areaWidth = result.areaWidth; lc.areaHeight = result.areaHeight;
    PlaceOneAt(lc, a);
    a.W().anchoredStyle = result.style;
    if (!options.empty()) {
      // The margin box must be inside the containing block (the area, when there is one) less the insets.
      double x = result.area ? result.areaX : cb.x, y = result.area ? result.areaY : cb.y, w = result.area ? result.areaWidth : cb.width, h = result.area ? result.areaHeight : cb.height;
      const BoxStyle& physical = a.style->Physical();
      const double top = ResolveSize(physical.inset[0], h), right = ResolveSize(physical.inset[1], w), bottom = ResolveSize(physical.inset[2], h), left = ResolveSize(physical.inset[3], w);
      if (Known(left)) { x += left; w -= left; }
      if (Known(right)) w -= right;
      if (Known(top)) { y += top; h -= top; }
      if (Known(bottom)) h -= bottom;
      const Rect border = AbsoluteBorderBox(a);
      const double eps = 0.01;
      outcome.fits = border.x - a.margin.left >= x - eps && border.x + border.width + a.margin.right <= x + w + eps && border.y - a.margin.top >= y - eps && border.y + border.height + a.margin.bottom <= y + h + eps;
      outcome.width = w;
      outcome.height = h;
    }
    lc.anchorKnown = lc.areaKnown = false;
    a.style = own;
    return outcome;
  };
  const Try base = attempt(nullptr);
  const std::string& order = own->Physical().positionTryOrder;
  if (options.empty() || (base.fits && order == "normal")) return;
  if (order == "normal") {
    for (const PositionTryOption& option : options) {
      if (attempt(&option).fits) return;
    }
    // None of them fits: the first, the box as it is without them.
    attempt(nullptr);
    return;
  }
  // The options, the style's own among them, by how much room their containing blocks have in the dimension asked, the most first.
  struct Candidate {
    const PositionTryOption* option;
    Try outcome;
  };
  std::vector<Candidate> candidates{{nullptr, base}};
  for (const PositionTryOption& option : options) candidates.push_back({&option, attempt(&option)});
  const bool cbVertical = IsVertical(cb.box ? cb.box->Mode() : lc.tree.root->Mode());
  const bool byWidth = order == "most-width" || (order == "most-inline-size" && !cbVertical) || (order == "most-block-size" && cbVertical);
  std::stable_sort(candidates.begin(), candidates.end(), [&](const Candidate& x, const Candidate& y) { return byWidth ? x.outcome.width > y.outcome.width : x.outcome.height > y.outcome.height; });
  for (const Candidate& c : candidates) {
    if (c.outcome.fits) {
      attempt(c.option);
      return;
    }
  }
  attempt(nullptr);
}

void PlaceOneAt(LayoutContext& lc, Box& a) {
  const BoxStyle& s = *a.style;
  const WritingMode mode = a.Mode();
  // The block the box is in, and where it is: the static position is from it, the box's own place is given from it, and it is often the containing block. (Worked out once: each
  // is a walk up to the root, and they were three for every positioned box of the page at every layout.)
  const Box* blockParent = a.parent;
  while (blockParent && blockParent->kind != Box::Kind::Block) blockParent = blockParent->parent;
  // (PlacePositioned knows where it is, from its way down: a walk up to the root less for each box.)
  const Rect blockParentBox = blockParent && blockParent == lc.placingParent ? lc.placingParentBox : blockParent ? AbsoluteBorderBox(*blockParent) : Rect{0, 0, 0, 0};
  CbRect cbPhys = ContainingBlockOf(lc, a, blockParent, &blockParentBox);
  // The area a position-area makes of the containing block.
  if (lc.areaKnown) cbPhys = {lc.areaX, lc.areaY, lc.areaWidth, lc.areaHeight, cbPhys.box};
  bool inGridArea = false;
  const Box* cbGrid = cbPhys.box;
  // Inside a grid container, the grid-placement properties name the area that is the containing block.
  if (cbPhys.box && IsGridDisplay(cbPhys.box->style->display) && cbPhys.box->R().gridLines) {
    const Box& g = *cbPhys.box;
    const Edges own = EdgesToFrame(g.Mode(), g.border);
    const double paddingW = g.ownWidth - own.left - own.right, paddingH = g.ownHeight - own.top - own.bottom;
    Rect area;
    if (GridAreaOf(g, a.style->Physical().writingMode == mode ? *a.style : *a.style, paddingW, paddingH, area)) {
      Rect physical;
      FrameToPhysical(g.Mode(), paddingW, paddingH, area.x, area.y, area.width, area.height, physical);
      cbPhys = {cbPhys.x + physical.x, cbPhys.y + physical.y, physical.width, physical.height, nullptr};
      inGridArea = true;
    }
  }
  // The containing block in the box's own frame: its inline size is the physical extent along the box's lines.
  const bool vertical = IsVertical(mode);
  const double cw = vertical ? cbPhys.height : cbPhys.width, ch = vertical ? cbPhys.width : cbPhys.height;
  // The static position: the box's parent's physical corner and where in that the box would be, in the containing block's frame.
  double staticLeft = 0, staticTop = 0;
  {
    const Rect& parentBox = blockParentBox;
    const Rect physical = {parentBox.x + a.staticX - cbPhys.x, parentBox.y + a.staticY - cbPhys.y, 0, 0};
    double w2, h2;
    PhysicalToFrame(mode, cw, ch, physical, staticLeft, staticTop, w2, h2);
  }

  // The static-position rectangle: the content box of a flex or grid container parent, else a point.
  const Box* staticParent = blockParent;
  double spL = staticLeft, spR = staticLeft, spT = staticTop, spB = staticTop;
  if (staticParent && (IsFlexDisplay(staticParent->style->display) || IsGridDisplay(staticParent->style->display)) && staticParent->Mode() == mode) {
    const Rect& pr = blockParentBox;
    const Rect content = {pr.x + staticParent->border.left + staticParent->padding.left - cbPhys.x, pr.y + staticParent->border.top + staticParent->padding.top - cbPhys.y,
                          pr.width - staticParent->border.Horizontal() - staticParent->padding.Horizontal(), pr.height - staticParent->border.Vertical() - staticParent->padding.Vertical()};
    double rx, ry, rw, rh;
    PhysicalToFrame(mode, cw, ch, content, rx, ry, rw, rh);
    spL = rx; spR = rx + rw; spT = ry; spB = ry + rh;
    if (inGridArea && IsGridDisplay(staticParent->style->display) && staticParent == cbGrid) {
      // (The static position rectangle of a box in a grid area is the area.)
      spL = 0; spR = cw; spT = 0; spB = ch;
      staticLeft = 0; staticTop = 0;
    }
  }
  const WritingMode cbMode = cbPhys.box ? cbPhys.box->Mode() : lc.tree.root->Mode();
  const bool orthogonalToCb = Orthogonal(cbMode, mode);
  const Direction cbDirection = cbPhys.box ? cbPhys.box->style->direction : lc.tree.root->style->direction;
  const Side inlineSide = StaticSide(a, staticParent, true, cbMode, cbDirection, orthogonalToCb), blockSide = StaticSide(a, staticParent, false, cbMode, cbDirection, orthogonalToCb);
  const Align& inlineSelf = orthogonalToCb ? s.alignSelf : s.justifySelf;
  const Align& blockSelf = orthogonalToCb ? s.justifySelf : s.alignSelf;
  // Placed before from all the same, with nothing in it changed since (the box was taken over from the tree before, which takes over only a box under which nothing changed): left
  // as it was. (Not in the rounds that settle a tree, which want what is under it laid out again, nor where scrollbars found before or anchors take part.)
  static const bool noPlacedMemo = std::getenv("SOLAR_NOMEMO") != nullptr || std::getenv("SOLAR_NO_PLACED_MEMO") != nullptr;
  const Rect& origin = blockParentBox;
  const bool memoable = !noPlacedMemo && !lc.tree.strictMemo && !a.memoStrict && !lc.tree.keepScrollbars && !lc.anchorKnown && !lc.areaKnown && !s.IsMulticol() &&
                        !s.containIntrinsicWidthAuto && !s.containIntrinsicHeightAuto && !s.contentVisibilityAuto &&
                        PlacedFromInputsAlone(a);
  PlacedMemo key;
  if (memoable) {
    key.cbX = cbPhys.x; key.cbY = cbPhys.y; key.cbWidth = cbPhys.width; key.cbHeight = cbPhys.height; key.style = a.style.get();
    key.staticLeft = staticLeft; key.staticTop = staticTop; key.spL = spL; key.spR = spR; key.spT = spT; key.spB = spB; key.originX = origin.x; key.originY = origin.y;
    key.viewportWidth = lc.viewportWidth; key.viewportHeight = lc.viewportHeight;
    key.inlineSide = static_cast<int>(inlineSide); key.blockSide = static_cast<int>(blockSide); key.cbMode = static_cast<int>(cbMode); key.cbDirection = static_cast<int>(cbDirection);
    key.orthogonal = orthogonalToCb;
    const PlacedMemo* was = a.memoStore ? a.memoStore->Placed() : nullptr;
    if (was && was->out.valid && a.memoStore->extra->placedSerial != static_cast<uint32_t>(lc.tree.serial) && SamePlacing(*was, key)) {
      const double sx = a.staticX, sy = a.staticY;
      RestoreFromMemo(a, was->out);
      a.staticX = sx;
      a.staticY = sy;
      lc.forceWidth = lc.forceHeight = lc.availOverride = kNaN;
      lc.keepOwnFrame = false;
      return;
    }
  }
  if (lc.tree.paintFrom) {
    lc.tree.paintTouched.push_back(&a);  // (placed anew: the boxes it is in may have been left as they were)
    lc.tree.geometryTouched.push_back(&a);
  }
  // Trial layout, for the width the contents want and the box's edges.
  Bfc scratch;
  lc.bfc = &scratch;
  lc.cbX = 0;
  lc.boxY = 0;
  lc.forceWidth = lc.forceHeight = lc.availOverride = kNaN;
  const double left = ResolveSize(s.inset[3], cw), right = ResolveSize(s.inset[1], cw);
  const double top = ResolveSize(s.inset[0], ch), bottom = ResolveSize(s.inset[2], ch);
  lc.keepOwnFrame = true;
  LayoutBlockLevel(lc, a, cw, ch, true);
  if (BlockDebug()) std::fprintf(stderr, "PlaceOne trial: width %g height %g inline %d children %zu min %g max %g cw %g lines %zu\n", a.width, a.height, (int)a.hasInlineContent, a.children.size(), a.minContent, a.maxContent, cw, a.lines.size());
  const double extrasH = ExtrasHorizontal(a), extrasV = ExtrasVertical(a);
  const bool autoMl = s.margin[3].IsAuto(), autoMr = s.margin[1].IsAuto(), autoMt = s.margin[0].IsAuto(), autoMb = s.margin[2].IsAuto();
  double ml = autoMl ? 0 : s.margin[3].Resolve(cw), mr = autoMr ? 0 : s.margin[1].Resolve(cw);
  double mt = autoMt ? 0 : s.margin[0].Resolve(cw), mb = autoMb ? 0 : s.margin[2].Resolve(cw);
  const bool borderBox = s.boxSizing == BoxSizing::BorderBox;

  // ---- inline axis ----
  double W = kNaN;
  if (s.width.kind == Length::Kind::Px || s.width.IsPercentage()) {
    const double w = ResolveSize(s.width, cw);
    if (Known(w)) W = borderBox ? std::max(0.0, w - extrasH) : w;
  } else if (a.replaced) {
    W = a.width - extrasH;
  } else if (s.width.kind == Length::Kind::MinContent || s.width.kind == Length::Kind::MaxContent) {
    ComputeContentSizes(lc, a);
    W = s.width.kind == Length::Kind::MinContent ? a.minContent : a.maxContent;
  }
  // A height and a ratio give the width (of the box that box-sizing says the ratio is of).
  if (!Known(W) && !a.replaced && s.aspectRatio > 0 && !s.aspectRatioAuto && (s.height.kind == Length::Kind::Px || s.height.IsPercentage())) {
    const double h = ResolveSize(s.height, ch);
    if (Known(h)) W = borderBox ? std::max(0.0, h * s.aspectRatio - extrasH) : (h * s.aspectRatio);
  }
  const bool widthAuto = !Known(W);
  double L = left, R = right;
  const bool stretchW = s.width.kind == Length::Kind::Stretch;
  const auto shrink = [&](double avail) {
    if (stretchW) return std::max(0.0, avail);  // stretch: all of the room
    ComputeContentSizes(lc, a);
    return std::min(std::max(double(a.minContent), std::max(0.0, avail)), double(a.maxContent));
  };
  // What stretch comes to: all the room from the inset (the static position for an inset that is auto) to the other.
  const auto stretchAvailable = [&]() { return std::max(0.0, cw - (Known(L) ? L : (Known(R) ? 0.0 : staticLeft)) - (Known(R) ? R : 0.0) - ml - mr - extrasH); };
  // A keyword in the min or max width, as a content width.
  const auto keyword = [&](const Length& l) -> double {
    if (l.kind == Length::Kind::Stretch) return stretchAvailable();
    if (l.kind != Length::Kind::MinContent && l.kind != Length::Kind::MaxContent && l.kind != Length::Kind::FitContent) return kNaN;
    ComputeContentSizes(lc, a);
    if (l.kind == Length::Kind::MinContent) return a.minContent;
    if (l.kind == Length::Kind::MaxContent) return a.maxContent;
    return std::min(std::max(double(a.minContent), stretchAvailable()), double(a.maxContent));
  };
  const auto clampW = [&](double w) {
    const double maxW = ResolveSize(s.maxWidth, cw);
    if (Known(maxW)) w = std::min(w, borderBox ? std::max(0.0, maxW - extrasH) : maxW);
    else if (const double k = keyword(s.maxWidth); Known(k)) w = std::min(w, k);
    const double minW = ResolveSize(s.minWidth, cw);
    if (Known(minW)) w = std::max(w, borderBox ? std::max(0.0, minW - extrasH) : minW);
    else if (const double k = keyword(s.minWidth); Known(k)) w = std::max(w, k);
    return w;
  };
  const auto solveH = [&]() {
    if (widthAuto) {
      if (!Known(L) && !Known(R)) {
        W = shrink(cw - staticLeft - ml - mr - extrasH);
        L = staticLeft;
      } else if (!Known(L)) {
        W = shrink(cw - R - ml - mr - extrasH);
      } else if (!Known(R)) {
        W = shrink(cw - L - ml - mr - extrasH);
      } else if (inlineSide != Side::None) {
        W = shrink(cw - L - R - ml - mr - extrasH);  // aligned, so not stretched
      } else {
        W = std::max(0.0, cw - L - R - ml - mr - extrasH);
      }
    }
    W = clampW(W);
    if (!Known(L) && !Known(R)) L = staticLeft;
    if (!Known(L)) L = cw - R - W - extrasH - ml - mr;
    else if (!Known(R)) R = cw - L - W - extrasH - ml - mr;
    else {
      const double rest = cw - L - R - W - extrasH - ml - mr;
      if (autoMl && autoMr) {
        if (rest >= 0) { ml += rest / 2; mr += rest / 2; }
        else { ml += 0; mr += rest; }
      } else if (autoMl) {
        ml += rest;
      } else if (autoMr) {
        mr += rest;
      }
      // (over-constrained: the right offset is ignored)
    }
  };
  solveH();
  if (inlineSide != Side::None) {
    // Aligned in the space between the insets (a missing one being the static rectangle's edge).
    const double i0 = Known(left) ? left : spL, i1 = Known(right) ? cw - right : spR;
    L = Place(inlineSide, i0, i1, W + extrasH + ml + mr, cw, Dot(orthogonalToCb ? FrameY(cbMode) : InlineStartDir(cbMode, cbDirection), FrameX(mode)) < 0, inlineSelf.safe, inlineSelf.unsafe);
    if (inlineSelf.kind == Align::Kind::AnchorCenter && lc.anchorKnown) {
      // Centered on the anchor, which is in the containing block's frame.
      double ax, ay, aw, ah;
      PhysicalToFrame(mode, cw, ch, Rect{lc.anchorX - cbPhys.x, lc.anchorY - cbPhys.y, lc.anchorWidth, lc.anchorHeight}, ax, ay, aw, ah);
      const double outer = W + extrasH + ml + mr;
      L = std::max(i0, std::min(ax + aw / 2 - outer / 2, i1 - outer));  // (kept in the room the insets leave, as far as it goes)
    }
  }

  if (BlockDebug()) std::fprintf(stderr, "PlaceOne W %g L %g R %g ml %g mr %g extrasH %g cw %g stretch %d inlineSide %d\n", W, L, R, ml, mr, extrasH, cw, (int)stretchW, (int)inlineSide);
  // Lay out at the width, for the height the contents have.
  lc.forceWidth = W;
  lc.keepOwnFrame = true;
  LayoutBlockLevel(lc, a, cw, ch, false);
  // ---- block axis ----
  double H = kNaN;
  if (s.height.kind == Length::Kind::Px || s.height.IsPercentage()) {
    const double h = ResolveSize(s.height, ch);
    if (Known(h)) H = borderBox ? std::max(0.0, h - extrasV) : h;
  } else if (a.replaced) {
    H = a.height - extrasV;
  } else if (s.height.kind == Length::Kind::MinContent || s.height.kind == Length::Kind::MaxContent || s.height.kind == Length::Kind::FitContent) {
    H = a.height - extrasV;  // the intrinsic keywords are the height of the contents
  }
  const bool heightAuto = !Known(H);
  double T = top, B = bottom;
  const double contentH = a.height - extrasV;
  if (heightAuto && s.height.kind == Length::Kind::Stretch) {
    // stretch: the margin box fills what is left of the containing block.
    const double from = Known(T) ? T : (Known(B) ? 0.0 : staticTop);
    H = std::max(0.0, ch - from - (Known(B) ? B : 0.0) - mt - mb - extrasV);
    if (!Known(T) && !Known(B)) T = staticTop;
  } else if (heightAuto) {
    if (!Known(T) && !Known(B)) { H = contentH; T = staticTop; }
    else if (!Known(T)) H = contentH;
    else if (!Known(B)) H = contentH;
    else if (blockSide != Side::None) H = contentH;  // aligned, so not stretched
    else H = std::max(0.0, ch - T - B - mt - mb - extrasV);
  }
  {
    const double stretchRoom = std::max(0.0, ch - (Known(T) ? T : (Known(B) ? 0.0 : staticTop)) - (Known(B) ? B : 0.0) - mt - mb - extrasV);
    const double maxH = ResolveSize(s.maxHeight, ch);
    if (Known(maxH)) H = std::min(H, borderBox ? std::max(0.0, maxH - extrasV) : maxH);
    else if (s.maxHeight.kind == Length::Kind::Stretch) H = std::min(H, stretchRoom);
    const double minH = ResolveSize(s.minHeight, ch);
    if (Known(minH)) H = std::max(H, borderBox ? std::max(0.0, minH - extrasV) : minH);
    else if (s.minHeight.kind == Length::Kind::Stretch) H = std::max(H, stretchRoom);
  }
  if (!Known(T) && !Known(B)) T = staticTop;
  if (!Known(T)) T = ch - B - H - extrasV - mt - mb;
  else if (!Known(B)) B = ch - T - H - extrasV - mt - mb;
  else {
    const double rest = ch - T - B - H - extrasV - mt - mb;
    if (autoMt && autoMb) { mt += rest / 2; mb += rest / 2; }
    else if (autoMt) mt += rest;
    else if (autoMb) mb += rest;
  }
  if (blockSide != Side::None) {
    const double i0 = Known(top) ? top : spT, i1 = Known(bottom) ? ch - bottom : spB;
    T = Place(blockSide, i0, i1, H + extrasV + mt + mb, ch, Dot(orthogonalToCb ? InlineStartDir(cbMode, cbDirection) : FrameY(cbMode), FrameY(mode)) < 0, blockSelf.safe, blockSelf.unsafe);
    if (blockSelf.kind == Align::Kind::AnchorCenter && lc.anchorKnown) {
      double ax, ay, aw, ah;
      PhysicalToFrame(mode, cw, ch, Rect{lc.anchorX - cbPhys.x, lc.anchorY - cbPhys.y, lc.anchorWidth, lc.anchorHeight}, ax, ay, aw, ah);
      const double outer = H + extrasV + mt + mb;
      T = std::max(i0, std::min(ay + ah / 2 - outer / 2, i1 - outer));
    }
  }
  lc.forceWidth = W;
  lc.forceHeight = H;
  lc.keepOwnFrame = true;
  LayoutBlockLevel(lc, a, cw, ch, false);
  a.margin.left = ml;
  a.margin.right = mr;
  a.margin.top = mt;
  a.margin.bottom = mb;
  // The border box in the containing block's own-frame coordinates, then physical, then relative to the parent.
  Rect inFrame = {L + ml, T + mt, a.width, a.height};
  Rect physical;
  FrameToPhysical(mode, cw, ch, inFrame.x, inFrame.y, inFrame.width, inFrame.height, physical);
  // Make a's fields physical: its own frame's size becomes the physical one, and its contents are converted.
  a.ownWidth = a.width;
  a.ownHeight = a.height;
  ConvertPlaced(a, mode, cw, ch, inFrame);
  a.x = cbPhys.x + physical.x - origin.x;
  a.y = cbPhys.y + physical.y - origin.y;
  if (memoable) {
    if (!a.memoStore) a.memoStore = std::make_unique<Box::MemoStore>();
    Box::MemoExtra& extra = a.memoStore->Extra();
    if (!extra.placed) extra.placed = std::make_unique<PlacedMemo>();
    PlacedMemo& placed = *extra.placed;
    placed = key;
    StoreInMemo(placed.out, LayoutMemo(), a);
    extra.placedSerial = static_cast<uint32_t>(lc.tree.serial);
  } else if (a.memoStore && a.memoStore->Placed()) {
    a.memoStore->Placed()->out.valid = false;
  }
}

// `at`: where `box`'s border box is in the document; `block`: the block it is in (or it), at `blockAt` (as AbsoluteBorderBox finds them, from the coordinates of each box
// in the one it is placed in: a box at the inline level is placed in its block).
void Walk(LayoutContext& lc, Box& box, const Rect& at, const Box* block, const Rect& blockAt) {
  static const bool noHint = std::getenv("SOLAR_NO_PLACE_HINT") != nullptr;
  for (auto& c : box.children) {
    if (IsPositionedOutOfFlow(*c)) {
      lc.placingParent = noHint ? nullptr : block;
      lc.placingParentBox = blockAt;
      PlaceOne(lc, *c);
      lc.placingParent = nullptr;
    }
    // (Only where something is taken out of the flow: the boxes under one that has nothing of the kind are not looked at.)
    if (c->FeaturesBelow() & Box::kOutOfFlow) {
      const Rect& from = c->inlineLevel ? blockAt : at;
      const Rect cAt{from.x + c->x, from.y + c->y, c->width, c->height};
      if (c->kind == Box::Kind::Block) Walk(lc, *c, cAt, c.get(), cAt);
      else Walk(lc, *c, cAt, block, blockAt);
    }
  }
}

}  // namespace

void PlacePositioned(LayoutContext& lc) {
  lc.bfc = nullptr;
  Box& root = *lc.tree.root;
  const Rect at{root.x, root.y, root.width, root.height};
  Walk(lc, root, at, root.kind == Box::Kind::Block ? &root : nullptr, at);
  lc.placingParent = nullptr;
}

void LayoutRoot(LayoutContext& lc) {
  // (What was kept of inline contents is for one layout: see Inline.cpp.)
  struct Clear {
    Clear() {
      ClearPreparedText();
      g_sizedThisLayout.clear();
    }
    ~Clear() {
      ClearPreparedText();
      g_sizedThisLayout.clear();
    }
  } clear;
  Box& icb = *lc.tree.root;
  // The root element's writing mode is the viewport's.
  if (!icb.children.empty()) {
    auto style = std::make_shared<BoxStyle>(*icb.style);
    style->writingMode = icb.children[0]->style->writingMode;
    style->direction = icb.children[0]->style->direction;
    icb.style = style;
  }
  const bool vertical = IsVertical(icb.Mode());
  const double inlineSize = vertical ? lc.viewportHeight : lc.viewportWidth, blockSize = vertical ? lc.viewportWidth : lc.viewportHeight;
  icb.x = icb.y = 0;
  icb.width = inlineSize;
  double bottom = 0;
  Bfc rootBfc;
  lc.bfc = &rootBfc;
  for (auto& child : icb.children) {
    if (child->style->IsOutOfFlow()) continue;
    lc.cbX = 0;
    lc.boxY = 0;
    LayoutBlockLevel(lc, *child, inlineSize, blockSize);
    child->x = child->margin.left + child->ShiftX();
    child->y = child->margin.top + child->ShiftY();
    bottom = std::max(bottom, child->y + child->height + child->margin.bottom);
  }
  icb.ownWidth = inlineSize;
  icb.ownHeight = std::max(blockSize, bottom);
  icb.height = icb.ownHeight;
  lc.bfc = nullptr;
  ConvertTree(lc.tree);
  PlacePositioned(lc);
}

}  // namespace solar::layout
