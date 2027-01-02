/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "solar/dom/Node.h"
#include "solar/font/Face.h"
#include "solar/layout/Style.h"
#include "solar/layout/ThinString.h"
#include "solar/layout/ThinVector.h"

// The box tree (https://www.w3.org/TR/CSS22/visuren.html): what the elements and text of a document come to as boxes, and where layout
// puts them. Layout reads the DOM only to build this, and works on the tree after.
namespace solar::layout {

struct Rect {
  double x = 0, y = 0, width = 0, height = 0;
  double Right() const { return x + width; }
  double Bottom() const { return y + height; }
};

// A length in px as the box tree keeps it: a float, which is finer than the 1/64 px other engines lay out in, at half the room of a double. Arithmetic is in double;
// a comparison with a double is at the precision it is kept in. It is rounded down, as other engines do
// with their fixed point, so that parts that add up to the whole (percentages of a row) never come out wider than it; a value that is a float but for the noise of double arithmetic stays it.
struct Coord {
  float v = 0;
  constexpr Coord() = default;
  explicit Coord(double d) : v(Down(d)) {}
  static float Down(double d) {
    const float f = static_cast<float>(d);
    return f - d > 1e-9 ? std::nextafter(f, -std::numeric_limits<float>::infinity()) : f;
  }
  Coord& operator=(double d) {
    v = Down(d);
    return *this;
  }
  operator double() const { return v; }
  Coord& operator+=(double d) { return *this = v + d; }
  Coord& operator-=(double d) { return *this = v - d; }
  Coord& operator*=(double d) { return *this = v * d; }
  Coord& operator/=(double d) { return *this = v / d; }
  friend bool operator==(const Coord& a, double b) { return a.v == Coord(b).v; }
  friend bool operator==(const Coord& a, const Coord& b) { return a.v == b.v; }
  friend bool operator==(const Coord& a, int b) { return a.v == static_cast<float>(b); }
};

// A rectangle as the lines keep it (see Coord): there is one for each piece of each line of a page.
struct CoordRect {
  Coord x, y, width, height;
  CoordRect() = default;
  CoordRect(const Rect& r) : x(r.x), y(r.y), width(r.width), height(r.height) {}
  CoordRect(double x, double y, double width, double height) : x(x), y(y), width(width), height(height) {}
  operator Rect() const { return {x, y, width, height}; }
  double Right() const { return static_cast<double>(x) + width; }
  double Bottom() const { return static_cast<double>(y) + height; }
};

struct Edges {
  Coord top, right, bottom, left;
  Edges() = default;
  Edges(double t, double r, double b, double l) : top(t), right(r), bottom(b), left(l) {}
  double Horizontal() const { return static_cast<double>(left) + right; }
  double Vertical() const { return static_cast<double>(top) + bottom; }
};

struct Box;

// Where a grid container's lines are, for the positioned boxes whose containing block is one of its areas.
struct GridLines {
  std::vector<double> start[2], end[2];                 // [0] rows, [1] columns: each track's edges, in the container's padding box
  int explicitCount[2] = {0, 0};
  int implicitBefore[2] = {0, 0};
  std::vector<std::vector<std::string>> names[2];       // the names of each line
};

// The tracks a grid container that is a subgrid in an axis takes from the grid it is an item of: the sizes of the tracks it spans and the names of their lines.
struct SubgridTracks {
  bool active = false;
  std::vector<double> sizes;
  std::vector<std::vector<std::string>> names;  // one more than the sizes: the lines
  double gap = 0;
};

// A glyph of a piece of text, as layout and painting read it: 8 bytes, where a font::Glyph is 24 (a page of a million and a half characters kept 36 MB of
// them). Read through TextPiece (IdAt, ClusterAt, OffsetAt): what does not fit here, and the offsets that only marks and the like have, is in TextPiece::extras.
struct PieceGlyph {
  float advance = 0;      // in em
  uint16_t id = 0;        // (unless the piece has extras)
  uint16_t cluster = 0;   // relative to the piece's begin (unless the piece has extras)
};
static_assert(sizeof(PieceGlyph) == 8);
// The id of an entry of a plain piece's `glyphs` that says its character has no glyph of its own: it is covered by the glyph before it (a ligature).
constexpr uint16_t kCoveredGlyph = 0xFFFF;
struct GlyphOffset {
  float x = 0, y = 0;  // in em, as font::Glyph has them
};
// What a glyph of a piece that has them has besides: its offsets, and its id and cluster whole. One for every glyph of the piece, or none.
struct GlyphExtra {
  GlyphOffset offset;
  uint32_t id = 0;
  uint32_t cluster = 0;
};

// A piece of text on a line, shaped.
struct TextPiece {
  Box* box = nullptr;           // the text box it is of
  uint32_t begin = 0, end = 0;  // byte range in the box's processed text
  Coord x, width;               // on the line
  Coord baselineShift;          // from the line's baseline, up positive
  Coord fontSize{16};
  std::shared_ptr<font::Face> face;
  ThinVector<PieceGlyph> glyphs;   // advances in em, clusters relative to `begin`
  ThinVector<GlyphExtra> extras;    // one for each glyph where any glyph of the piece has an offset, or an id or a cluster too large for a PieceGlyph; empty otherwise (nearly always)
  // The box's processed text (its characters shared, not copied), when the piece is plain: each of its characters is one glyph, in order, and is below
  // font::Face::kPlainLimit (one or two bytes). The glyph is the face's own for the character with its own advance (font::Face::PlainAt), but for those in
  // `glyphs`, which are then only those, in order of their clusters: another glyph, or another advance, as kerning makes, or none where the character is
  // covered by the glyph before it (kCoveredGlyph: a ligature). The glyphs are made from the text as they are read, with a GlyphReader (most of the text of a
  // page is so: a million glyphs of 8 bytes on a long article).
  ThinString plain;
  // How many glyphs it has.
  size_t GlyphCount() const {
    if (plain.empty()) return glyphs.size();
    size_t count = 0;
    const char* text = plain.data();
    for (uint32_t i = begin; i < end; ++i) count += (static_cast<unsigned char>(text[i]) & 0xC0) != 0x80;
    for (const PieceGlyph& kept : glyphs) count -= kept.id == kCoveredGlyph;
    return count;
  }
  // The glyph at an index, of a piece that is not plain (a plain one is read with a GlyphReader).
  uint32_t IdAt(size_t i) const { return extras.empty() ? glyphs[i].id : extras[i].id; }
  uint32_t ClusterAt(size_t i) const { return extras.empty() ? glyphs[i].cluster : extras[i].cluster; }
  GlyphOffset OffsetAt(size_t i) const { return extras.empty() ? GlyphOffset{} : extras[i].offset; }
  // The glyphs are of more than one face where the text is (a character the first face does not have is from another): each stretch with its face.
  struct FaceRun {
    std::shared_ptr<font::Face> face;
    size_t begin = 0, end = 0;  // in `glyphs`
  };
  ThinVector<FaceRun> faceRuns;
};

// A glyph of a piece, as it is read.
struct GlyphRead {
  uint32_t id = 0;
  uint32_t cluster = 0;  // relative to the piece's begin
  float advance = 0;     // in em
  GlyphOffset offset;
};
// The glyphs of a piece, one after the other: `for (GlyphReader g(piece); g.More(); g.Next()) ... g->advance ...`. (A plain piece keeps none: each is made from
// the character it is.)
class GlyphReader {
 public:
  explicit GlyphReader(const TextPiece& piece) : piece_(piece) { Load(); }
  bool More() const { return more_; }
  const GlyphRead& operator*() const { return glyph_; }
  const GlyphRead* operator->() const { return &glyph_; }
  size_t Index() const { return index_; }
  void Next() {
    ++index_;
    byte_ += length_;
    Load();
  }

