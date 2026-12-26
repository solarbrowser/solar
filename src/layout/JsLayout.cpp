/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// The natives under the geometry APIs of elements (getBoundingClientRect, offsetWidth, clientWidth...), which are written in script over them.
#include <array>
#include <cmath>
#include <iostream>

#include "solar/layout/Internal.h"
#include "solar/layout/Svg.h"
#include "solar/web/DomBindingsInternal.h"
#include "solar/css/Style.h"
#include "solar/dom/NodeBindingsInternal.h"
#include "solar/html/Frames.h"

namespace solar::layout {

void AskForContentVisibilityFrame();

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::DOMObject;
using Quanta::Value;

namespace {

dom::Element* ElementArg(qe::Args args) { return args.empty() ? nullptr : DOMObject::Cast<dom::Element>(args[0]); }

Tree* TreeFor(Context& ctx, dom::Element* element) {
  dom::Document* document = element ? element->nodeDocument : nullptr;
  if (!document) return nullptr;
  // An element that is not in the document has no box: its metrics are nothing, and no layout is needed to say so (a script that builds what it puts in the page
  // measures it before, and every measure was a layout of the page).
  const dom::Node* top = dom::ShadowIncludingRoot(element);
  if (!top || !top->IsDocument()) return nullptr;
  return (SetLayoutCause("script"), UpdateLayout(ctx, document));
}

// The box that stands for the element in its parent's layout: the first block-level or atomic one.
Box* PrincipalBox(Tree& tree, dom::Element* element) {
  const std::vector<Box*>& boxes = BoxesOf(tree, element);
  for (Box* b : boxes) if (b->kind == Box::Kind::Block) return b;
  return boxes.empty() ? nullptr : boxes[0];
}

// The union of the boxes below, relative to `origin`, for scrollWidth and scrollHeight.
void Extent(const Box& box, double ox, double oy, double& right, double& bottom, bool& any) {
  const Rect r = AbsoluteBorderBox(box);
  if (box.kind == Box::Kind::Block) {
    right = std::max(right, r.x + r.width - ox);
    bottom = std::max(bottom, r.y + r.height - oy);
    any = true;
  }
  for (const auto& line : box.lines) {
    for (const LineItem& item : line.items) {
      if (item.kind != LineItem::Kind::Text) continue;
      right = std::max(right, r.x + item.rect.Right() - ox);
      bottom = std::max(bottom, r.y + item.rect.Bottom() - oy);
      any = true;
    }
  }
  for (const auto& c : box.children) Extent(*c, ox, oy, right, bottom, any);
}

Value Metrics(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = ElementArg(args);
  Value out = qe::NewArray(ctx);
  const auto push = [&](double v) { qe::ArrayPush(ctx, out, qe::FromNumber(v)); };
  Tree* tree = TreeFor(ctx, element);
  Box* box = tree ? PrincipalBox(*tree, element) : nullptr;
  if (!box) {
    for (int i = 0; i < 10; ++i) push(0);
    push(0);
    return out;
  }
  const Rect abs = AbsoluteBorderBox(*box);
  const bool isRoot = ViewportElement(element->nodeDocument) == element;
  const bool inlineBox = box->kind != Box::Kind::Block;
  double clientWidth = inlineBox ? 0 : box->width - box->border.Horizontal() - box->Scrollbar().Horizontal();
  double clientHeight = inlineBox ? 0 : box->height - box->border.Vertical() - box->Scrollbar().Vertical();
  if (isRoot) {
    clientWidth = tree->viewportWidth;
    clientHeight = tree->viewportHeight;
  }
  double scrollWidth = clientWidth, scrollHeight = clientHeight;
  // (The second argument says whether the scrolled size is wanted: it is worked out by walking what the box holds, and offsetWidth and clientWidth ask for none of it.)
  const bool wantScroll = args.size() < 2 || qe::ToBoolean(args[1]);
  if (!inlineBox && wantScroll) {
    const bool viewportBox = isRoot;
    const Box& scroller = viewportBox ? *tree->root : *box;
    const Rect overflow = ScrollableOverflow(*tree, scroller, viewportBox ? element : nullptr);
    scrollWidth = std::max(clientWidth, overflow.width);
    scrollHeight = std::max(clientHeight, overflow.height);
  }
  push(inlineBox ? 0 : box->border.top + box->Scrollbar().top);
  push(inlineBox ? 0 : box->border.left + box->Scrollbar().left);
  push(clientWidth);
  push(clientHeight);
  push(inlineBox ? 0 : scrollWidth);
  push(inlineBox ? 0 : scrollHeight);
  // The border box for offset*: an inline's is the union of its fragments.
  Rect border = abs;
  if (inlineBox) {
    const std::vector<Rect> rects = ClientRects(*tree, element);
    if (!rects.empty()) {
      double l = rects[0].x, t = rects[0].y, r = rects[0].Right(), b = rects[0].Bottom();
      for (const Rect& q : rects) { l = std::min(l, q.x); t = std::min(t, q.y); r = std::max(r, q.Right()); b = std::max(b, q.Bottom()); }
      border = {l, t, r - l, b - t};
    }
  }
  push(border.y);
  push(border.x);
  push(border.width);
  push(border.height);
  push(1);
  return out;
}

Value ClientRectsNative(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = ElementArg(args);
  Value out = qe::NewArray(ctx);
  Tree* tree = TreeFor(ctx, element);
  if (!tree) return out;
  for (const Rect& r : ClientRects(*tree, element)) {
    qe::ArrayPush(ctx, out, qe::FromNumber(r.x));
    qe::ArrayPush(ctx, out, qe::FromNumber(r.y));
    qe::ArrayPush(ctx, out, qe::FromNumber(r.width));
    qe::ArrayPush(ctx, out, qe::FromNumber(r.height));
  }
  return out;
}

// Whether a text has something in it that String.prototype.trim keeps: a character that is not white space or a line end.
bool HasVisibleText(std::string_view text) {
  for (size_t i = 0; i < text.size();) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      if (c != ' ' && (c < 0x09 || c > 0x0D)) return true;
      ++i;
      continue;
    }
    // (WTF-8: a lead byte and its continuation bytes.)
    const size_t length = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    uint32_t cp = c & (length == 2 ? 0x1F : length == 3 ? 0x0F : 0x07);
    for (size_t k = 1; k < length && i + k < text.size(); ++k) cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3F);
    const bool space = cp == 0xA0 || cp == 0xFEFF || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000;
    if (!space) return true;
    i += length;
  }
  return false;
}

