/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <climits>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "solar/layout/Layout.h"

namespace solar::layout {

// A float, as its margin box in the coordinates of the block formatting context it is in.
struct FloatRecord {
  Box* box;
  double left, top, right, bottom;
  bool isLeft;
};

// The floats of a block formatting context, in coordinates of the context's root content box.
struct Bfc {
  std::vector<FloatRecord> floats;
  double lowest = 0;  // the largest bottom of any float
  // The part of [left, right] that is free of floats between y and y + height: the line a box can use there.
  void Band(double y, double height, double& left, double& right) const;
  // The y below the lowest float edge above `y` that is still in the way, or y if none.
  double NextEdge(double y, double height) const;
  double ClearY(bool left, bool right) const;
};

struct LayoutContext {
  Quanta::Context& ctx;
  Tree& tree;
  double viewportWidth, viewportHeight;
  // The block formatting context being laid out in, and where the box being laid out is in it.
  Bfc* bfc = nullptr;
  double cbX = 0;     // the containing block's content left edge, in the context's coordinates
  double boxY = 0;    // the border-top edge of the box about to be laid out (an estimate: it is checked afterwards)
  uint64_t floatEvents = 0;  // floats placed or looked at, to tell whether a layout depended on where a box was
  // One-shot overrides for the box laid out next (positioned boxes whose sizes their offsets give).
  double forceWidth = std::numeric_limits<double>::quiet_NaN();   // content width
  double forceHeight = std::numeric_limits<double>::quiet_NaN();  // content height
  double inlineCbHeight = std::numeric_limits<double>::quiet_NaN();  // the height inline-blocks resolve their percentages against
  bool keepOwnFrame = false;  // positioned boxes: left in their own frame, placed by PlaceOne
  // A positioned box with an anchor: where the anchor is, and where its position-area is (both in the page), for the box being placed.
  bool anchorKnown = false, areaKnown = false;
  // While the boxes taken out of the flow are placed (PlacePositioned): the block the one being placed is in, and its border box in the document, found on the way down.
  const Box* placingParent = nullptr;
  Rect placingParentBox;
  double anchorX = 0, anchorY = 0, anchorWidth = 0, anchorHeight = 0, areaX = 0, areaY = 0, areaWidth = 0, areaHeight = 0;
  // The width an auto-width box has to fit in when it is not the containing block's (beside floats).
  double availOverride = std::numeric_limits<double>::quiet_NaN();
  // For the lines of an inline formatting context: where the container's content box is in the block formatting context.
  double containerX = 0, containerY = 0;
};

// Build.cpp: the box tree of the document.
// `previous` is the tree before, whose boxes are taken over where nothing changed; true if some may have been (it is then not whole any more).
bool BuildTree(LayoutContext& lc, dom::Document* document, Tree* previous = nullptr);
std::shared_ptr<const BoxStyle> AnonymousStyle(const BoxStyle& parent, Display display);
// The same, made once for a style and a display and given again to every anonymous box of it (a page has thousands, each a copy of its parent's style).
std::shared_ptr<const BoxStyle> AnonymousStyle(const std::shared_ptr<const BoxStyle>& parent, Display display);

// Block.cpp: block layout.
void LayoutRoot(LayoutContext& lc);
// Lays out a block-level box in a containing block `cbWidth` wide, and `cbHeight` high where that is known (NaN where not).
// With `shrinkToFit` an auto width is the box's contents' preferred width, within what is available (floats, inline-blocks, positioned boxes).
void LayoutBlockLevel(LayoutContext& lc, Box& box, double cbWidth, double cbHeight, bool shrinkToFit = false);
// Adds the scrollbars and gutters a box is known to have (not the ones found by laying it out) to its padding, for the layouts that resolve the edges themselves.
void ReserveScrollbarsFor(Box& box);
// The block children [first, last) of a box laid out one under another in a column, from the origin of a formatting context of their own.
void LayoutBlockFlow(LayoutContext& lc, Box& box, double contentWidth, size_t first, size_t last, double& contentHeight);
// Columns.cpp: a multicol container's contents laid out in columns. Sets the box's content height.
void LayoutMulticol(LayoutContext& lc, Box& container, double contentWidth, double heightBasis, double& contentHeight);
// The intrinsic widths of the box's contents.
void ComputeContentSizes(LayoutContext& lc, Box& box);

// Places a float (a block laid out shrink-to-fit) as high and as far to its side as the floats before it and `minY` allow, in a containing block whose
// content box is [cbLeft, cbLeft + cbWidth] wide in the context. Returns its margin box.
FloatRecord PlaceFloat(LayoutContext& lc, Box& box, double cbLeft, double cbWidth, double minY, double cbHeight = std::numeric_limits<double>::quiet_NaN());
// Out-of-flow positioned boxes, once everything else is where it is.
void PlacePositioned(LayoutContext& lc);

// Flex.cpp: a flex container's items laid out. Sets the box's content height; `heightBasis` is the definite content height, or NaN.
void LayoutFlex(LayoutContext& lc, Box& container, double contentWidth, double heightBasis, double& contentHeight);
void FlexContentSizes(LayoutContext& lc, Box& container, double& minContent, double& maxContent);
inline bool IsFlexDisplay(Display d) { return d == Display::Flex || d == Display::InlineFlex; }

bool GridAreaOf(const Box& grid, const BoxStyle& absStyle, double paddingWidth, double paddingHeight, Rect& out);

// Table.cpp
void LayoutTable(LayoutContext& lc, Box& table, double contentWidth, double heightBasis, double& contentHeight);
void TableContentSizes(LayoutContext& lc, Box& table, double& minContent, double& maxContent);
inline bool IsTableDisplay(Display d) { return d == Display::Table || d == Display::InlineTable; }

// Grid.cpp
void LayoutGrid(LayoutContext& lc, Box& container, double contentWidth, double heightBasis, double& contentHeight);
void GridContentSizes(LayoutContext& lc, Box& container, double& minContent, double& maxContent);
inline bool IsGridDisplay(Display d) { return d == Display::Grid || d == Display::InlineGrid; }

// Inline.cpp: the lines of a block container with inline content, in a content box `width` wide. Sets the box's content height.
double LayoutInlineContent(LayoutContext& lc, Box& container, double width, double& baseline);
double LayoutInlineContentOnce(LayoutContext& lc, Box& container, double width, double& baseline);
// FirstLine.cpp: the ::first-line of the blocks, found when the tree is made, and applied to the first line of a block as it is laid out.
void ApplyFirstLines(LayoutContext& lc, Box& root);
void InlineContentSizes(LayoutContext& lc, Box& container, double& minContent, double& maxContent);
// (The first word, if asked: the width of the piece before the first place a line may end.)
void InlineContentSizesOnce(LayoutContext& lc, Box& container, double& minContent, double& maxContent, double* firstWord);

// Image.cpp: the size an image file says it has (width and height negative where it gives none, the ratio 0 where it has none).
bool ReadImageMetrics(const std::string& data, double& width, double& height, double& ratio);
bool ImageMetricsOf(const std::string& address, const std::string& base, double& width, double& height, double& ratio);

// The content size a replaced box comes to in a containing block of that size (NaN height: not known).
// (`ignoreWidth`: as if the width were auto, which is what the intrinsic keywords of the min and max sizes are about.)
void ReplacedContentSize(const Box& box, double cbWidth, double cbHeight, double& width, double& height, bool ignoreWidth = false);

// Moves what a box holds (children, lines, fragments) down by dy: for aligning it in a space bigger than it.
void ShiftContents(Box& box, double dy);

// CounterStyle.cpp: the counter styles of a document (those the standard defines and its @counter-style rules).
struct CounterStyleDef {
  std::string system = "symbolic";   // cyclic fixed symbolic alphabetic numeric additive extends
  std::string extends;               // for system: extends
  int fixedFirst = 1;
  std::vector<std::string> symbols;
  std::vector<std::pair<int, std::string>> additive;
  std::string negativePrefix = "-", negativeSuffix;
  std::string prefix, suffix = ". ";
  int rangeLo = INT_MIN, rangeHi = INT_MAX;
  bool rangeAuto = true;
  std::vector<std::pair<long long, long long>> ranges;
  int padLength = 0;
  std::string padSymbol;
  std::string fallback = "decimal";
  bool hasSystem = false;
};


class CounterStyles {
 public:
  explicit CounterStyles(dom::Document* document);
  // The representation of a value in a style; unknown styles are decimal.
  std::string Format(const std::string& styleName, long long value) const;
  bool Known(const std::string& name) const;
  std::string Prefix(const std::string& name) const;
  std::string Suffix(const std::string& name) const;

