/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "solar/dom/Node.h"
#include "solar/layout/ThinString.h"

// The computed style of an element as layout reads it: the values parsed out of the text getComputedStyle gives, in the types the
// algorithms want (lengths in px, keywords as enums).
namespace solar::layout {

// The text a length keeps when it is not a number (a calc() with a percentage in it, an anchor() as written): almost no length has one, and a string is thirty-two bytes
// in each of the twenty-six lengths of a style. One pointer, null for no text.
class CalcText {
 public:
  CalcText() = default;
  CalcText(const CalcText& other) : text_(other.text_ ? std::make_unique<std::string>(*other.text_) : nullptr) {}
  CalcText& operator=(const CalcText& other) {
    if (this != &other) text_ = other.text_ ? std::make_unique<std::string>(*other.text_) : nullptr;
    return *this;
  }
  CalcText(CalcText&&) noexcept = default;
  CalcText& operator=(CalcText&&) noexcept = default;
  CalcText& operator=(const std::string& text) {
    if (text.empty()) text_.reset();
    else text_ = std::make_unique<std::string>(text);
    return *this;
  }
  CalcText& operator=(std::string&& text) {
    if (text.empty()) text_.reset();
    else text_ = std::make_unique<std::string>(std::move(text));
    return *this;
  }
  CalcText& operator=(const char* text) { return *this = std::string(text); }
  operator const std::string&() const { return text_ ? *text_ : Empty(); }
  const std::string& str() const { return text_ ? *text_ : Empty(); }
  bool empty() const { return !text_; }
  size_t size() const { return text_ ? text_->size() : 0; }
  char operator[](size_t i) const { return (*text_)[i]; }
  friend bool operator==(const CalcText& a, const CalcText& b) { return a.str() == b.str(); }

 private:
  static const std::string& Empty() {
    static const std::string empty;
    return empty;
  }
  std::unique_ptr<std::string> text_;
};

struct Length {
  enum class Kind : uint8_t { Auto, Px, Percent, Calc, None, MinContent, MaxContent, FitContent, Stretch, Anchor };
  Kind kind = Kind::Auto;
  double value = 0;
  CalcText calc;  // a calc() that has a percentage in it, as written; for Anchor, the value as written (it has an anchor() or an anchor-size() in it)