// __solarLargestContent(body, viewport width, viewport height): [element, area] of the element with the most of it in the viewport among those the Largest Contentful Paint looks at
// (a picture, a video, an svg or a canvas, and the other elements of the list that hold text and no element), or null. In script this was, for each of the tens of thousands of
// elements of a long page, a collection of its children, its text as a string and a rectangle object (a second, of a page that took two).
Value LargestContent(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* body = ElementArg(args);
  const double viewportWidth = args.size() > 1 ? qe::ToNumber(ctx, args[1]) : 0, viewportHeight = args.size() > 2 ? qe::ToNumber(ctx, args[2]) : 0;
  Tree* tree = TreeFor(ctx, body);
  if (!tree) return qe::Null();
  static const std::array<std::string_view, 4> media = {"img", "video", "svg", "canvas"};
  static const std::array<std::string_view, 9> texts = {"h1", "h2", "h3", "p", "a", "li", "td", "span", "div"};
  dom::Element* best = nullptr;
  double area = 0;
  dom::Node* node = body->firstChild;
  while (node) {
    if (node->IsElement()) {
      dom::Element* element = static_cast<dom::Element*>(node);
      const std::string_view name = element->localName;
      const bool isMedia = std::find(media.begin(), media.end(), name) != media.end();
      if (isMedia || std::find(texts.begin(), texts.end(), name) != texts.end()) {
        bool take = true;
        if (!isMedia) {
          bool hasText = false;
          for (dom::Node* child = element->firstChild; child && take; child = child->nextSibling) {
            if (child->IsElement()) take = false;
            else if (!hasText && child->IsText()) hasText = HasVisibleText(static_cast<dom::CharacterData*>(child)->data);
          }
          take = take && hasText;
        }
        if (take) {
          const std::vector<Rect> rects = ClientRects(*tree, element);
          if (!rects.empty()) {
            double l = rects[0].x, t = rects[0].y, r = rects[0].Right(), b = rects[0].Bottom();
            for (const Rect& q : rects) { l = std::min(l, q.x); t = std::min(t, q.y); r = std::max(r, q.Right()); b = std::max(b, q.Bottom()); }
            const double visible = std::max(0.0, std::min(r, viewportWidth) - std::max(l, 0.0)) * std::max(0.0, std::min(b, viewportHeight) - std::max(t, 0.0));
            if (visible > area) { area = visible; best = element; }
          }
        }
      }
    }
    // The next in tree order under the body.
    if (node->firstChild) { node = node->firstChild; continue; }
    while (node && node != body && !node->nextSibling) node = dom::ParentOf(node);
    if (!node || node == body) break;
    node = node->nextSibling;
  }
  if (!best) return qe::Null();
  Value out = qe::NewArray(ctx);
  qe::ArrayPush(ctx, out, dom::NodeValue(best));
  qe::ArrayPush(ctx, out, qe::FromNumber(std::round(area)));
  return out;
}

// The parent in the flat tree: the slot a slottable is assigned to, the host of a shadow root.
dom::Node* FlatParentOf(dom::Node* node) {
  if (node->IsElement() && node->AssignedSlot()) return node->AssignedSlot();
  dom::Node* p = dom::ParentOf(node);
  if (p && p->IsFragment() && static_cast<dom::DocumentFragment*>(p)->isShadowRoot) return static_cast<dom::DocumentFragment*>(p)->host;
  return p;
}