 private:
  const CounterStyleDef* Find(const std::string& name) const;
  bool Represent(const std::string& styleName, long long value, std::string& out, int depth) const;
  std::map<std::string, CounterStyleDef> defs_;
};

// Frame.cpp: writing modes.
bool Orthogonal(WritingMode a, WritingMode b);
void FrameToPhysical(WritingMode mode, double frameWidth, double frameHeight, double x, double y, double w, double h, Rect& out);
void PhysicalToFrame(WritingMode mode, double frameWidth, double frameHeight, const Rect& physical, double& x, double& y, double& w, double& h);
void VectorToPhysical(WritingMode mode, double x, double y, double& px, double& py);
void VectorToFrame(WritingMode mode, double px, double py, double& x, double& y);
Edges EdgesToPhysical(WritingMode mode, const Edges& e);
Edges EdgesToFrame(WritingMode mode, const Edges& e);
// At the end of a box's layout: its size and edges in its parent's frame (own sizes kept in ownWidth and ownHeight).
void AdaptToParentFrame(Box& box);
void ConvertTree(Tree& tree);
void ConvertSubtree(Tree& tree, Box& box);
// Lets go of the inline contents kept for the layouts of this layout (see Box.h).
void ClearPreparedText();
void ConvertPlaced(Box& b, WritingMode frameMode, double fw, double fh, const Rect& rectInFrame);

// Fonts of a box's style.
std::shared_ptr<font::Face> PrimaryFace(LayoutContext& lc, const Box& box);
// Ruby.cpp: a ruby is laid out as columns, each a base with the annotations over it and under it.
void LayoutRuby(LayoutContext& lc, Box& box, double contentWidth, double& contentHeight);
void RubyContentSizes(LayoutContext& lc, Box& box, double& minContent, double& maxContent);
// FirstLetter.cpp: the first letters of the blocks, split off as boxes of their own.
void ApplyFirstLetters(LayoutContext& lc, Box& root);
// Controls.cpp: the natural size of a form control, if the element is one that is replaced by a control.
bool ControlSize(LayoutContext& lc, dom::Element* element, Box& box);

// Style.cpp: a length as the computed value is written.
Length ParseLengthText(const std::string& text);

// Anchor.cpp: anchor positioning (css-anchor-position).
// Whether the style of a positioned box has anything that is known only once its anchors are (anchor(), anchor-size(), an area, anchor-center).
bool NeedsAnchors(const BoxStyle& style);
// Whether the box, or one under it, has an overflow of auto (see Block.cpp).
bool SubtreeHasAutoOverflow(const Box& box);
// Whether a box taken out of the flow is placed from what it is placed by alone (see PlacedMemo).
bool PlacedFromInputsAlone(const Box& box);
struct AnchorResult {
  std::shared_ptr<const BoxStyle> style;  // the style with what depends on the anchors worked out
  bool area = false;                      // a position-area applies: the containing block is the rectangle areaX, areaY, areaWidth, areaHeight (in the page)
  double areaX = 0, areaY = 0, areaWidth = 0, areaHeight = 0;
  bool anchor = false;                    // the default anchor is there: its border box in the page
  double anchorX = 0, anchorY = 0, anchorWidth = 0, anchorHeight = 0;
};
// What a positioned box's anchors make of it, against the containing block (its padding box in the page: x, y, width, height).
// One of the options of position-try-fallbacks: the name of a @position-try rule and the tactics, or a position-area.
struct PositionTryOption {
  std::string rule;
  std::vector<std::string> tactics;
  std::string area;
};
// The options of the style's position-try-fallbacks, in order (none for `none`).
std::vector<PositionTryOption> PositionTryOptions(const BoxStyle& style);
// `option`: the one of the fallbacks the box is tried with, over its own style.
AnchorResult ResolveAnchorStyle(LayoutContext& lc, const Box& element, double cbX, double cbY, double cbWidth, double cbHeight, const PositionTryOption* option = nullptr);

}  // namespace solar::layout