  Length() = default;
  explicit Length(Kind k, double v = 0) : kind(k), value(v) {}
  static Length Px(double v) { return Length(Kind::Px, v); }
  static Length Percent(double v) { return Length(Kind::Percent, v); }
  bool IsAuto() const { return kind == Kind::Auto; }
  bool IsNone() const { return kind == Kind::None; }
  bool IsAnchor() const { return kind == Kind::Anchor; }
  // Whether the value depends on the containing block (a percentage).
  bool IsPercentage() const { return kind == Kind::Percent || kind == Kind::Calc; }
  bool IsKeyword() const { return kind == Kind::MinContent || kind == Kind::MaxContent || kind == Kind::FitContent; }
  bool IsFixed() const { return kind == Kind::Px; }
  // The length in px for a percentage of `basis`; `fallback` for auto, none and the intrinsic keywords.
  double Resolve(double basis, double fallback = 0) const;
  friend bool operator==(const Length& a, const Length& b) { return a.kind == b.kind && a.value == b.value && a.calc == b.calc; }
};

enum class Display : uint8_t {
  None, Contents, Block, Inline, InlineBlock, ListItem, FlowRoot, InlineFlowRoot, Flex, InlineFlex, Grid, InlineGrid,
  Table, InlineTable, TableRowGroup, TableHeaderGroup, TableFooterGroup, TableRow, TableCell, TableColumn, TableColumnGroup, TableCaption,
  Ruby, RubyText, RubyBase, RubyTextContainer, RubyBaseContainer,
};
enum class Position : uint8_t { Static, Relative, Absolute, Fixed, Sticky };
enum class Float : uint8_t { None, Left, Right, InlineStart, InlineEnd };
enum class Clear : uint8_t { None, Left, Right, Both, InlineStart, InlineEnd };
enum class BoxSizing : uint8_t { ContentBox, BorderBox };
enum class Overflow : uint8_t { Visible, Hidden, Clip, Scroll, Auto };
enum class BorderStyle : uint8_t { None, Hidden, Dotted, Dashed, Solid, Double, Groove, Ridge, Inset, Outset };
enum class TextAlign : uint8_t { Start, End, Left, Right, Center, Justify, MatchParent };
enum class WhiteSpaceCollapse : uint8_t { Collapse, Preserve, PreserveBreaks, PreserveSpaces, BreakSpaces };
enum class VerticalAlign : uint8_t { Baseline, Sub, Super, Top, TextTop, Middle, Bottom, TextBottom, Length };
enum class Direction : uint8_t { Ltr, Rtl };
enum class BreakKind : uint8_t { Auto, Avoid, Column, Always };  // break-before/after/inside: Avoid also stands for avoid-column and avoid-page, Always for page, left, ...
enum class UnicodeBidi : uint8_t { Normal, Embed, Isolate, BidiOverride, IsolateOverride, Plaintext };
enum class WritingMode : uint8_t { HorizontalTb, VerticalRl, VerticalLr, SidewaysRl, SidewaysLr };
enum class TextTransform : uint8_t { None, Capitalize, Uppercase, Lowercase };
enum class Visibility : uint8_t { Visible, Hidden, Collapse };
enum class OverflowWrap : uint8_t { Normal, BreakWord, Anywhere };
enum class WordBreak : uint8_t { Normal, BreakAll, KeepAll, BreakWord };

enum class FlexDirection : uint8_t { Row, RowReverse, Column, ColumnReverse };
enum class FlexWrap : uint8_t { Nowrap, Wrap, WrapReverse };

// A value of the box alignment properties (justify-content, align-items, align-self, align-content, justify-self...).
struct Align {
  enum class Kind : uint8_t {
    Auto, Normal, Stretch, Baseline, LastBaseline, Start, End, FlexStart, FlexEnd, SelfStart, SelfEnd, Center, Left, Right, SpaceBetween, SpaceAround, SpaceEvenly, AnchorCenter,
    PhysLeft, PhysRight, PhysTop, PhysBottom,  // (the alignments a position-area gives: toward a physical edge)
  };
  Kind kind = Kind::Normal;
  bool safe = false;    // `safe`: not past the start edge
  bool unsafe = false;  // `unsafe`
  friend bool operator==(const Align& a, const Align& b) { return a.kind == b.kind && a.safe == b.safe && a.unsafe == b.unsafe; }
};

struct BoxStyle {
  Display display = Display::Inline;
  Position position = Position::Static;
  Float floating = Float::None;
  Clear clear = Clear::None;
  BoxSizing boxSizing = BoxSizing::ContentBox;
  Overflow overflowX = Overflow::Visible, overflowY = Overflow::Visible;
  Visibility visibility = Visibility::Visible;
  Direction direction = Direction::Ltr;
  UnicodeBidi unicodeBidi = UnicodeBidi::Normal;
  WritingMode writingMode = WritingMode::HorizontalTb;

  Length width, height, minWidth, minHeight, maxWidth{Length::Kind::None}, maxHeight{Length::Kind::None};
  Length margin[4];   // top, right, bottom, left
  Length padding[4];
  Length inset[4];    // top, right, bottom, left
  double border[4] = {0, 0, 0, 0};
  BorderStyle borderStyle[4] = {BorderStyle::None, BorderStyle::None, BorderStyle::None, BorderStyle::None};
  double aspectRatio = 0;  // width / height, 0 for auto
  bool aspectRatioAuto = false;