// The element offsetTop and the others are relative to, or null.
Value OffsetParent(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = ElementArg(args);
  Tree* tree = TreeFor(ctx, element);
  Box* box = tree ? PrincipalBox(*tree, element) : nullptr;
  if (!box) return qe::Null();
  dom::Document* document = element->nodeDocument;
  if (document->DocumentElement() == element) return qe::Null();
  if (element->IsHtml("body")) return qe::Null();
  const bool fixed = box->style->position == Position::Fixed;
  for (dom::Node* n = FlatParentOf(element); n; n = FlatParentOf(n)) {
    if (!n->IsElement()) continue;
    dom::Element* e = static_cast<dom::Element*>(n);
    Box* b = PrincipalBox(*tree, e);
    if (fixed) {
      if (b && b->style->containsPositioned) return dom::NodeValue(e);
      continue;
    }
    if (e->IsHtml("body")) return dom::NodeValue(e);
    if (!b) continue;
    if (b->style->position != Position::Static || b->style->containsPositioned) return dom::NodeValue(e);
    if (e->IsHtml("td") || e->IsHtml("th") || e->IsHtml("table")) return dom::NodeValue(e);
  }
  return qe::Null();
}

// __solarLayoutScroll(element or null, set, x, y): [x, y, maxX, maxY] of the element's scroll position (the viewport's for null).
Value Scroll(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.empty() ? nullptr : DOMObject::Cast<dom::Element>(args[0]);
  dom::Document* document = element ? element->nodeDocument : dom::AssociatedDocument(ctx);
  Value out = qe::NewArray(ctx);
  if (!document) return out;
  Tree* tree = (SetLayoutCause("script"), UpdateLayout(ctx, document));
  if (!tree) return out;  // (layout is being made: what asks for it from inside it is told nothing)
  const bool viewport = !element || element == ViewportElement(document);
  const dom::Node* key = viewport ? static_cast<const dom::Node*>(document) : element;
  double minX = 0, minY = 0, maxX = 0, maxY = 0;
  ScrollBounds(*tree, viewport ? nullptr : element, minX, minY, maxX, maxY);
  auto& position = tree->scroll[key];
  const std::pair<double, double> before = position;
  if (args.size() >= 4 && qe::ToBoolean(args[1])) {
    const double x = qe::ToNumber(ctx, args[2]), y = qe::ToNumber(ctx, args[3]);
    position.first = std::isnan(x) ? position.first : std::max(minX, std::min(maxX, x));
    position.second = std::isnan(y) ? position.second : std::max(minY, std::min(maxY, y));
  }
  position.first = std::max(minX, std::min(position.first, maxX));
  position.second = std::max(minY, std::min(position.second, maxY));
  if (args.size() >= 4 && qe::ToBoolean(args[1])) {
    ApplySticky(*tree);
    // What is near the viewport is worked out from where it is scrolled to.
    if (document->contentVisibilityAutoSeen) tree->builtFor = 0;
    AskForContentVisibilityFrame();
    // (The viewport's own scroll event is the window's: __solarScrolled.)
    if (!viewport && position != before) html::NoteElementScrolled(element);
  }
  qe::ArrayPush(ctx, out, qe::FromNumber(position.first));
  qe::ArrayPush(ctx, out, qe::FromNumber(position.second));
  qe::ArrayPush(ctx, out, qe::FromNumber(maxX));
  qe::ArrayPush(ctx, out, qe::FromNumber(maxY));
  return out;
}

// __solarSvgMatrix(element, screen): [a b c d e f] from the coordinates in an element of an svg to those of the window (screen) or of its <svg>'s
// content box; null for one that is not laid out.
Value SvgMatrix(Context& ctx, Value, qe::Args args, Value) {
  dom::Node* node = args.empty() ? nullptr : dom::ThisNode(ctx, args[0]);
  if (!node || !node->IsElement()) return qe::Null();
  dom::Element* element = static_cast<dom::Element*>(node);
  dom::Element* outer = OuterSvgOf(element);
  if (!outer) return qe::Null();
  Tree* tree = (SetLayoutCause("script"), UpdateLayout(ctx, outer->nodeDocument));
  if (!tree) return qe::Null();
  const auto found = tree->boxesOf.find(outer);
  const std::vector<Rect> rects = ClientRects(*tree, outer);
  if (found == tree->boxesOf.end() || found->second.empty() || rects.empty()) return qe::Null();
  const Box& box = *found->second.front();
  const double left = box.border.left + box.padding.left, top = box.border.top + box.padding.top;
  Affine matrix = SvgToViewport(ctx, element, box.width - left - box.border.right - box.padding.right, box.height - top - box.border.bottom - box.padding.bottom);
  if (args.size() > 1 && qe::ToBoolean(args[1])) matrix = Affine{1, 0, 0, 1, rects.front().x + left, rects.front().y + top} * matrix;
  Value out = qe::NewArray(ctx);
  for (const double v : {matrix.a, matrix.b, matrix.c, matrix.d, matrix.e, matrix.f}) qe::ArrayPush(ctx, out, qe::FromNumber(v));
  return out;
}

