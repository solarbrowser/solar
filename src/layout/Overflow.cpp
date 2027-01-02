/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// The scrollable overflow of a box (https://www.w3.org/TR/css-overflow-3/#scrollable): the area that can be scrolled to, from the padding box and what
// sticks out of it, but not on the side where scrolling starts.
#include <unordered_map>
#include <cstdlib>
#include <algorithm>
#include <cmath>

#include "solar/layout/Layout.h"

namespace solar::layout {

uint8_t Box::FeaturesBelow() const {
  if (featuresBelow & kKnown) return featuresBelow;
  uint8_t found = 0;
  if (style) {
    const BoxStyle& p = style->Physical();
    if (kind == Kind::Block) {
      const auto wheels = [](Overflow o) { return o == Overflow::Auto || o == Overflow::Scroll; };
      if (wheels(p.overflowX) || wheels(p.overflowY)) found |= kScroller;
      if (replaced && node && node->IsElement() && static_cast<const dom::Element*>(node)->IsHtml("iframe")) found |= kIframe;
    }
    if (style->position == Position::Sticky) found |= kSticky;
    if (style->IsOutOfFlow()) found |= kOutOfFlow;
    if (p.writingMode != WritingMode::HorizontalTb) found |= kVertical;
    if (kind == Kind::Block || kind == Kind::Inline) {
      const auto heightish = [](const Length& l) { return l.IsPercentage() || l.kind == Length::Kind::Stretch || l.IsAnchor(); };
      const Display d = p.display;
      if (heightish(p.height) || heightish(p.minHeight) || heightish(p.maxHeight) || p.flexBasis.IsPercentage() || p.flexBasis.IsAnchor() ||
          (p.position != Position::Static && (heightish(p.inset[0]) || heightish(p.inset[2]))) || replaced || formControl || (p.aspectRatio > 0 && !p.aspectRatioAuto) ||
          d == Display::Grid || d == Display::InlineGrid || d == Display::Table || d == Display::InlineTable || d == Display::TableRowGroup || d == Display::TableHeaderGroup ||
          d == Display::TableFooterGroup || d == Display::TableRow || d == Display::TableCell || d == Display::TableCaption || p.IsMulticol() || p.containSizeBlock) {
        found |= kHeights;
      }
    }
  }
  for (const auto& child : children) {
    if (child) found |= child->FeaturesBelow() & ~kKnown;
  }
  featuresBelow = found | kKnown;
  return featuresBelow;
}

namespace {

bool Clips(const BoxStyle& s) {
  const BoxStyle& p = s.Physical();
  return p.overflowX != Overflow::Visible || p.overflowY != Overflow::Visible;
}

bool EstablishesContainingBlock(const Box& b) {
  if (!b.style) return false;
  if (b.style->position != Position::Static) return true;
  if (b.style->containPaint || b.style->containLayout) return true;
  Matrix m;
  return b.kind == Box::Kind::Block && TransformOf(b, m);
}

// Whether an absolutely positioned box has the scroller, or a box in it, for its containing block.
bool ContainingBlockInside(const Box& scroller, const Box& box) {
  for (const Box* p = box.parent; p; p = p->parent) {
    if (p == &scroller) return scroller.parent == nullptr || EstablishesContainingBlock(scroller);
    if (p->kind == Box::Kind::Block && EstablishesContainingBlock(*p)) return true;
  }
  return false;
}

// What the boxes under a box add to the overflow of the viewport, from the box's corner: the union of what they contribute and of the in-flow bounds, as Collector::Walk
// adds them.
struct OverflowPart {
  bool any = false, anyInflow = false;
  double left = 0, top = 0, right = 0, bottom = 0, inLeft = 0, inTop = 0, inRight = 0, inBottom = 0;
};
using OverflowParts = std::unordered_map<uint64_t, OverflowPart>;  // by the box and whether it was walked at the level of the flow
uint64_t PartKey(const Box& b, bool inflowLevel) { return (reinterpret_cast<uintptr_t>(&b) << 1) | (inflowLevel ? 1 : 0); }

struct Collector {
  Tree& tree;
  const Box& scroller;
  Rect origin;  // the scroller's padding box in document coordinates
  size_t work = 0;  // the boxes walked
  bool any = false;
  double left = 0, top = 0, right = 0, bottom = 0;  // the union of what is contributed, in the padding box's coordinates
  // The in-flow bounds: the margin boxes of what is in the flow, where the flow put them (not where position: relative or a transform did).
  bool anyInflow = false;
  double inLeft = 0, inTop = 0, inRight = 0, inBottom = 0;