 private:
  void Load() {
    if (piece_.plain.empty()) {
      more_ = index_ < piece_.glyphs.size();
      if (more_) glyph_ = {piece_.IdAt(index_), piece_.ClusterAt(index_), piece_.glyphs[index_].advance, piece_.OffsetAt(index_)};
      return;
    }
    const char* text = piece_.plain.data();
    size_t at;
    char32_t c;
    for (;;) {
      at = piece_.begin + byte_;
      more_ = at < piece_.end;
      if (!more_) return;
      const unsigned char first = static_cast<unsigned char>(text[at]);
      c = first;
      length_ = 1;
      if (first >= 0x80 && at + 1 < piece_.end) {  // (two bytes at most: a plain piece has nothing above kPlainLimit)
        c = (static_cast<char32_t>(first & 0x1F) << 6) | (static_cast<unsigned char>(text[at + 1]) & 0x3F);
        length_ = 2;
      }
      // (A character the glyph before covers has none: the next character is read.)
      if (exception_ < piece_.glyphs.size() && piece_.glyphs[exception_].cluster == byte_ && piece_.glyphs[exception_].id == kCoveredGlyph) {
        ++exception_;
        byte_ += length_;
        continue;
      }
      break;
    }
    if (exception_ < piece_.glyphs.size() && piece_.glyphs[exception_].cluster == byte_) {
      const PieceGlyph& kept = piece_.glyphs[exception_++];
      glyph_ = {kept.id, byte_, kept.advance, {}};
      return;
    }
    const font::Face::PlainGlyph& own = piece_.face->PlainAt(c);
    glyph_ = {own.id, byte_, own.advance, {}};
  }
  const TextPiece& piece_;
  size_t index_ = 0;
  uint32_t byte_ = 0;
  uint8_t length_ = 0;
  bool more_ = false;
  uint32_t exception_ = 0;  // (of a plain piece: the next of its glyphs that is kept)
  GlyphRead glyph_;
};

// Something placed on a line: text, or the edge of an inline box, or an atomic inline.
struct LineItem {
  enum class Kind { Text, Atomic, OpenBox, CloseBox } kind = Kind::Text;
  Box* box = nullptr;
  CoordRect rect;                // relative to the block container's border box
  TextPiece text;
};

struct Line {
  Rect rect;           // relative to the block container's content box origin... (see Box::lines)
  double baseline = 0; // from the line's top
  ThinVector<LineItem> items;
};

// What the layout of a ::first-line did to the boxes of a block container, to be undone before it is laid out again.
struct FirstLineEdit {
  Box* box = nullptr;
  std::shared_ptr<const BoxStyle> style;  // the style the box had (when the edit is a change of style)
  Box* tail = nullptr;                    // the box the rest of it was split off into (a split)
  std::string text;                       // the text of a split text box, whole
  size_t moved = 0;                       // the children of a split inline box that went to the tail
};

// What the layout of a box was given and what it came to, for the box to be left as it is when it is asked to lay out in the same way again
// (the contents of it, in the frame of the tree they were converted to, stay where they are).
// (Its flags are together, so that it and the pointer to a second one fit a size class of 384 bytes: see Box::MemoStore.)
struct LayoutMemo {
  bool valid = false;
  bool shrinkToFit = false, keepOwnFrame = false, keepScrollbars = false;
  bool scrollbarForce[2] = {false, false};
  bool collapsedThrough = false;
  Coord cbWidth, cbHeight, forceWidth, forceHeight, availOverride, inlineCbHeight, viewportWidth, viewportHeight;
  Coord x, y, width, height, ownWidth, ownHeight;
  Edges margin, border, padding, scrollbar;
  Coord topPositive, topNegative, bottomPositive, bottomNegative;
  Coord staticX, staticY, shiftX, shiftY, baseline{-1}, firstBaseline{-1}, minContent{-1}, maxContent{-1};
  Coord ownFirstBaseline{-1}, ownLastBaseline{-1};
};

// What an absolutely positioned box was placed from, and what placing it made of it: placed from the same again, with nothing in it changed (the box was taken over from the tree
// before), it is left as it was (see PlaceOneAt).
struct PlacedMemo {
  Coord cbX, cbY, cbWidth, cbHeight;  // (the rectangle, whichever box it is of: a box made again for what changed in it is another box)
  const void* style = nullptr;
  Coord staticLeft, staticTop, spL, spR, spT, spB, originX, originY;
  Coord viewportWidth, viewportHeight;
  int inlineSide = 0, blockSide = 0, cbMode = 0, cbDirection = 0;
  bool orthogonal = false;
  LayoutMemo out;  // (its key is not used: only what is given back)
};

// What few boxes have: replaced elements and form controls, list items, ruby, ::first-line, grids, anchored boxes. Kept apart, in a block made when one of them is
// first written (see Box::W), so that the box of a plain element or of a text is a size class smaller (a page has a box for each of tens of thousands of nodes).
struct BoxRare {
  // Replaced boxes: the natural size, negative where there is none.
  double naturalWidth = -1, naturalHeight = -1;
  bool defaultSize = false;  // 300 by 150 because the picture says no size and no ratio: the ratio of those is not its ratio
  double emptyWidth = -1, emptyHeight = -1;  // a form control: its size with nothing in it, which size containment gives it
  double controlAscent = -1;  // a form control with text: where its baseline is, from the top of its content box
  double naturalRatio = 0;   // width / height, 0 when it has none
  std::string imageUrl;      // an image (img, input type=image): its address, absolute, for painting
  double attrWidth = -1, attrHeight = -1;  // the width and height attributes, which size it when the style does not
  int listValue = 0;           // a list item's counter
  double rubyOver = 0, rubyUnder = 0;  // a ruby: how far its annotations reach above and below it, which the line it is on makes room for
  uint8_t rubyRole = 0;        // in a ruby: 1 a base, 2 an annotation over it, 3 one under it
  std::shared_ptr<const BoxStyle> firstLineStyle;  // the style of its ::first-line, when it has one
  std::shared_ptr<const BoxStyle> anchoredStyle;   // a positioned box with anchors: its style with their lengths worked out, as it was placed
  std::vector<FirstLineEdit> firstLineEdits;
  std::shared_ptr<GridLines> gridLines;  // a grid container's, once laid out
  Edges scrollbar;               // see Box::Scrollbar
  double stickyX = 0, stickyY = 0;  // see Box::StickyX
  Coord shiftX, shiftY;          // see Box::ShiftX
  uint32_t textOffset = 0;       // Text: where the characters are in the node's data, when the node's text is in more than one box
  struct SubgridStore {
    SubgridTracks axis[2];
  };
  std::unique_ptr<SubgridStore> subgridStore;
};

// What a block container's inline contents come to before they are broken into lines (the text processed, shaped and its break opportunities found), kept from the
// sizes of its contents for its layout in the same layout: see Inline.cpp. A box that goes takes its own with it.
extern thread_local size_t g_preparedTextLive;
void ForgetPreparedText(const Box* box);

struct Box {
  ~Box() {
    if (g_preparedTextLive) ForgetPreparedText(this);
  }
  enum class Kind : uint8_t { Block, Inline, Text, LineBreak };
  Kind kind = Kind::Block;
  bool anonymous = false;
  bool inlineLevel = false;   // takes part in its parent's inline formatting context (inline boxes, text, atomic inlines)
  bool replaced = false;
  bool outsideMarker = false;  // a list item's marker, outside its principal box
  bool formControl = false;   // a form control: a box with a size of its own when its width and height are auto
  bool hasInlineContent = false;  // the children are all inline-level
  bool collapsedThrough = false;
  dom::Node* node = nullptr;  // null for anonymous boxes
  std::shared_ptr<const BoxStyle> style;
  Box* parent = nullptr;
  ThinVector<std::unique_ptr<Box>> children;