// __solarLayoutElementsAt(x, y): the elements under the point, topmost first.
Value ElementsAt(Context& ctx, Value, qe::Args args, Value) {
  Value out = qe::NewArray(ctx);
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (!document || args.size() < 2) return out;
  Tree* tree = (SetLayoutCause("script"), UpdateLayout(ctx, document));
  if (!tree) return qe::Null();  // (layout is being made: what asks for it from inside it is told nothing)
  for (dom::Element* e : ElementsAtPoint(*tree, qe::ToNumber(ctx, args[0]), qe::ToNumber(ctx, args[1]))) qe::ArrayPush(ctx, out, dom::NodeValue(e));
  return out;
}

Value Dump(Context& ctx, Value, qe::Args args, Value) {
  dom::Document* document = args.empty() ? dom::AssociatedDocument(ctx) : nullptr;
  if (!document) return qe::Undefined();
  Tree* tree = (SetLayoutCause("script"), UpdateLayout(ctx, document));
  if (!tree) return qe::Null();  // (layout is being made: what asks for it from inside it is told nothing)
  return qe::FromWtf8(ctx, DumpTree(*tree));
}

// The byte of the UTF-8 text at a UTF-16 offset.
size_t ByteOfUnit(const std::string& text, uint32_t unit) {
  size_t byte = 0;
  uint32_t units = 0;
  while (byte < text.size() && units < unit) {
    const unsigned char c = static_cast<unsigned char>(text[byte]);
    const size_t length = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    units += length == 4 ? 2 : 1;
    byte += length;
  }
  return std::min(byte, text.size());
}

// __solarLayoutProcessedText(textNode): the text of the node as the lines show it (white space processed, case transformed), or null if it has no box.
Value ProcessedText(Context& ctx, Value, qe::Args args, Value) {
  dom::Node* node = args.empty() ? nullptr : dom::ThisNode(ctx, args[0]);
  if (!node || !node->nodeDocument) return qe::Null();
  Tree* tree = (SetLayoutCause("script"), UpdateLayout(ctx, node->nodeDocument));
  if (!tree) return qe::Null();  // (layout is being made: what asks for it from inside it is told nothing)
  std::string out;
  bool any = false;
  for (Box* box : BoxesOf(*tree, node)) {
    if (box->kind != Box::Kind::Text) continue;
    // Contents that are skipped (content-visibility) are not rendered text.
    bool skipped = false;
    for (const Box* p = box->parent; p; p = p->parent) if (p->style && p->style->skipContents) skipped = true;
    if (skipped) continue;
    out += box->processed;
    any = true;
  }
  return any ? qe::FromWtf8(ctx, out) : qe::Null();
}

// __solarLayoutRangeRects(textNode, startUnit, endUnit): [x, y, w, h...] of the characters [start, end) of the text node, as the lines show them.
Value RangeRects(Context& ctx, Value, qe::Args args, Value) {
  Value out = qe::NewArray(ctx);
  dom::Node* node = args.empty() ? nullptr : dom::ThisNode(ctx, args[0]);
  if (!node || !node->nodeDocument || args.size() < 3) return out;
  const dom::CharacterData* text = static_cast<const dom::CharacterData*>(node);
  Tree* tree = (SetLayoutCause("script"), UpdateLayout(ctx, node->nodeDocument));
  if (!tree) return qe::Null();  // (layout is being made: what asks for it from inside it is told nothing)
  const size_t from = ByteOfUnit(text->data, static_cast<uint32_t>(qe::ToNumber(ctx, args[1])));
  const size_t to = ByteOfUnit(text->data, static_cast<uint32_t>(qe::ToNumber(ctx, args[2])));
  if (to <= from) return out;
  for (Box* box : BoxesOf(*tree, node)) {
    if (box->kind != Box::Kind::Text) continue;
    const Box* container = box->parent;
    while (container && container->kind != Box::Kind::Block) container = container->parent;
    if (!container) continue;
    const Rect origin = AbsoluteBorderBox(*container);
    for (const Line& line : container->lines) {
      for (const LineItem& item : line.items) {
        if (item.kind != LineItem::Kind::Text || item.box != box) continue;
        // The glyphs whose characters are in the range, along the piece.
        double pen = 0, low = 0, high = 0;
        bool any = false;
        for (size_t gi = 0; gi < item.text.glyphs.size(); ++gi) {
          const PieceGlyph& g = item.text.glyphs[gi];
          const size_t processed = item.text.begin + item.text.ClusterAt(gi);
          const double width = g.advance * item.text.fontSize;
          const size_t source = processed < box->SourceCount() ? box->SourceByte(processed) + box->R().textOffset : box->R().textOffset + box->text.size();
          if (source >= from && source < to) {
            if (!any) low = pen;
            any = true;
            high = pen + width;
            low = std::min(low, pen);
          }
          pen += width;
        }
        if (!any) continue;
        const double x = origin.x + item.rect.x + low;
        qe::ArrayPush(ctx, out, qe::FromNumber(x));
        qe::ArrayPush(ctx, out, qe::FromNumber(origin.y + item.rect.y));
        qe::ArrayPush(ctx, out, qe::FromNumber(high - low));
        qe::ArrayPush(ctx, out, qe::FromNumber(item.rect.height));
      }
    }
  }
  return out;
}

}  // namespace