  void AddInflow(Rect r) {
    r.x -= origin.x;
    r.y -= origin.y;
    if (!anyInflow) {
      inLeft = r.x;
      inTop = r.y;
      inRight = r.Right();
      inBottom = r.Bottom();
      anyInflow = true;
    } else {
      inLeft = std::min(inLeft, r.x);
      inTop = std::min(inTop, r.y);
      inRight = std::max(inRight, r.Right());
      inBottom = std::max(inBottom, r.Bottom());
    }
  }

  // plain: no box from chainBox up to the scroller is transformed or under a perspective (the walk knows it from above, and the walk up is spared).
  void Add(Rect r, const Box* chainBox, bool plain = false) {
    Matrix m;
    if (chainBox && !plain && TransformBelow(*chainBox, &scroller, m)) {
      double xs[4], ys[4];
      m.Map(r.x, r.y, xs[0], ys[0]);
      m.Map(r.x + r.width, r.y, xs[1], ys[1]);
      m.Map(r.x, r.y + r.height, xs[2], ys[2]);
      m.Map(r.x + r.width, r.y + r.height, xs[3], ys[3]);
      double l = xs[0], rr = xs[0], t = ys[0], b = ys[0];
      for (int i = 1; i < 4; ++i) {
        l = std::min(l, xs[i]);
        rr = std::max(rr, xs[i]);
        t = std::min(t, ys[i]);
        b = std::max(b, ys[i]);
      }
      r = {l, t, rr - l, b - t};
    }
    r.x -= origin.x;
    r.y -= origin.y;
    if (!any) {
      left = r.x;
      top = r.y;
      right = r.Right();
      bottom = r.Bottom();
      any = true;
    } else {
      left = std::min(left, r.x);
      top = std::min(top, r.y);
      right = std::max(right, r.Right());
      bottom = std::max(bottom, r.Bottom());
    }
  }

  // The lines of a block container hold text, which is what its inline content comes to.
  void Lines(const Box& b, const Rect& abs, bool plain, bool inflowLevel) {
    if (b.lines.empty()) return;
    for (const Line& line : b.lines) {
      for (const LineItem& item : line.items) {
        if (item.kind != LineItem::Kind::Text) continue;
        Add({abs.x + item.rect.x, abs.y + item.rect.y, item.rect.width, item.rect.height}, &b, plain);
        if (inflowLevel) AddInflow({abs.x + item.rect.x, abs.y + item.rect.y, item.rect.width, item.rect.height});
      }
    }
    const auto fragments = [&](auto&& self, const Box& parent) -> void {
      for (const auto& c : parent.children) {
        if (c->kind != Box::Kind::Inline) continue;
        for (const Rect& f : c->fragments) Add({abs.x + f.x, abs.y + f.y, f.width, f.height}, &b, plain);
        self(self, *c);
      }
    };
    fragments(fragments, b);
  }