  ThinString text;            // Text: the characters of the node
  ThinString processed;       // Text: after white space and text-transform, as shaped
  // Text: for each byte of `processed` the byte of `text` it came from (one more at the end); empty where each byte came from the same byte of it — nothing was
  // collapsed or taken out, as in most text — which is not kept as four bytes for each of its bytes. Read through SourceByte and SourceCount.
  // (Apart, and made only for such a text: 8 bytes in every box and not 24.)
  std::unique_ptr<std::vector<uint32_t>> processedSource;
  size_t SourceCount() const { return !processedSource ? processed.size() + 1 : processedSource->size(); }
  size_t SourceByte(size_t at) const { return !processedSource ? at : (*processedSource)[at]; }  // (at < SourceCount())
  dom::Name pseudo;           // "before", "after", "marker", "first-letter" for generated content (a name: 8 bytes, not a string's 32)


  // The border box in its own frame, before the sizes are turned into the parent's: the frame the contents are placed in.
  Coord ownWidth, ownHeight;
  WritingMode Mode() const { return style->writingMode; }

  // ---- Layout ----
  // The border box, relative to the parent's border box (for an inline box: its first fragment, relative to the block container).
  Coord x, y, width, height;
  Edges margin, border, padding;
  // The room scrollbars take, which is part of the padding (and gutters, which are kept whether or not a scrollbar is shown): with the rare fields, as only a box
  // that scrolls or keeps a gutter has any. Scrollbar() to read it, SetScrollbar() to write it.
  const Edges& Scrollbar() const;
  void SetScrollbar(const Edges& edges);
  // Inline boxes: where each piece of it fell, relative to the border box of the block container that holds the lines.
  ThinVector<Rect> fragments;
  // Block containers with inline content: the lines, in the container's border box.
  ThinVector<Line> lines;
  // The tracks a subgrid takes from the grid around it (with the rare fields: nearly no box is a subgrid).
  SubgridTracks& Subgrid(int axis);
  const SubgridTracks& SubgridRead(int axis) const;
  void ClearSubgridActive();
  // Margin collapsing: the margins that go out through the top and bottom of the box as sums of the largest positive and most negative.
  Coord topPositive, topNegative, bottomPositive, bottomNegative;
  // Out of flow boxes: where the box would have been, in the border box of its parent (for position: absolute's auto offsets).
  Coord staticX, staticY;
  // position: relative shifts. With the rare fields: ShiftX(), ShiftY(), SetShift().
  double ShiftX() const;
  double ShiftY() const;
  void SetShift(double x, double y);
  // position: sticky: how far the box is moved from where it is in the flow (it is in x and y already). With the rare fields: StickyX(), StickyY(), SetSticky().
  double StickyX() const;
  double StickyY() const;
  void SetSticky(double x, double y);
  // Baselines of the box (from its top): the last line's, for aligning inline-blocks, and the first's, for flex and grid items; negative if none.
  Coord baseline{-1};
  Coord firstBaseline{-1};
  Coord ownFirstBaseline{-1}, ownLastBaseline{-1};  // the baselines in the box's own frame (the others are given up when it is turned into its parent's)
  // A flex or grid item is its own formatting context whatever its style.
  // Kept from the tree before when nothing in it changed (see Builder): a box whose subtree depends on more than the document's nodes is volatile.
  // The last two ways it was laid out, and which of them the boxes under it are as laid out in now (a box that is asked in two ways in turn by its parent, a flex item that is
  // stretched after it was measured, has both): see LayoutBlockLevel.
  static constexpr int kMemoSlots = 2;
  // (Only the boxes that are laid out as block-level boxes have them, which is a part of the boxes; one is ~400 bytes, so it is made when the first is stored.)
  // The first way is kept with the store and the second apart, made when it is first written: most boxes are only ever laid out in one way, and two ways
  // together were a block of 768 bytes for each block of a page (more than the box).
  // (What few boxes have, the second way and how a box out of the flow was placed, is apart again: the store is then a size class of 192 bytes, not 224.)
  struct MemoExtra {
    std::unique_ptr<LayoutMemo> second;
    std::unique_ptr<PlacedMemo> placed;  // a box taken out of the flow: how it was placed last
    uint32_t placedSerial = 0;           // the tree in which it was last placed (see PlacedMemo)
    // A table cell whose table moved what it holds down after it was laid out (vertical-align): by how much, and how high what it holds was before (a cell given back as it
    // was holds it where it was moved to). Exact: the same layout again comes to the same place to the last bit.
    double cellShift = 0, cellContent = 0;
  };
  struct MemoStore {
    LayoutMemo first;
    std::unique_ptr<MemoExtra> extra;
    MemoExtra& Extra() {
      if (!extra) extra = std::make_unique<MemoExtra>();
      return *extra;
    }
    LayoutMemo* Second() const { return extra ? extra->second.get() : nullptr; }
    PlacedMemo* Placed() const { return extra ? extra->placed.get() : nullptr; }
  };
  std::unique_ptr<MemoStore> memoStore;
  LayoutMemo& Memo(int i) {
    if (!memoStore) memoStore = std::make_unique<MemoStore>();
    if (i == 0) return memoStore->first;
    MemoExtra& extra = memoStore->Extra();
    if (!extra.second) extra.second = std::make_unique<LayoutMemo>();
    return *extra.second;
  }
  // The way in slot i, or null when there is none written.
  const LayoutMemo* MemoAt(int i) const { return !memoStore ? nullptr : i == 0 ? &memoStore->first : memoStore->Second(); }
  bool MemoValid(int i) const {
    const LayoutMemo* memo = MemoAt(i);
    return memo && memo->valid;
  }
  void InvalidateMemos() {
    if (!memoStore) return;
    memoStore->first.valid = false;
    if (LayoutMemo* second = memoStore->Second()) second->valid = false;
  }
  // (The flags are kept together: one apart from the next left seven bytes empty each time, and the box a size class larger.)
  bool scrollbarForce[2] = {false, false};  // a scrollbar overflow: auto came to need: [0] the one on the right or left, [1] the one at the bottom
  bool forceBfc = false;
  bool volatileSubtree = false;
  bool sameDom = false;   // an element's box: nothing of the element or under it (nodes, attributes) is another than when the box before it was made (see Graft)
  int8_t memoDesc = -1;
  bool memoStrict = false;        // it was left unsettled once: it is left as it was only when asked the way its contents are laid out as
  bool memoStrictFresh = false;  // it was made strict by the last layout (see LayoutDocument): it stays so for the next, and is let go of after it if it was not found unsettled again
  mutable int8_t autoOverflowBelow = -1;  // the box, or one under it, has an overflow of auto (-1: not looked at)
  mutable uint8_t featuresBelow = 0;
  bool memoInconsistent = false;  // its size and place are those of another slot than the one its contents are laid out as: to be settled before the layout is done
  bool converted = false;  // what is in it is in the physical frame already (it has not been laid out since)
  // (The serials of trees are kept in their low 32 bits, in the room after the flags: equal is all that is asked of them.)
  uint32_t reusedIn = 0;  // the build that took it over from the tree before
  uint32_t hitSerial = 0;  // the tree in which layout left it as it was (see LayoutMemo); the complement of the serial of the one that last laid it out anew
  // What there is in the box and under it that the passes over the whole tree look for (a box that scrolls, an iframe, one that sticks, one taken out of the flow), so that a pass goes only where
  // something is: worked out the first time it is asked for, for the boxes of a tree that is made (a box that is kept for a later tree keeps it: what is under it is as it was).
  // kHeights: a box whose layout reads the height of its containing block, or whose children read whether its own is definite (a percentage height, min-height or max-height,
  // stretch, a percentage flex-basis or top or bottom; a replaced box, a ratio, a grid, a table, columns, a control): without one, a box is laid out the same whatever that height is.
  enum Feature : uint8_t { kScroller = 1, kIframe = 2, kSticky = 4, kOutOfFlow = 8, kVertical = 16, kHeights = 32, kKnown = 128 };
  uint8_t FeaturesBelow() const;
  // What is under it is to be looked at again (its styles or its children changed where they are): for it and the boxes it is in.
  void ForgetFeatures() {
    for (Box* b = this; b; b = b->parent) b->featuresBelow = 0;
  }
  // Intrinsic widths, cached.
  Coord minContent{-1}, maxContent{-1};
  uint32_t selectorBuilt = UINT32_MAX;  // an element's box: the count of changes in its nodes (not in their styles) when they were last known to be what its boxes are of (see RestyleInPlace)