void InstallResolvedHook();


namespace {
Context* g_cvContext = nullptr;
bool g_cvRequested = false;
bool g_updatesWanted = false;  // observers are watching: a frame is asked for when the tree, or the scroll, changes
}  // namespace

// A change of the tree, where content-visibility: auto is in use: a frame is asked for, as the rendering is updated after it.
void AskForContentVisibilityFrame() {
  if (g_cvRequested || !(css::g_contentVisibilityAutoMentioned || g_updatesWanted) || !g_cvContext) return;
  dom::Document* document = dom::AssociatedDocument(*g_cvContext);
  if (!document || !document->contentVisibilityWake) return;
  g_cvRequested = true;
  dom::CommittedViewSuspend suspend;
  Quanta::Embed::Call(*g_cvContext, qe::FromObject(document->contentVisibilityWake), qe::Undefined());
}

// __solarLayoutWantUpdates(bool): whether a frame is wanted when the tree or the scroll position changes.
Value WantUpdates(Context&, Value, qe::Args args, Value) {
  g_updatesWanted = !args.empty() && qe::ToBoolean(args[0]);
  return qe::Undefined();
}

// ---- IntersectionObserver ----

struct Sides {
  double left = 0, top = 0, right = 0, bottom = 0;
};

// The rectangle of an element as getBoundingClientRect gives it: all its rects together.
Sides BoundingEdges(const std::vector<Rect>& rects) {
  if (rects.empty()) return {};
  Sides e{rects[0].x, rects[0].y, rects[0].Right(), rects[0].Bottom()};
  for (const Rect& r : rects) {
    e = {std::min(e.left, r.x), std::min(e.top, r.y), std::max(e.right, r.Right()), std::max(e.bottom, r.Bottom())};
  }
  return e;
}

// What the boxes above the targets of one gathering clip: asked once for each, a list's items are all under the same ones.
class Clippers {
 public:
  explicit Clippers(Context& ctx) : ctx_(ctx) {}
  bool Clips(dom::Element* element) {
    const auto [at, fresh] = clips_.try_emplace(element, false);
    if (fresh) {
      const auto clipped = [&](const char* property) { return css::ResolvedValue(ctx_, element, property) != "visible"; };
      const std::string contain = css::ResolvedValue(ctx_, element, "contain");
      at->second = clipped("overflow-x") || clipped("overflow-y") || contain.find("paint") != std::string::npos || contain.find("strict") != std::string::npos || contain.find("content") != std::string::npos;
    }
    return at->second;
  }
  // The padding box, by the rectangle of the element and what clientLeft, clientTop, clientWidth and clientHeight say of it.
  const Sides& PaddingBox(Tree& tree, dom::Element* element) {
    const auto [at, fresh] = boxes_.try_emplace(element);
    if (fresh) {
      const Sides r = BoundingEdges(ClientRects(tree, element));
      double left = 0, top = 0, width = 0, height = 0;
      if (Box* box = PrincipalBox(tree, element)) {
        if (ViewportElement(element->nodeDocument) == element) {
          width = tree.viewportWidth;
          height = tree.viewportHeight;
        } else if (box->kind == Box::Kind::Block) {
          width = box->width - box->border.Horizontal() - box->Scrollbar().Horizontal();
          height = box->height - box->border.Vertical() - box->Scrollbar().Vertical();
        }
        if (box->kind == Box::Kind::Block) {
          left = box->border.left + box->Scrollbar().left;
          top = box->border.top + box->Scrollbar().top;
        }
      }
      at->second.left = r.left + std::round(left);
      at->second.top = r.top + std::round(top);
      at->second.right = at->second.left + std::round(width);
      at->second.bottom = at->second.top + std::round(height);
    }
    return at->second;
  }

 private:
  Context& ctx_;
  std::map<dom::Element*, bool> clips_;
  std::map<dom::Element*, Sides> boxes_;
};