  // For the viewport, what is under a box that has more than a few boxes under it, and many siblings, is worked out from its corner and kept with the tree, and is taken over from the tree before
  // for a box that layout left as it was, with nothing under it restyled or placed anew (see Tree::KeptFromBefore): a small change of a long page walked all of it again. (Only
  // where nothing above it is transformed, which makes it the same wherever the box is, and with nothing sticky under it, which is placed by the scroll.)
  bool WalkKept(const Box& c, const Rect& cabs, bool plain, bool inflowLevel) {
    static const bool off = std::getenv("SOLAR_NO_KEPT_OVERFLOW") != nullptr;
    // (Kept for one of many children, the cards of a feed: not again for the parts of a card, which would be kept as many times over. And for a box with much under
    // it, one of few children: the body of a table of five thousand rows, each of them too small to be kept, which were all walked again at each change.)
    static const bool manyOnly = std::getenv("SOLAR_KEPT_OVERFLOW_MANY_ONLY") != nullptr;
    if (off || scroller.parent != nullptr || !plain || c.children.size() + c.lines.size() < 2 || !c.parent || (c.FeaturesBelow() & Box::kSticky)) return false;
    const bool few = c.parent->children.size() < 8;
    if (few && manyOnly) return false;
    if (!tree.overflowParts) tree.overflowParts = std::make_shared<OverflowParts>();
    OverflowParts& parts = *static_cast<OverflowParts*>(tree.overflowParts.get());
    const uint64_t key = PartKey(c, inflowLevel);
    const OverflowPart* part = nullptr;
    if (const auto found = parts.find(key); found != parts.end()) {
      part = &found->second;
    } else if (tree.overflowPartsBefore && tree.GeometryKeptFromBefore(c)) {
      const OverflowParts& before = *static_cast<const OverflowParts*>(tree.overflowPartsBefore.get());
      if (const auto was = before.find(key); was != before.end()) part = &parts.emplace(key, was->second).first->second;
    }
    if (!part) {
      Collector sub{tree, scroller, {cabs.x, cabs.y, 0, 0}};
      sub.Walk(c, cabs, plain, inflowLevel);
      work += sub.work;
      if (sub.work < (few ? 512u : 8u)) {
        Merge(sub);
        return true;
      }
      OverflowPart made;
      made.any = sub.any;
      made.left = sub.left; made.top = sub.top; made.right = sub.right; made.bottom = sub.bottom;
      made.anyInflow = sub.anyInflow;
      made.inLeft = sub.inLeft; made.inTop = sub.inTop; made.inRight = sub.inRight; made.inBottom = sub.inBottom;
      part = &parts.emplace(key, made).first->second;
    }
    if (part->any) Add({cabs.x + part->left, cabs.y + part->top, part->right - part->left, part->bottom - part->top}, nullptr, true);
    if (part->anyInflow) AddInflow({cabs.x + part->inLeft, cabs.y + part->inTop, part->inRight - part->inLeft, part->inBottom - part->inTop});
    return true;
  }
  // (What a collector from another corner found, put in this one's.)
  void Merge(const Collector& sub) {
    if (sub.any) Add({sub.origin.x + sub.left, sub.origin.y + sub.top, sub.right - sub.left, sub.bottom - sub.top}, nullptr, true);
    if (sub.anyInflow) AddInflow({sub.origin.x + sub.inLeft, sub.origin.y + sub.inTop, sub.inRight - sub.inLeft, sub.inBottom - sub.inTop});
  }