  // Text.
  double fontSize = 16;
  int fontWeight = 400;
  bool italic = false;
  double fontStretch = 100;
  Length lineHeight;       // Auto: normal; Px: a length or number * font size; the number itself in lineHeightNumber if it was one
  double lineHeightNumber = -1;
  VerticalAlign verticalAlign = VerticalAlign::Baseline;
  Length verticalAlignLength;
  TextAlign textAlign = TextAlign::Start;
  TextAlign textAlignLast = TextAlign::Start;
  bool textAlignLastAuto = true;
  Length textIndent;
  bool textIndentHanging = false, textIndentEachLine = false;
  WhiteSpaceCollapse whiteSpaceCollapse = WhiteSpaceCollapse::Collapse;
  bool wrap = true;         // text-wrap-mode: wrap
  double letterSpacing = 0, wordSpacing = 0;
  TextTransform textTransform = TextTransform::None;
  OverflowWrap overflowWrap = OverflowWrap::Normal;
  bool rubyUnder = false;   // ruby-position: under (else over; with alternate, where the first annotation is)
  bool rubyAlternate = false;  // ruby-position: alternate (the annotation containers of a ruby go over and under in turn)
  bool rubyStart = false;   // ruby-align: start (else the annotation and the base are centered in their column)
  int lineBreak = 0;  // line-break: 0 auto/normal, 1 loose, 2 strict, 3 anywhere
  ThinString lang;   // the language of the element (the nearest lang attribute), lowercase
  WordBreak wordBreak = WordBreak::Normal;
  int tabSize = 8;
  ThinString color = "rgb(0, 0, 0)";
  ThinString backgroundColor = "rgba(0, 0, 0, 0)";
  bool backgroundImageNone = true, maskImageNone = true;  // (the painter skips reading the background and mask layers of the many boxes that have none)
  // Whether something may be declared for the corners, the box's shadow or its outline (false: they are their initial values, which the painter need not read).
  bool maybeRadius = false, maybeBoxShadow = false, maybeOutline = false;
  ThinString fontFamily;
  ThinString zIndex = "auto";
  ThinString content = "normal";
  // Containment (css-contain): layout and paint containment make a box its own formatting context; size containment lets its contents count for
  // nothing in the sizes it asks for. content-visibility: hidden skips the contents altogether.
  bool sidewaysText = false;  // text-orientation: sideways (vertical text with the alphabetic baseline; otherwise the central one)
  bool fieldSizingContent = false;  // field-sizing: content (a text control is as large as what is in it)
  bool containLayout = false, containPaint = false, containSizeInline = false, containSizeBlock = false;
  bool sizeContainer = false;  // container-type: size or inline-size: container queries look at its size
  bool sizeContainerBothAxes = false;  // container-type: size (inline-size is asked of in the inline axis only)
  bool skipContents = false;
  bool contentVisibilityAuto = false;
  bool containStyle = false;  // style containment: counters changed inside do not change outside
  Length containIntrinsicWidth, containIntrinsicHeight;  // px, or none (Auto kind with value 0)
  bool containIntrinsicWidthSet = false, containIntrinsicHeightSet = false;
  bool containIntrinsicWidthAuto = false, containIntrinsicHeightAuto = false;  // 'auto': the last size it was rendered at, if it was
  // What makes a box the containing block of the positioned boxes inside it (besides being positioned), and a stacking context.
  bool containsPositioned = false;
  bool stackingContext = false;
  double opacity = 1;
  bool filtered = false;  // `filter` is not none
  ThinString clipPath;   // the computed `clip-path` (empty or none: no clip)
  bool pointerEventsNone = false;

  // Flexible boxes (css-flexbox) and box alignment (css-align).
  FlexDirection flexDirection = FlexDirection::Row;
  FlexWrap flexWrap = FlexWrap::Nowrap;
  double flexGrow = 0, flexShrink = 1;
  Length flexBasis;      // Auto: auto; Px/Percent; Calc; MaxContent for content
  bool flexBasisContent = false;
  int order = 0;
  Align justifyContent, alignItems, alignSelf, alignContent, justifyItems, justifySelf;
  // Anchor positioning (css-anchor-position): the names it takes, the default anchor, the area, the fallbacks, as text.
  std::vector<std::string> anchorNames;
  ThinString positionAnchor = "normal", positionArea = "none", positionTryFallbacks = "none", positionTryOrder = "normal", positionVisibility = "anchor-visible";
  std::vector<std::string> anchorScope;
  // Transforms (css-transforms): the computed values as text.
  ThinString transform = "none", transformOrigin, translate = "none", rotate = "none", scale = "none", perspective = "none", perspectiveOrigin;
  bool preserve3d = false;