// __solarLayoutIntersect(targets, root element or null, [value, percent] x 4 of the scroll margin): for each target (all connected) ten numbers: whether it has a box, its rectangle
// (left, top, right, bottom), whether anything of it is left after what clips it up to the root, and that part. The root's own rectangle and the thresholds are the caller's.
// (Written in script this was a getBoundingClientRect, a getClientRects and a getComputedStyle of every box above, for every target at every frame.)
Value Intersect(Context& ctx, Value, qe::Args args, Value) {
  Value out = qe::NewArray(ctx);
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (args.size() < 3 || !document) return out;
  const Value targets = args[0];
  dom::Element* root = args[1].is_null() ? nullptr : DOMObject::Cast<dom::Element>(args[1]);
  double margin[4] = {0, 0, 0, 0};
  bool percent[4] = {false, false, false, false}, anyMargin = false;
  for (int i = 0; i < 4; ++i) {
    margin[i] = qe::ToNumber(ctx, qe::Get(ctx, args[2], qe::FromNumber(2 * i)));
    percent[i] = qe::ToBoolean(qe::Get(ctx, args[2], qe::FromNumber(2 * i + 1)));
    anyMargin = anyMargin || margin[i] != 0;
  }
  const uint32_t count = qe::ToUint32(ctx, qe::Get(ctx, targets, "length"));
  Clippers clippers(ctx);
  std::map<dom::Document*, Tree*> trees;
  const auto treeOf = [&](dom::Document* of) {
    const auto [at, fresh] = trees.try_emplace(of, nullptr);
    if (fresh) at->second = (SetLayoutCause("script"), UpdateLayout(ctx, of));
    return at->second;
  };
  dom::Element* top = document->DocumentElement();
  dom::Element* body = nullptr;
  for (dom::Node* child = top ? dom::FirstChildOf(top) : nullptr; child && !body; child = dom::NextSiblingOf(child)) {
    if (child->IsElement() && static_cast<dom::Element*>(child)->IsHtml("body")) body = static_cast<dom::Element*>(child);
  }
  const auto push = [&](double v) { qe::ArrayPush(ctx, out, qe::FromNumber(v)); };
  for (uint32_t i = 0; i < count; ++i) {
    dom::Element* target = DOMObject::Cast<dom::Element>(qe::Get(ctx, targets, qe::FromNumber(i)));
    Tree* tree = target && target->nodeDocument ? treeOf(target->nodeDocument) : nullptr;
    const std::vector<Rect> rects = tree ? ClientRects(*tree, target) : std::vector<Rect>();
    const Sides box = BoundingEdges(rects);
    bool visible = !rects.empty() || box.right - box.left != 0 || box.bottom - box.top != 0;
    const bool inside = visible;
    if (visible && root) {
      bool contained = false;
      for (const dom::Node* n = target; n && !contained; n = dom::ParentOf(n)) contained = n == root;
      visible = contained;
    }
    Sides left = box;
    // The boxes between the target and the root that clip what is in them.
    for (dom::Node* n = target; visible;) {
      dom::Node* up = dom::ParentOf(n);
      if (!up && n->nodeType == dom::NodeType::DocumentFragment) up = static_cast<dom::DocumentFragment*>(n)->host;
      // Out of a frame's document into the one around it: what is left is what the frame shows of it, where the frame is.
      if (!up && n->IsDocument() && n != document) {
        dom::Document* inner = static_cast<dom::Document*>(n);
        dom::Element* frame = inner->frameElement;
        Tree* within = treeOf(inner);
        Tree* around = frame && frame->nodeDocument ? treeOf(frame->nodeDocument) : nullptr;
        Box* box = around ? PrincipalBox(*around, frame) : nullptr;
        if (!within || !box) { visible = !frame; break; }
        left = {std::max(left.left, 0.0), std::max(left.top, 0.0), std::min(left.right, within->viewportWidth), std::min(left.bottom, within->viewportHeight)};
        visible = left.left <= left.right && left.top <= left.bottom;
        const Sides at = BoundingEdges(ClientRects(*around, frame));
        const double x = at.left + box->border.left + box->padding.left, y = at.top + box->border.top + box->padding.top;
        left = {left.left + x, left.top + y, left.right + x, left.bottom + y};
        n = frame;
        continue;
      }
      n = up;
      if (!n || n == root) break;
      if (!n->IsElement()) continue;
      dom::Element* a = static_cast<dom::Element*>(n);
      if (a == top) continue;
      // The overflow of the body belongs to the viewport (when the root element's is visible), not to the body: the body clips nothing, and a body that is
      // as tall as its in-flow content (YouTube's is 0 high: everything of the page is absolutely positioned in it) would clip the whole page away.
      if (a == body && top && !clippers.Clips(top)) continue;
      if (!clippers.Clips(a)) continue;
      Tree* of = treeOf(a->nodeDocument);
      Sides clip = of ? clippers.PaddingBox(*of, a) : Sides{};
      // The scroll margin grows the box that clips, in the scrollers on the way.
      if (anyMargin) {
        const double w = clip.right - clip.left, h = clip.bottom - clip.top;
        clip.left -= percent[3] ? w * margin[3] / 100 : margin[3];
        clip.top -= percent[0] ? h * margin[0] / 100 : margin[0];
        clip.right += percent[1] ? w * margin[1] / 100 : margin[1];
        clip.bottom += percent[2] ? h * margin[2] / 100 : margin[2];
      }
      // Sides that touch count.
      left = {std::max(left.left, clip.left), std::max(left.top, clip.top), std::min(left.right, clip.right), std::min(left.bottom, clip.bottom)};
      visible = left.left <= left.right && left.top <= left.bottom;
    }
    push(inside);
    for (double v : {box.left, box.top, box.right, box.bottom}) push(v);
    push(visible);
    for (double v : {left.left, left.top, left.right, left.bottom}) push(v);
  }
  return out;
}