  // The rare fields: R() to read them (the defaults where the box has none), W() to write them (made on the first write).
  std::unique_ptr<BoxRare> rare;
  const BoxRare& R() const {
    static const BoxRare none;
    return rare ? *rare : none;
  }
  BoxRare& W() {
    if (!rare) rare = std::make_unique<BoxRare>();
    return *rare;
  }

  Box* AddChild(std::unique_ptr<Box> child) {
    child->parent = this;
    children.push_back(std::move(child));
    return children.back().get();
  }
  bool IsBlockLevel() const { return !inlineLevel; }
  // (Text takes the style of its parent, which may be floating or positioned: that is not the text.)
  bool IsOutOfFlow() const { return kind == Kind::Block && style && (style->IsOutOfFlow() || style->IsFloating()); }
  dom::Element* element() const { return node && node->IsElement() ? static_cast<dom::Element*>(node) : nullptr; }
  double ContentLeft() const { return border.left + padding.left; }
  double ContentTop() const { return border.top + padding.top; }
  double ContentWidth() const { return width - border.Horizontal() - padding.Horizontal(); }
  double ContentHeight() const { return height - border.Vertical() - padding.Vertical(); }
};
// A page has a box for each of tens of thousands of nodes, and the allocator's size classes go 224, 256, 320: a field more can cost a quarter of each.
inline const Edges& Box::Scrollbar() const { return R().scrollbar; }
inline void Box::SetScrollbar(const Edges& edges) {
  if (rare || edges.top || edges.right || edges.bottom || edges.left) W().scrollbar = edges;
}
inline double Box::StickyX() const { return rare ? rare->stickyX : 0; }
inline double Box::StickyY() const { return rare ? rare->stickyY : 0; }
inline double Box::ShiftX() const { return rare ? static_cast<double>(rare->shiftX) : 0; }
inline double Box::ShiftY() const { return rare ? static_cast<double>(rare->shiftY) : 0; }
inline void Box::SetShift(double x, double y) {
  if (rare || x || y) {
    W().shiftX = x;
    W().shiftY = y;
  }
}
inline SubgridTracks& Box::Subgrid(int axis) {
  BoxRare& r = W();
  if (!r.subgridStore) r.subgridStore = std::make_unique<BoxRare::SubgridStore>();
  return r.subgridStore->axis[axis];
}
inline const SubgridTracks& Box::SubgridRead(int axis) const {
  static const SubgridTracks none;
  return rare && rare->subgridStore ? rare->subgridStore->axis[axis] : none;
}
inline void Box::ClearSubgridActive() {
  if (rare && rare->subgridStore) rare->subgridStore->axis[0].active = rare->subgridStore->axis[1].active = false;
}
inline void Box::SetSticky(double x, double y) {
  if (rare || x || y) {
    W().stickyX = x;
    W().stickyY = y;
  }
}
static_assert(sizeof(Box) <= 256, "Box grew past its size class");
static_assert(sizeof(Box::MemoStore) <= 192, "the store of the ways a box was laid out grew past its size class");

// Whether the box is painted as a stacking context: what its style says, and a flex or grid item with a z-index, positioned or not (the style alone does not know it is one).
inline bool IsStackingContext(const Box& box) {
  if (box.style->stackingContext) return true;
  if (!box.parent || !box.parent->style || box.style->zIndex.empty() || box.style->zIndex == "auto") return false;
  const Display display = box.parent->style->display;
  return display == Display::Flex || display == Display::InlineFlex || display == Display::Grid || display == Display::InlineGrid;
}

// The layout of a document.
inline uint64_t NextTreeSerial() {
  static uint64_t last = 0;
  return ++last;
}

struct Tree {
  uint64_t serial = NextTreeSerial();
  std::unique_ptr<Box> root;  // the initial containing block, anonymous, whose only child is the root element's box
  std::unordered_map<const dom::Node*, std::vector<Box*>> boxesOf;
  double viewportWidth = 800, viewportHeight = 600;
  std::vector<Box*> memoInconsistent;  // the boxes that were left that way in this layout (see Box::memoInconsistent)
  bool firstLayout = false;            // the document had no tree before this one: what is kept for a layout made again is let go of when this one is done
  bool strictMemo = false;             // a box is left as it was only when the way it was laid out last is the way it is asked now
  bool keepScrollbars = false;  // layout is being repeated for container queries: the scrollbars of the pass before stay
  bool truncated = false;  // made for a first look at a page (see SetPreviewBudget): what comes after the first elements is not in it, and it is made again for anything else
  bool firstLetterApplied = false, firstLineApplied = false;  // a ::first-letter or ::first-line was made of something in it: its boxes are not what the elements alone make
  double extraWidth = 0, extraHeight = 0;  // the room the scrollbars of the viewport took of this layout (what the contents that overflow asked for)
  Overflow viewportOverflowX = Overflow::Auto, viewportOverflowY = Overflow::Auto;  // the overflow of the viewport, the root element's or the body's
  bool damaged = false;  // boxes were taken out of it for the tree that replaces it
  uint64_t styleVersion = 0;  // of the styles when it was built (see Graft)
  uint64_t builtFor = 0;  // the versions of the tree and of style it was made from
  std::shared_ptr<void> derivedStyles;  // the copies of styles its builder made (a flex item's display made a block's): the next build finds them by what they were made from
  // What the painter worked out of the boxes (how they look beyond what the layout has), kept for as long as the tree is what it was: the
  // list of what is painted is made again as the page is scrolled, from the same boxes. It is the painter's: it is of its own type.
  std::shared_ptr<void> paintCache;
  uint64_t paintCacheFor = 0;
  std::shared_ptr<void> hitCache;  // the same for asking what is at a point (ElementsAtPoint)
  // How far elements (and the viewport, under the document) are scrolled; carried over when the tree is made again.
  std::unordered_map<const dom::Node*, std::pair<double, double>> scroll;
  std::vector<std::unique_ptr<Box>> detached;  // boxes the tree no longer holds, kept so that pointers stay good
  // What the painter may take over of what it worked out for the tree before: the serial of that tree when this one was made from it in one layout of one pass (a box
  // that layout left as it was is then as it was painted), 0 otherwise. And the boxes whose style, or whose place out of the flow, changed under a box left as it was.
  uint64_t paintFrom = 0;
  std::vector<const Box*> paintTouched;
  // Whether what was worked out of a box for the tree before (paintFrom) is good for this one: layout left it as it was, and nothing under it is in paintTouched.
  // Whether layout left the box as it was in this tree: it, or a box above it that layout left as it was with all under it (a box kept with its layout, the table
  // above a row that was given another color, is not laid out at all, and the boxes under it are not visited: every row of a table of code was worked out again
  // for the painter and the overflow of the page at each change). Not where one on the way up was laid out anew in this tree.
  bool LeftAsItWas(const Box& box) const {
    static const bool selfOnly = std::getenv("SOLAR_KEPT_HIT_SELF") != nullptr;
    const uint32_t here = static_cast<uint32_t>(serial);
    if (selfOnly || box.hitSerial == here) return box.hitSerial == here && box.converted && !box.memoInconsistent;
    if (!box.converted || box.memoInconsistent) return false;
    // (A box laid out anew in a round of this tree, under one that a later round left as it was, is not as it was: laid out anew is looked at first.)
    for (const Box* b = &box; b; b = b->parent) {
      if (b->hitSerial == ~here) return false;
      if (b->hitSerial == here) return b->converted && !b->memoInconsistent;
    }
    return false;
  }
  bool KeptFromBefore(const Box& box) {
    if (!paintFrom || !LeftAsItWas(box)) return false;
    if (!touchedKnown) {
      touchedKnown = true;
      for (const Box* b : paintTouched) {
        for (; b && touched.insert(b).second; b = b->parent) {}
      }
    }
    return !touched.count(&box);
  }
  bool touchedKnown = false;
  std::unordered_set<const Box*> touched;  // the boxes of paintTouched and those they are in
  // The same for what the scrollable overflow and the features of boxes are made of: the boxes of paintTouched but those that were only given other colors (their
  // places, sizes and every other part of their styles are as they were), and those they are in.
  std::vector<const Box*> geometryTouched;
  bool GeometryKeptFromBefore(const Box& box) {
    if (!paintFrom || !LeftAsItWas(box)) return false;
    if (!geometryTouchedKnown) {
      geometryTouchedKnown = true;
      for (const Box* b : geometryTouched) {
        for (; b && geometryTouchedSet.insert(b).second; b = b->parent) {}
      }
    }
    return !geometryTouchedSet.count(&box);
  }
  bool geometryTouchedKnown = false;
  std::unordered_set<const Box*> geometryTouchedSet;
  // What the boxes under a box add to the scrollable overflow of the viewport (see ScrollableOverflow), of this tree and of the one it was made from.
  std::shared_ptr<void> overflowParts, overflowPartsBefore;
  // The scrollable overflow of the viewport, worked out once for the tree.
  bool overflowCached = false;
  dom::Element* overflowFor = nullptr;
  Rect overflowRect;
};

}  // namespace solar::layout