  // Counters and lists.
  ThinString counterReset, counterIncrement, counterSet, listStyleType, quotes;
  bool listStyleInside = false;

  // Tables.
  bool tableLayoutFixed = false, borderCollapse = false, captionBottom = false, emptyCellsHide = false;
  double borderSpacingH = 0, borderSpacingV = 0;
  BorderStyle borderStyleRaw[4] = {BorderStyle::None, BorderStyle::None, BorderStyle::None, BorderStyle::None};  // as specified, before the width is zeroed
  double borderWidthRaw[4] = {0, 0, 0, 0};

  // Grid (css-grid): the computed values as text, read where the grid is laid out.
  ThinString gridTemplateColumns, gridTemplateRows, gridTemplateAreas, gridAutoFlow, gridAutoColumns, gridAutoRows;
  // Grid lanes: a grid whose items are packed into the lanes of one axis (display: grid-lanes).
  bool gridLanes = false;
  ThinString gridLanesDirection = "normal", flowTolerance = "normal";
  bool gridLanesDense = false;
  ThinString gridColumnStart, gridColumnEnd, gridRowStart, gridRowEnd;
  Length rowGap, columnGap;  // Auto: normal (0 in flex, the default in grid)
  // Multiple columns (css-multicol) and fragmentation (css-break).
  int columnCount = 0;        // 0: auto
  double columnWidth = -1;    // negative: auto
  bool columnFillAuto = false;
  bool columnSpanAll = false;
  BreakKind breakBefore = BreakKind::Auto, breakAfter = BreakKind::Auto, breakInside = BreakKind::Auto;
  int orphans = 2, widows = 2;
  // Scrollbars (css-scrollbars, css-overflow-4): how thick they are, and whether room is kept for them whether or not they show.
  enum class ScrollbarWidth : uint8_t { Auto, Thin, None } scrollbarWidth = ScrollbarWidth::Auto;
  bool gutterStable = false, gutterBothEdges = false;
  bool IsMulticol() const { return columnCount > 0 || columnWidth >= 0; }

  // For a style in the logical frame of its writing mode (see Logicalize): the style as written, with the physical properties.
  std::shared_ptr<const BoxStyle> physicalStyle;
  const BoxStyle& Physical() const { return physicalStyle ? *physicalStyle : *this; }

  bool IsOutOfFlow() const { return position == Position::Absolute || position == Position::Fixed; }
  bool IsFloating() const { return floating != Float::None; }
  bool IsBlockLevel() const;
  bool CreatesBlockFormattingContext() const;
};

// The name of the first member two styles differ in, or null (made by a script from the members above: src/layout/StyleVerify.cpp).
const char* FirstDifference(const BoxStyle& a, const BoxStyle& b);

// The style of the element (or of a pseudo-element of it).
// `parent` is the style of the element above (as written, in the physical frame): a style is then made of it and what is declared for the element, and not property by property.
std::shared_ptr<const BoxStyle> ReadStyle(Quanta::Context& ctx, dom::Element* element, const std::string& pseudo = "", const BoxStyle* parent = nullptr);

// The writing modes: whether the block axis is horizontal, and the way the lines and blocks run.
inline bool IsVertical(WritingMode m) { return m != WritingMode::HorizontalTb; }
// Which physical side (0 top, 1 right, 2 bottom, 3 left) each logical side (0 block-start, 1 line-right, 2 block-end, 3 line-left) is, in a writing mode.
int PhysicalSideOf(WritingMode mode, int logicalSide);
int LogicalSideOf(WritingMode mode, int physicalSide);

// The style with its physical properties (width, margin-left...) turned into the logical frame of its writing mode, in which x runs
// along the lines, left to right, and y from block-start to block-end: all the layout algorithms are written for that frame. A horizontal
// style comes back as it is.
std::shared_ptr<const BoxStyle> Logicalize(const std::shared_ptr<const BoxStyle>& physical);

// A calc() with percentages, with the percentage of `basis`; nothing if it is not one this can work out.
bool EvaluateCalc(const std::string& text, double basis, double& out);

}  // namespace solar::layout