// __solarLayoutIsElement(value): whether it is an element, of whichever frame (instanceof knows only those of its own).
Value IsElementNative(Context&, Value, qe::Args args, Value) { return qe::FromBool(ElementArg(args) != nullptr); }

// __solarLayoutBoxSizes(element): [border width, border height, content width, content height, padding left, padding top, vertical writing mode] of the box as layout made it (no
// transforms), or null.
Value BoxSizes(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.empty() ? nullptr : DOMObject::Cast<dom::Element>(args[0]);
  if (!element || !element->nodeDocument) return qe::Null();
  const dom::Node* top = dom::ShadowIncludingRoot(element);
  if (!top || !top->IsDocument()) {  // (an element that is not in the document has no box)
    Value none = qe::NewArray(ctx);
    for (double v : {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}) qe::ArrayPush(ctx, none, qe::FromNumber(v));
    return none;
  }
  Tree* tree = (SetLayoutCause("script"), UpdateLayout(ctx, element->nodeDocument));
  if (!tree) return qe::Null();  // (layout is being made: what asks for it from inside it is told nothing)
  const std::vector<Box*>& boxes = BoxesOf(*tree, element);
  Value out = qe::NewArray(ctx);
  for (double v : {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}) qe::ArrayPush(ctx, out, qe::FromNumber(v));
  if (boxes.empty() || boxes[0]->kind != Box::Kind::Block) return out;
  const Box& box = *boxes[0];
  Value result = qe::NewArray(ctx);
  qe::ArrayPush(ctx, result, qe::FromNumber(box.width));
  qe::ArrayPush(ctx, result, qe::FromNumber(box.height));
  qe::ArrayPush(ctx, result, qe::FromNumber(std::max(0.0, box.width - box.border.Horizontal() - box.padding.Horizontal())));
  qe::ArrayPush(ctx, result, qe::FromNumber(std::max(0.0, box.height - box.border.Vertical() - box.padding.Vertical())));
  qe::ArrayPush(ctx, result, qe::FromNumber(box.padding.left));
  qe::ArrayPush(ctx, result, qe::FromNumber(box.padding.top));
  qe::ArrayPush(ctx, result, qe::FromNumber(box.style && box.style->writingMode != WritingMode::HorizontalTb));
  return result;
}

// __solarLayoutSetCvWake(function): the function that asks for a frame to send the contentvisibilityautostatechange events in.
Value SetCvWake(Context& ctx, Value, qe::Args args, Value) {
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (document) {
    document->contentVisibilityWake = !args.empty() && qe::IsObject(args[0]) ? args[0].as_object() : nullptr;
    document->NoteWrite();
  }
  return qe::Undefined();
}

// __solarLayoutCvTake(): [element, skipped, ...] for the content-visibility: auto elements whose state is not what the last event told.
Value CvTake(Context& ctx, Value, qe::Args, Value) {
  g_cvRequested = false;
  Value out = qe::NewArray(ctx);
  dom::Document* document = dom::AssociatedDocument(ctx);
  // (Nothing is asked of layout before a box that needs it has been made: a sheet that mentions the keyword is not that, and every poll was a layout of the page.)
  if (!document || !(document->contentVisibilityAutoSeen || document->containIntrinsicAutoSeen)) return out;
  Tree* tree = (SetLayoutCause("script"), UpdateLayout(ctx, document));
  if (!tree) return qe::Null();  // (layout is being made: what asks for it from inside it is told nothing)
  const auto walk = [&](auto&& self, const Box& box) -> void {
    // The size of what is rendered in a frame is what a skipped box has next, if it asks for the last size (contain-intrinsic-size: auto, and content-visibility: auto).
    if (box.kind == Box::Kind::Block && box.node && box.node->IsElement() && box.style && !box.style->skipContents &&
        (box.style->containIntrinsicWidthAuto || box.style->containIntrinsicHeightAuto || box.style->contentVisibilityAuto)) {
      dom::Element* element = static_cast<dom::Element*>(box.node);
      element->MakeX().lastRenderedWidth = std::max(0.0, box.width - box.border.Horizontal() - box.padding.Horizontal());
      element->MakeX().lastRenderedHeight = std::max(0.0, box.height - box.border.Vertical() - box.padding.Vertical());
    }
    // Without the keyword there is nothing to remember: what was remembered is gone.
    if (box.kind == Box::Kind::Block && box.node && box.node->IsElement() && box.style && !box.style->containIntrinsicWidthAuto && !box.style->containIntrinsicHeightAuto && !box.style->contentVisibilityAuto) {
      if (auto& x = static_cast<dom::Element*>(box.node)->extras) x->lastRenderedWidth = x->lastRenderedHeight = -1;
    }
    if (box.kind == Box::Kind::Block && box.node && box.node->IsElement() && box.style && box.style->contentVisibilityAuto) {
      dom::Element* element = static_cast<dom::Element*>(box.node);
      const signed char state = element->contentVisible ? 0 : 1;
      if (element->contentVisibilityReported != state) {
        element->contentVisibilityReported = state;
        qe::ArrayPush(ctx, out, qe::FromObject(element));
        qe::ArrayPush(ctx, out, qe::FromBool(state == 1));
      }
    }
    for (const auto& child : box.children) self(self, *child);
  };
  if (tree && tree->root) walk(walk, *tree->root);
  return out;
}