  // abs: where b is (its border box in document coordinates); plain: as for Add, for b. Both are carried down, so that no box walks up to the scroller.
  void Walk(const Box& b, const Rect& abs, bool plain, bool inflowLevel = true) {
    ++work;
    Lines(b, abs, plain, inflowLevel);
    // The perspective of b acts on its children (not that of the scroller, where the chain stops).
    const bool perspective = &b != &scroller && b.style && b.style->perspective != "none";
    // The last box in the flow gives the margin of the box and of the empty ones after it that collapse with it.
    struct Pending {
      bool has = false;
      Rect flow;
      double leftMargin = 0, rightMargin = 0, top = 0, positive = 0, negative = 0;
    } pending;
    double trailingPositive = 0, trailingNegative = 0;
    const auto flush = [&](bool last) {
      if (!pending.has) return;
      double positive = pending.positive, negative = pending.negative;
      if (last) {
        positive = std::max(positive, trailingPositive);
        negative = std::min(negative, trailingNegative);
      }
      AddInflow({pending.flow.x - pending.leftMargin, pending.flow.y - pending.top, pending.flow.width + pending.leftMargin + pending.rightMargin,
                 pending.flow.height + pending.top + positive + negative});
      pending.has = false;
    };
    for (const auto& childPtr : b.children) {
      const Box& c = *childPtr;
      if (c.kind != Box::Kind::Block) continue;
      if (c.style->position == Position::Fixed) continue;
      if (c.style->position == Position::Absolute && !ContainingBlockInside(scroller, c)) continue;
      // (A block in the walk is the coordinate parent of the blocks in it, an inline-block's too.)
      const Rect cabs{abs.x + c.x, abs.y + c.y, c.width, c.height};
      Rect r = cabs;
      // The margins on the sides where the container ends count for the items of a flex or grid container.
      const Display d = b.style->display;
      if (d == Display::Flex || d == Display::InlineFlex || d == Display::Grid || d == Display::InlineGrid) {
        const BoxStyle& bp = b.style->Physical();
        const bool vertical = IsVertical(bp.writingMode);
        const bool rtl = bp.direction == Direction::Rtl;
        const bool endRight = vertical ? bp.writingMode != WritingMode::VerticalRl : !rtl;
        const bool endLeft = vertical ? bp.writingMode == WritingMode::VerticalRl : rtl;
        const bool endBottom = vertical ? !rtl : true;
        const bool endTop = vertical ? rtl : false;
        if (endRight && c.margin.right > 0) r.width += c.margin.right;
        if (endLeft && c.margin.left > 0) { r.x -= c.margin.left; r.width += c.margin.left; }
        if (endBottom && c.margin.bottom > 0) r.height += c.margin.bottom;
        if (endTop && c.margin.top > 0) { r.y -= c.margin.top; r.height += c.margin.top; }
      }
      Add(r, c.parent, plain);
      if (inflowLevel && c.style->position != Position::Absolute && c.style->position != Position::Fixed && !c.style->IsFloating()) {
        if (c.collapsedThrough) {
          // An empty box: its margins join those of the box before it.
          trailingPositive = std::max(trailingPositive, double(c.bottomPositive));
          trailingNegative = std::min(trailingNegative, double(c.bottomNegative));
        } else {
          flush(false);
          trailingPositive = trailingNegative = 0;
          pending.has = true;
          pending.flow = cabs;
          pending.flow.x -= c.ShiftX() + c.StickyX();
          pending.flow.y -= c.ShiftY() + c.StickyY();
          pending.leftMargin = c.margin.left;
          pending.rightMargin = c.margin.right;
          const bool collapsed = c.topPositive != 0 || c.topNegative != 0 || c.bottomPositive != 0 || c.bottomNegative != 0;
          pending.top = collapsed ? c.topPositive + c.topNegative : c.margin.top;
          pending.positive = collapsed ? c.bottomPositive : std::max(0.0, double(c.margin.bottom));
          pending.negative = collapsed ? c.bottomNegative : std::min(0.0, double(c.margin.bottom));
        }
      }
      // (Only what is directly in the container counts for the in-flow bounds, and what is directly in a box of no name that stands in for blocks.)
      if (!Clips(*c.style)) {
        Matrix own;
        const bool plainBelow = plain && !perspective && !TransformOf(c, own);
        if (!WalkKept(c, cabs, plainBelow, inflowLevel && c.anonymous)) Walk(c, cabs, plainBelow, inflowLevel && c.anonymous);
      }
    }
    flush(true);
  }
};

}  // namespace

static Rect ScrollableOverflowUncached(Tree& tree, const Box& scroller, dom::Element* rootElement);

Rect ScrollableOverflow(Tree& tree, const Box& scroller, dom::Element* rootElement) {
  // The overflow of the viewport is asked for at every frame (the extent of the page, the scrollbar): it is worked out once for a tree.
  if (scroller.parent == nullptr) {
    if (tree.overflowCached && tree.overflowFor == rootElement) return tree.overflowRect;
    const Rect rect = ScrollableOverflowUncached(tree, scroller, rootElement);
    tree.overflowCached = true;
    tree.overflowFor = rootElement;
    tree.overflowRect = rect;
    return rect;
  }
  return ScrollableOverflowUncached(tree, scroller, rootElement);
}

static Rect ScrollableOverflowUncached(Tree& tree, const Box& scroller, dom::Element* rootElement) {
  const bool viewport = scroller.parent == nullptr;
  Rect padding;
  const Rect abs = AbsoluteBorderBox(scroller);
  if (viewport) {
    padding = {0, 0, tree.viewportWidth, tree.viewportHeight};
  } else {
    padding = {abs.x + scroller.border.left + scroller.Scrollbar().left, abs.y + scroller.border.top + scroller.Scrollbar().top, scroller.width - scroller.border.Horizontal() - scroller.Scrollbar().Horizontal(), scroller.height - scroller.border.Vertical() - scroller.Scrollbar().Vertical()};
  }
  // The direction the scrolling starts from is that of the box (of the root element, for the viewport).
  const BoxStyle* styleBox = &scroller.style->Physical();
  Edges padEdges = viewport ? Edges() : scroller.padding;
  if (!viewport) {
    padEdges.top -= scroller.Scrollbar().top;
    padEdges.right -= scroller.Scrollbar().right;
    padEdges.bottom -= scroller.Scrollbar().bottom;
    padEdges.left -= scroller.Scrollbar().left;
  }
  if (viewport && rootElement) {
    for (const Box* b : BoxesOf(tree, rootElement)) {
      if (b->kind == Box::Kind::Block) {
        styleBox = &b->style->Physical();
        // The writing mode and direction of the body are the viewport's, as the browsers have it.
        for (const auto& child : b->children) {
          if (child->node && child->node->IsElement() && static_cast<const dom::Element*>(child->node)->IsHtml("body") && child->kind == Box::Kind::Block) {
            styleBox = &child->style->Physical();
            break;
          }
        }
        break;
      }
    }
  }
  const bool vertical = IsVertical(styleBox->writingMode);
  const bool rtl = styleBox->direction == Direction::Rtl;
  const bool startRight = vertical ? (styleBox->writingMode == WritingMode::VerticalRl || styleBox->writingMode == WritingMode::SidewaysRl) : rtl;
  const bool startBottom = vertical ? (styleBox->writingMode == WritingMode::SidewaysLr ? !rtl : rtl) : false;

  Collector collector{tree, scroller, padding};
  collector.Walk(scroller, abs, true);
  if (viewport) tree.overflowPartsBefore.reset();  // (what this tree takes over is taken now)
  // The padding box, then what sticks out of it where scrolling can go; the padding at the end is added after the in-flow contents.
  double left = 0, right = padding.width, top = 0, bottom = padding.height;
  if (collector.any) {
    if (startRight) left = std::min(0.0, collector.left);
    else right = std::max(right, collector.right);
    if (startBottom) top = std::min(0.0, collector.top);
    else bottom = std::max(bottom, collector.bottom);
  }
  if (collector.anyInflow) {
    if (startRight) left = std::min(left, collector.inLeft - padEdges.left);
    else right = std::max(right, collector.inRight + padEdges.right);
    if (startBottom) top = std::min(top, collector.inTop - padEdges.top);
    else bottom = std::max(bottom, collector.inBottom + padEdges.bottom);
  }
  return {left, top, right - left, bottom - top};
}

}  // namespace solar::layout