bool BeingRendered(dom::Element* element) {
  dom::Document* document = element->nodeDocument;
  if (!g_cvContext || !document || document != dom::AssociatedDocument(*g_cvContext)) return true;
  Tree* tree = UpdateLayout(*g_cvContext, document);
  if (!tree) return true;
  const std::vector<Box*>& boxes = BoxesOf(*tree, element);
  if (boxes.empty()) {
    // (display: contents has no box of its own, and is rendered.)
    return solar::css::ComputedValue(*g_cvContext, element, "display") == "contents";
  }
  for (const Box* p = boxes[0]->parent; p; p = p->parent) {
    if (p->style && p->style->skipContents && !p->style->contentVisibilityAuto) return false;
  }
  return true;
}

// What a box remembered of its size (contain-intrinsic-size: auto) goes with it when it leaves the document.
void ForgetRenderedSizes(dom::Node* node) {
  if (!css::g_contentVisibilityAutoMentioned) return;
  for (dom::Node* n = node; n; n = n->NextInTree(node)) {
    if (dom::Element* e = dom::AsElement(n); e && e->extras) e->extras->lastRenderedWidth = e->extras->lastRenderedHeight = -1;
  }
}

void InstallLayoutNatives(Context& ctx) {
  dom::g_nodeRemovedHook = ForgetRenderedSizes;
  dom::g_beingRenderedHook = BeingRendered;
  g_cvContext = &ctx;
  dom::g_treeChangeHook = AskForContentVisibilityFrame;
  InstallResolvedHook();
  qe::DefineGlobalFunction(ctx, "__solarLayoutMetrics", Metrics, 1);
  qe::DefineGlobalFunction(ctx, "__solarSvgMatrix", SvgMatrix, 2);
  web::g_wheelBlockerAdded = [](web::JsEventTarget* target) {
    if (target->ops != dom::NodeEventOps()) return;  // (the window and the others that are no nodes)
    dom::Node* node = static_cast<dom::Node*>(target);
    if (!node->IsElement()) return;
    dom::Element* element = static_cast<dom::Element*>(node);
    dom::Document* document = element->nodeDocument;
    // (Of the whole page, as of the window and the document, such a listener is taken for a passive one: the page's scrolling does not wait for it.)
    if (!document || element == document->DocumentElement() || element->IsHtml("body")) return;
    if (std::find(document->wheelBlockers.begin(), document->wheelBlockers.end(), element) == document->wheelBlockers.end() && document->wheelBlockers.size() < 256) document->wheelBlockers.push_back(element);
  };
  qe::DefineGlobalFunction(ctx, "__solarLayoutRects", ClientRectsNative, 1);
  qe::DefineGlobalFunction(ctx, "__solarLargestContent", LargestContent, 3);
  qe::DefineGlobalFunction(ctx, "__solarLayoutOffsetParent", OffsetParent, 1);
  qe::DefineGlobalFunction(ctx, "__solarLayoutScroll", Scroll, 4);
  qe::DefineGlobalFunction(ctx, "__solarLayoutElementsAt", ElementsAt, 2);
  qe::DefineGlobalFunction(ctx, "__solarLayoutDump", Dump, 0);
  qe::DefineGlobalFunction(ctx, "__solarLayoutRangeRects", RangeRects, 3);
  qe::DefineGlobalFunction(ctx, "__solarLayoutProcessedText", ProcessedText, 1);
  qe::DefineGlobalFunction(ctx, "__solarLayoutSetCvWake", SetCvWake, 1);
  qe::DefineGlobalFunction(ctx, "__solarLayoutWantUpdates", WantUpdates, 1);
  qe::DefineGlobalFunction(ctx, "__solarLayoutBoxSizes", BoxSizes, 1);
  qe::DefineGlobalFunction(ctx, "__solarLayoutIntersect", Intersect, 3);
  qe::DefineGlobalFunction(ctx, "__solarLayoutIsElement", IsElementNative, 1);
  qe::DefineGlobalFunction(ctx, "__solarLayoutCvTake", CvTake, 0);
}

}  // namespace solar::layout
