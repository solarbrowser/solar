/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// A BoxStyle made from the new style engine's computed style: it starts as the initial one with what is inherited from the style above, and only what is declared
// for the element is written into it, each from its typed value. Nothing is asked for by name.
#include "solar/layout/BoxFromStyle.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "solar/css/Logical.h"
#include "solar/layout/Internal.h"
#include "solar/style/Computed.h"

namespace solar::layout {

namespace {

using style::PropertyId;
using style::Value;
using Kind = style::Value::Kind;

const std::string& Word(const Value& value, std::string& room) {
  if (value.kind == Kind::Keyword) return style::KeywordText(value.keyword);
  room = value.Text();
  return room;
}

double NumberOf(const Value& value, double fallback = 0) {
  if (value.kind == Kind::Number || value.kind == Kind::Dimension || value.kind == Kind::Percentage) return value.number;
  const std::string text = value.Text();
  char* end = nullptr;
  const double v = std::strtod(text.c_str(), &end);
  return end == text.c_str() ? fallback : v;
}

Length LengthOf(const Value& value) {
  if (value.kind == Kind::Dimension && value.unit == style::Unit::Px) return Length::Px(value.number);
  if (value.kind == Kind::Percentage) return Length::Percent(value.number);
  std::string room;
  return ParseLengthText(Word(value, room));
}

template <typename T>
T Pick(const std::string& text, std::initializer_list<std::pair<const char*, T>> table, T fallback) {
  for (const auto& [name, value] : table) {
    if (text == name) return value;
  }
  return fallback;
}

// What more than one property says together, put into the style when all of them are written.
struct Together {
  std::string contain, containerType = "normal", willChange, contentVisibility;
  bool transform = false, perspective = false, filter = false, backdrop = false, translate = false, rotate = false, scale = false;
  bool isolate = false, blend = false, clip = false, mask = false;
};

using Apply = void (*)(BoxStyle&, const Value&, Together&);

bool Something(const std::string& value) { return !value.empty() && value != "none"; }

std::string Trimmed(const std::string& text) {
  const size_t b = text.find_first_not_of(" \t\n");
  return b == std::string::npos ? std::string() : text.substr(b, text.find_last_not_of(" \t\n") - b + 1);
}

Align AlignOf(const Value& value) {
  std::string room;
  std::string v = Word(value, room);
  Align a;
  if (v.rfind("safe ", 0) == 0) {
    a.safe = true;
    v = v.substr(5);
  } else if (v.rfind("unsafe ", 0) == 0) {
    a.unsafe = true;
    v = v.substr(7);
  }
  if (v.rfind("first ", 0) == 0) v = v.substr(6);
  a.kind = Pick<Align::Kind>(v, {{"auto", Align::Kind::Auto}, {"normal", Align::Kind::Normal}, {"stretch", Align::Kind::Stretch}, {"baseline", Align::Kind::Baseline},
                                 {"last baseline", Align::Kind::LastBaseline}, {"start", Align::Kind::Start}, {"end", Align::Kind::End}, {"flex-start", Align::Kind::FlexStart},
                                 {"flex-end", Align::Kind::FlexEnd}, {"self-start", Align::Kind::SelfStart}, {"self-end", Align::Kind::SelfEnd}, {"center", Align::Kind::Center},
                                 {"left", Align::Kind::Left}, {"right", Align::Kind::Right}, {"space-between", Align::Kind::SpaceBetween}, {"space-around", Align::Kind::SpaceAround},
                                 {"space-evenly", Align::Kind::SpaceEvenly}, {"anchor-center", Align::Kind::AnchorCenter}}, Align::Kind::Normal);
  return a;
}

TextAlign TextAlignOf(const std::string& v) {
  return Pick<TextAlign>(v, {{"end", TextAlign::End}, {"left", TextAlign::Left}, {"right", TextAlign::Right}, {"center", TextAlign::Center}, {"justify", TextAlign::Justify},
                             {"match-parent", TextAlign::MatchParent}, {"-webkit-left", TextAlign::Left}, {"-webkit-right", TextAlign::Right}, {"-webkit-center", TextAlign::Center}},
                         TextAlign::Start);
}

BorderStyle BorderStyleOf(const std::string& v) {
  return Pick<BorderStyle>(v, {{"hidden", BorderStyle::Hidden}, {"dotted", BorderStyle::Dotted}, {"dashed", BorderStyle::Dashed}, {"solid", BorderStyle::Solid},
                               {"double", BorderStyle::Double}, {"groove", BorderStyle::Groove}, {"ridge", BorderStyle::Ridge}, {"inset", BorderStyle::Inset}, {"outset", BorderStyle::Outset}},
                           BorderStyle::None);
}

Overflow OverflowOf(const std::string& v) {
  return Pick<Overflow>(v, {{"hidden", Overflow::Hidden}, {"clip", Overflow::Clip}, {"scroll", Overflow::Scroll}, {"auto", Overflow::Auto}}, Overflow::Visible);
}

BreakKind BreakOf(const std::string& v) {
  if (v == "avoid" || v == "avoid-column" || v == "avoid-page") return BreakKind::Avoid;
  if (v == "column") return BreakKind::Column;
  if (v == "page" || v == "left" || v == "right" || v == "recto" || v == "verso" || v == "region" || v == "always") return BreakKind::Always;
  return BreakKind::Auto;
}

void Names(const std::string& list, std::vector<std::string>& out) {
  out.clear();
  if (list.empty() || list == "none") return;
  for (size_t start = 0; start <= list.size();) {
    const size_t comma = std::min(list.find(',', start), list.size());
    const std::string one = list.substr(start, comma - start);
    const size_t b = one.find_first_not_of(' '), e = one.find_last_not_of(' ');
    if (b != std::string::npos) out.push_back(one.substr(b, e - b + 1));
    start = comma + 1;
  }
}

void Intrinsic(const Value& value, Length& length, bool& set, bool& automatic) {
  std::string v = value.Text();
  if (v.rfind("auto", 0) == 0) automatic = true;
  if (v.rfind("auto ", 0) == 0) v = v.substr(5);
  if (v == "none" || v.empty()) return;
  length = ParseLengthText(v);
  set = length.kind == Length::Kind::Px;
}

// For each property that writes a field, how: found once by number.
const std::vector<Apply>& Appliers() {
  static const std::vector<Apply> table = [] {
    std::vector<Apply> out(css::kPropertyDefinitionCount, nullptr);
    const auto at = [&](const char* name, Apply apply) { out[style::PropertyIdOf(name)] = apply; };
#define FIELD(name, body) at(name, [](BoxStyle& s, const Value& v, Together& t) { std::string room; (void)s; (void)v; (void)t; (void)room; body; })
#define TEXT(name, field) FIELD(name, s.field = v.Text())
#define LENGTH(name, field) FIELD(name, s.field = LengthOf(v))
#define SIDES(prefix, suffix, field, expression)                                     \
  FIELD(prefix "top" suffix, s.field[0] = expression); FIELD(prefix "right" suffix, s.field[1] = expression); \
  FIELD(prefix "bottom" suffix, s.field[2] = expression); FIELD(prefix "left" suffix, s.field[3] = expression)
    FIELD("display", const std::string& d = Word(v, room); s.display = Pick<Display>(d, {
        {"none", Display::None}, {"contents", Display::Contents}, {"block", Display::Block}, {"flow-root", Display::FlowRoot}, {"inline", Display::Inline},
        {"inline-block", Display::InlineBlock}, {"inline flow-root", Display::InlineBlock}, {"list-item", Display::ListItem}, {"flex", Display::Flex},
        {"inline-flex", Display::InlineFlex}, {"grid", Display::Grid}, {"inline-grid", Display::InlineGrid}, {"grid-lanes", Display::Grid}, {"inline-grid-lanes", Display::InlineGrid}, {"table", Display::Table},
        {"inline-table", Display::InlineTable}, {"table-row-group", Display::TableRowGroup}, {"table-header-group", Display::TableHeaderGroup},
        {"table-footer-group", Display::TableFooterGroup}, {"table-row", Display::TableRow}, {"table-cell", Display::TableCell},
        {"table-column", Display::TableColumn}, {"table-column-group", Display::TableColumnGroup}, {"table-caption", Display::TableCaption},
        {"ruby", Display::Ruby}, {"ruby-text", Display::RubyText}, {"ruby-base", Display::RubyBase}, {"ruby-text-container", Display::RubyTextContainer},
        {"ruby-base-container", Display::RubyBaseContainer}, {"block flow", Display::Block}, {"inline flow", Display::Inline}, {"block flow-root", Display::FlowRoot},
        {"block flex", Display::Flex}, {"inline flex", Display::InlineFlex}, {"block grid", Display::Grid}, {"inline grid", Display::InlineGrid},
        {"block table", Display::Table}, {"inline table", Display::InlineTable}, {"list-item block flow", Display::ListItem}, {"block flow list-item", Display::ListItem}}, Display::Inline);
      s.gridLanes = d == "grid-lanes" || d == "inline-grid-lanes" || d == "block grid-lanes" || d == "inline grid-lanes");
    FIELD("position", s.position = Pick<Position>(Word(v, room), {{"relative", Position::Relative}, {"absolute", Position::Absolute}, {"fixed", Position::Fixed}, {"sticky", Position::Sticky}, {"-webkit-sticky", Position::Sticky}}, Position::Static));
    FIELD("float", s.floating = Pick<Float>(Word(v, room), {{"left", Float::Left}, {"right", Float::Right}, {"inline-start", Float::InlineStart}, {"inline-end", Float::InlineEnd}}, Float::None));
    FIELD("clear", s.clear = Pick<Clear>(Word(v, room), {{"left", Clear::Left}, {"right", Clear::Right}, {"both", Clear::Both}, {"inline-start", Clear::InlineStart}, {"inline-end", Clear::InlineEnd}}, Clear::None));
    FIELD("box-sizing", s.boxSizing = Word(v, room) == "border-box" ? BoxSizing::BorderBox : BoxSizing::ContentBox);
    FIELD("overflow-x", s.overflowX = OverflowOf(Word(v, room)));
    FIELD("overflow-y", s.overflowY = OverflowOf(Word(v, room)));
    FIELD("visibility", s.visibility = Pick<Visibility>(Word(v, room), {{"hidden", Visibility::Hidden}, {"collapse", Visibility::Collapse}}, Visibility::Visible));
    FIELD("direction", s.direction = Word(v, room) == "rtl" ? Direction::Rtl : Direction::Ltr);
    FIELD("unicode-bidi", const std::string& b = Word(v, room);
          s.unicodeBidi = b == "embed" ? UnicodeBidi::Embed : b == "isolate" ? UnicodeBidi::Isolate : b == "bidi-override" ? UnicodeBidi::BidiOverride :
                          b == "isolate-override" ? UnicodeBidi::IsolateOverride : b == "plaintext" ? UnicodeBidi::Plaintext : UnicodeBidi::Normal);
    FIELD("text-orientation", s.sidewaysText = Word(v, room) == "sideways");
    FIELD("writing-mode", s.writingMode = Pick<WritingMode>(Word(v, room), {{"vertical-rl", WritingMode::VerticalRl}, {"vertical-lr", WritingMode::VerticalLr}, {"sideways-rl", WritingMode::SidewaysRl}, {"sideways-lr", WritingMode::SidewaysLr}}, WritingMode::HorizontalTb));
    LENGTH("width", width); LENGTH("height", height); LENGTH("min-width", minWidth); LENGTH("min-height", minHeight); LENGTH("max-width", maxWidth); LENGTH("max-height", maxHeight);
    SIDES("margin-", "", margin, LengthOf(v));
    SIDES("padding-", "", padding, LengthOf(v));
    FIELD("top", s.inset[0] = LengthOf(v)); FIELD("right", s.inset[1] = LengthOf(v)); FIELD("bottom", s.inset[2] = LengthOf(v)); FIELD("left", s.inset[3] = LengthOf(v));
    SIDES("border-", "-style", borderStyle, BorderStyleOf(Word(v, room)));
    SIDES("border-", "-width", border, NumberOf(v));
    FIELD("aspect-ratio", const std::string ratio = v.Text(); if (ratio != "auto" && !ratio.empty()) {
      const size_t slash = ratio.find('/');
      const double w = std::strtod(ratio.substr(ratio.starts_with("auto ") ? 5 : 0, slash).c_str(), nullptr);
      const double h = slash == std::string::npos ? 1 : std::strtod(ratio.substr(slash + 1).c_str(), nullptr);
      if (w > 0 && h > 0) s.aspectRatio = w / h;
      s.aspectRatioAuto = ratio.starts_with("auto");
    });
    FIELD("anchor-name", Names(v.Text(), s.anchorNames));
    FIELD("anchor-scope", Names(v.Text(), s.anchorScope));
    TEXT("position-anchor", positionAnchor); TEXT("position-area", positionArea); TEXT("position-try-fallbacks", positionTryFallbacks);
    TEXT("position-try-order", positionTryOrder); TEXT("position-visibility", positionVisibility);

    FIELD("flex-direction", const std::string& d = Word(v, room);
          s.flexDirection = d == "row-reverse" ? FlexDirection::RowReverse : d == "column" ? FlexDirection::Column : d == "column-reverse" ? FlexDirection::ColumnReverse : FlexDirection::Row);
    FIELD("flex-wrap", const std::string& w = Word(v, room); s.flexWrap = w == "wrap" ? FlexWrap::Wrap : w == "wrap-reverse" ? FlexWrap::WrapReverse : FlexWrap::Nowrap);
    FIELD("flex-grow", s.flexGrow = NumberOf(v)); FIELD("flex-shrink", s.flexShrink = NumberOf(v, 1));
    FIELD("flex-basis", if (Word(v, room) == "content") s.flexBasisContent = true; else s.flexBasis = LengthOf(v));
    FIELD("order", s.order = static_cast<int>(NumberOf(v)));
    FIELD("justify-content", s.justifyContent = AlignOf(v)); FIELD("align-items", s.alignItems = AlignOf(v)); FIELD("align-self", s.alignSelf = AlignOf(v));
    FIELD("align-content", s.alignContent = AlignOf(v)); FIELD("justify-items", s.justifyItems = AlignOf(v)); FIELD("justify-self", s.justifySelf = AlignOf(v));
    FIELD("row-gap", s.rowGap = Word(v, room) == "normal" ? Length() : LengthOf(v));
    FIELD("column-gap", s.columnGap = Word(v, room) == "normal" ? Length() : LengthOf(v));

    FIELD("transform", s.transform = v.Text(); t.transform = Something(s.transform));
    TEXT("transform-origin", transformOrigin);
    FIELD("translate", s.translate = v.Text(); t.translate = Something(s.translate));
    FIELD("rotate", s.rotate = v.Text(); t.rotate = Something(s.rotate));
    FIELD("scale", s.scale = v.Text(); t.scale = Something(s.scale));
    FIELD("perspective", s.perspective = v.Text(); t.perspective = Something(s.perspective));
    TEXT("perspective-origin", perspectiveOrigin);
    FIELD("transform-style", s.preserve3d = Word(v, room) == "preserve-3d");
    TEXT("counter-reset", counterReset); TEXT("counter-increment", counterIncrement); TEXT("counter-set", counterSet);
    TEXT("list-style-type", listStyleType);
    FIELD("list-style-position", s.listStyleInside = Word(v, room) == "inside");
    TEXT("quotes", quotes);
    FIELD("table-layout", s.tableLayoutFixed = Word(v, room) == "fixed");
    FIELD("border-collapse", s.borderCollapse = Word(v, room) == "collapse");
    FIELD("caption-side", s.captionBottom = Word(v, room) == "bottom");
    FIELD("empty-cells", s.emptyCellsHide = Word(v, room) == "hide");
    FIELD("border-spacing", const std::string spacing = v.Text(); const size_t space = spacing.find(' ');
          s.borderSpacingH = std::strtod(spacing.c_str(), nullptr); s.borderSpacingV = space == std::string::npos ? s.borderSpacingH : std::strtod(spacing.c_str() + space + 1, nullptr));
    TEXT("grid-template-columns", gridTemplateColumns); TEXT("grid-template-rows", gridTemplateRows); TEXT("grid-template-areas", gridTemplateAreas); TEXT("grid-auto-flow", gridAutoFlow);
    TEXT("grid-auto-columns", gridAutoColumns); TEXT("grid-auto-rows", gridAutoRows); TEXT("grid-column-start", gridColumnStart); TEXT("grid-column-end", gridColumnEnd);
    TEXT("grid-row-start", gridRowStart); TEXT("grid-row-end", gridRowEnd); TEXT("grid-lanes-direction", gridLanesDirection); TEXT("flow-tolerance", flowTolerance);
    FIELD("grid-lanes-pack", s.gridLanesDense = Word(v, room) == "dense");
    FIELD("column-count", const std::string& c = Word(v, room); s.columnCount = c == "auto" ? 0 : std::max(0, static_cast<int>(NumberOf(v))));
    FIELD("column-width", s.columnWidth = Word(v, room) == "auto" ? -1 : NumberOf(v, -1));
    FIELD("column-fill", s.columnFillAuto = Word(v, room) == "auto");
    FIELD("column-span", s.columnSpanAll = Word(v, room) == "all");
    FIELD("scrollbar-width", const std::string& w = Word(v, room); s.scrollbarWidth = w == "thin" ? BoxStyle::ScrollbarWidth::Thin : w == "none" ? BoxStyle::ScrollbarWidth::None : BoxStyle::ScrollbarWidth::Auto);
    FIELD("scrollbar-gutter", const std::string g = v.Text(); s.gutterStable = g.find("stable") != std::string::npos; s.gutterBothEdges = g.find("both-edges") != std::string::npos);
    FIELD("break-before", s.breakBefore = BreakOf(Word(v, room))); FIELD("break-after", s.breakAfter = BreakOf(Word(v, room))); FIELD("break-inside", s.breakInside = BreakOf(Word(v, room)));
    FIELD("orphans", s.orphans = std::max(1, static_cast<int>(NumberOf(v, 2))));
    FIELD("widows", s.widows = std::max(1, static_cast<int>(NumberOf(v, 2))));

    FIELD("font-weight", s.fontWeight = static_cast<int>(NumberOf(v, 400)));
    FIELD("font-style", s.italic = Word(v, room) != "normal");
    FIELD("font-width", s.fontStretch = NumberOf(v, 100));
    FIELD("vertical-align", const std::string& va = Word(v, room);
          s.verticalAlign = Pick<VerticalAlign>(va, {{"baseline", VerticalAlign::Baseline}, {"sub", VerticalAlign::Sub}, {"super", VerticalAlign::Super}, {"top", VerticalAlign::Top}, {"text-top", VerticalAlign::TextTop}, {"middle", VerticalAlign::Middle}, {"bottom", VerticalAlign::Bottom}, {"text-bottom", VerticalAlign::TextBottom}}, VerticalAlign::Length);
          if (s.verticalAlign == VerticalAlign::Length) s.verticalAlignLength = LengthOf(v));
    FIELD("text-align", s.textAlign = TextAlignOf(Word(v, room)));
    FIELD("text-align-last", const std::string& last = Word(v, room); s.textAlignLastAuto = last == "auto" || last.empty(); s.textAlignLast = TextAlignOf(last));
    FIELD("text-indent", const std::string indent = v.Text(); s.textIndentHanging = indent.find("hanging") != std::string::npos; s.textIndentEachLine = indent.find("each-line") != std::string::npos;
          s.textIndent = ParseLengthText(indent.substr(0, indent.find(' '))); if (s.textIndent.IsAuto()) s.textIndent = Length::Px(0));
    FIELD("white-space-collapse", s.whiteSpaceCollapse = Pick<WhiteSpaceCollapse>(Word(v, room), {{"preserve", WhiteSpaceCollapse::Preserve}, {"preserve-breaks", WhiteSpaceCollapse::PreserveBreaks}, {"preserve-spaces", WhiteSpaceCollapse::PreserveSpaces}, {"break-spaces", WhiteSpaceCollapse::BreakSpaces}}, WhiteSpaceCollapse::Collapse));
    FIELD("text-wrap-mode", s.wrap = Word(v, room) != "nowrap");
    FIELD("letter-spacing", s.letterSpacing = Word(v, room) == "normal" ? 0 : NumberOf(v));
    FIELD("word-spacing", s.wordSpacing = Word(v, room) == "normal" ? 0 : NumberOf(v));
    FIELD("text-transform", s.textTransform = Pick<TextTransform>(Word(v, room), {{"capitalize", TextTransform::Capitalize}, {"uppercase", TextTransform::Uppercase}, {"lowercase", TextTransform::Lowercase}}, TextTransform::None));
    FIELD("ruby-position", const std::string r = v.Text(); s.rubyUnder = r.find("under") != std::string::npos; s.rubyAlternate = r.find("alternate") != std::string::npos);
    FIELD("ruby-align", s.rubyStart = Word(v, room) == "start");
    FIELD("overflow-wrap", s.overflowWrap = Pick<OverflowWrap>(Word(v, room), {{"break-word", OverflowWrap::BreakWord}, {"anywhere", OverflowWrap::Anywhere}}, OverflowWrap::Normal));
    FIELD("word-break", s.wordBreak = Pick<WordBreak>(Word(v, room), {{"break-all", WordBreak::BreakAll}, {"keep-all", WordBreak::KeepAll}, {"break-word", WordBreak::BreakWord}}, WordBreak::Normal));
    FIELD("tab-size", s.tabSize = static_cast<int>(NumberOf(v, 8)));
    FIELD("line-break", const std::string& l = Word(v, room); s.lineBreak = l == "loose" ? 1 : l == "strict" ? 2 : l == "anywhere" ? 3 : 0);
    FIELD("background-image", s.backgroundImageNone = !Something(Trimmed(v.Text())));
    FIELD("mask-image", s.maskImageNone = !Something(Trimmed(v.Text())));
    FIELD("border-top-left-radius", s.maybeRadius = true); FIELD("border-top-right-radius", s.maybeRadius = true);
    FIELD("border-bottom-right-radius", s.maybeRadius = true); FIELD("border-bottom-left-radius", s.maybeRadius = true);
    FIELD("box-shadow", s.maybeBoxShadow = true);
    FIELD("outline-style", s.maybeOutline = true);
    TEXT("color", color); TEXT("background-color", backgroundColor); TEXT("font-family", fontFamily); TEXT("z-index", zIndex); TEXT("content", content);
    FIELD("field-sizing", s.fieldSizingContent = Word(v, room) == "content");
    FIELD("pointer-events", s.pointerEventsNone = Word(v, room) == "none");
    FIELD("opacity", s.opacity = NumberOf(v, 1));
    FIELD("filter", t.filter = Something(v.Text()); s.filtered = t.filter);
    FIELD("backdrop-filter", t.backdrop = Something(v.Text()));
    FIELD("isolation", t.isolate = Word(v, room) == "isolate");
    FIELD("mix-blend-mode", t.blend = Word(v, room) != "normal");
    FIELD("clip-path", s.clipPath = v.Text(); t.clip = Something(s.clipPath));
    FIELD("mask-image", t.mask = Something(v.Text()));
    FIELD("contain", t.contain = v.Text());
    FIELD("container-type", t.containerType = v.Text());
    FIELD("will-change", t.willChange = v.Text());
    FIELD("content-visibility", t.contentVisibility = v.Text());
    FIELD("contain-intrinsic-width", Intrinsic(v, s.containIntrinsicWidth, s.containIntrinsicWidthSet, s.containIntrinsicWidthAuto));
    FIELD("contain-intrinsic-height", Intrinsic(v, s.containIntrinsicHeight, s.containIntrinsicHeightSet, s.containIntrinsicHeightAuto));
#undef SIDES
#undef LENGTH
#undef TEXT
#undef FIELD
    return out;
  }();
  return table;
}

// The style an element with nothing declared and nothing above has.
const BoxStyle& Initial() {
  static const BoxStyle initial = [] {
    BoxStyle s;
    s.alignSelf.kind = s.justifySelf.kind = Align::Kind::Auto;
    s.transformOrigin = s.perspectiveOrigin = "50% 50%";
    s.counterReset = s.counterIncrement = s.counterSet = "none";
    s.gridTemplateColumns = s.gridTemplateRows = s.gridTemplateAreas = "none";
    s.gridAutoFlow = "row";
    s.gridAutoColumns = s.gridAutoRows = s.gridColumnStart = s.gridColumnEnd = s.gridRowStart = s.gridRowEnd = "auto";
    for (Length& margin : s.margin) margin = Length::Px(0);
    for (Length& padding : s.padding) padding = Length::Px(0);
    s.textIndent = Length::Px(0);
    s.listStyleType = "disc";
    s.rubyAlternate = true;
    s.quotes = "auto";
    s.fontFamily = "serif";
    return s;
  }();
  return initial;
}

void Inherit(BoxStyle& s, const BoxStyle& up) {
  s.visibility = up.visibility;
  s.direction = up.direction;
  s.sidewaysText = up.sidewaysText;
  s.writingMode = up.writingMode;
  s.listStyleType = up.listStyleType;
  s.listStyleInside = up.listStyleInside;
  s.quotes = up.quotes;
  s.borderCollapse = up.borderCollapse;
  s.captionBottom = up.captionBottom;
  s.emptyCellsHide = up.emptyCellsHide;
  s.borderSpacingH = up.borderSpacingH;
  s.borderSpacingV = up.borderSpacingV;
  s.orphans = up.orphans;
  s.widows = up.widows;
  s.fontSize = up.fontSize;
  s.fontWeight = up.fontWeight;
  s.italic = up.italic;
  s.fontStretch = up.fontStretch;
  s.lineHeight = up.lineHeight;
  s.lineHeightNumber = up.lineHeightNumber;
  s.textAlign = up.textAlign;
  s.textAlignLast = up.textAlignLast;
  s.textAlignLastAuto = up.textAlignLastAuto;
  s.textIndent = up.textIndent;
  s.textIndentHanging = up.textIndentHanging;
  s.textIndentEachLine = up.textIndentEachLine;
  s.whiteSpaceCollapse = up.whiteSpaceCollapse;
  s.wrap = up.wrap;
  s.letterSpacing = up.letterSpacing;
  s.wordSpacing = up.wordSpacing;
  s.textTransform = up.textTransform;
  s.rubyUnder = up.rubyUnder;
  s.rubyAlternate = up.rubyAlternate;
  s.rubyStart = up.rubyStart;
  s.overflowWrap = up.overflowWrap;
  s.wordBreak = up.wordBreak;
  s.tabSize = up.tabSize;
  s.lineBreak = up.lineBreak;
  s.lang = up.lang;
  s.color = up.color;
  s.fontFamily = up.fontFamily;
  s.pointerEventsNone = up.pointerEventsNone;
}

void Finish(BoxStyle& s, const Together& t) {
  const auto has = [&](const char* word) { return (" " + t.contain + " ").find(std::string(" ") + word + " ") != std::string::npos; };
  if (!t.contain.empty() || t.containerType != "normal") {
    const bool strict = has("strict"), content = has("content");
    s.containStyle = strict || content || has("style");
    s.containLayout = strict || content || has("layout");
    s.containPaint = strict || content || has("paint");
    s.containSizeInline = strict || has("size") || has("inline-size");
    s.containSizeBlock = strict || has("size");
    s.sizeContainer = t.containerType.find("size") != std::string::npos;
    s.sizeContainerBothAxes = s.sizeContainer && t.containerType.find("inline-size") == std::string::npos;
    if (t.containerType == "size") {
      s.containLayout = s.containStyle = s.containSizeInline = s.containSizeBlock = true;
    } else if (t.containerType == "inline-size") {
      s.containLayout = s.containStyle = s.containSizeInline = true;
    }
  }
  const bool willTransform = t.willChange.find("transform") != std::string::npos || t.willChange.find("perspective") != std::string::npos || t.willChange.find("filter") != std::string::npos;
  s.containsPositioned = t.transform || t.perspective || t.filter || t.backdrop || t.translate || t.rotate || t.scale || willTransform || s.containLayout || s.containPaint;
  s.stackingContext = (s.position != Position::Static && s.zIndex != "auto") || s.position == Position::Fixed || s.position == Position::Sticky || s.opacity < 1 || s.containsPositioned ||
                      t.isolate || t.blend || t.clip || t.mask || t.willChange.find("opacity") != std::string::npos;
  if (t.contentVisibility == "hidden") {
    s.containLayout = s.containPaint = s.containSizeInline = s.containSizeBlock = true;
    s.containStyle = s.containsPositioned = s.stackingContext = s.skipContents = true;
  } else if (t.contentVisibility == "auto") {
    s.containLayout = s.containPaint = s.containStyle = true;
    s.containsPositioned = s.stackingContext = s.contentVisibilityAuto = true;
  }
}

}  // namespace

std::shared_ptr<const BoxStyle> BoxFromStyle(const style::ComputedStyle& computed, const dom::Element* element, const BoxStyle* above) {
  // (What is inherited is taken from the style above: without one, only the root, which has nothing above, can be made.)
  if (!above && computed.Parent()) return nullptr;
  auto made = std::make_shared<BoxStyle>(Initial());
  BoxStyle& s = *made;
  if (above) Inherit(s, *above);
  if (const dom::Attr* lang = element->FindAttribute("", "lang") ? element->FindAttribute("", "lang") : element->FindAttribute("http://www.w3.org/XML/1998/namespace", "lang")) {
    s.lang = lang->Value();
    { std::string low = s.lang; for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); s.lang = std::move(low); }
  }
  const std::vector<Apply>& apply = Appliers();
  static const PropertyId fontSize = style::PropertyIdOf("font-size"), lineHeight = style::PropertyIdOf("line-height");
  // (The size of the font first: what is of it stands on it. At the root nothing is inherited, and what is not declared is asked for.)
  const std::optional<Value> size = computed.Get(fontSize);
  if (!size) return nullptr;
  s.fontSize = NumberOf(*size, 16);
  Together together;
  bool declaredLine = false;
  // What is declared, and what animations give besides.
  std::vector<PropertyId> written;
  written.reserve(computed.Winners().size() + computed.FromAnimations().size());
  for (const style::Won& won : computed.Winners()) written.push_back(won.property);
  for (const style::Animated& animated : computed.FromAnimations()) written.push_back(animated.property);
  for (PropertyId property : written) {
    if (css::IsLogicalProperty(style::Definition(property).name)) {
      const std::optional<Value> mode = computed.Get(style::PropertyIdOf("writing-mode")), direction = computed.Get(style::PropertyIdOf("direction"));
      if (!mode || !direction) return nullptr;
      property = style::PropertyIdOf(css::PhysicalOf(style::Definition(property).name, {mode->Text(), direction->Text()}));
      if (property == style::kNoProperty) continue;
    }
    if (property == lineHeight) {
      declaredLine = true;
      continue;
    }
    const Apply write = apply[property];
    if (!write) continue;
    const std::optional<Value> value = computed.Get(property);
    if (!value) return nullptr;  // (not worked out by the engine yet: the style is read the other way)
    write(s, *value, together);
  }
  if (declaredLine) {
    const std::optional<Value> value = computed.Get(lineHeight);
    if (!value) return nullptr;
    const std::string text = value->Text();
    s.lineHeightNumber = -1;
    if (text == "normal" || text.empty()) {
      s.lineHeight = Length();
    } else if (text.find("px") != std::string::npos || text.find('%') != std::string::npos) {
      s.lineHeight = ParseLengthText(text);
      if (s.lineHeight.kind == Length::Kind::Percent) s.lineHeight = Length::Px(s.fontSize * s.lineHeight.value / 100);
    } else {
      s.lineHeightNumber = NumberOf(*value, -1);
      s.lineHeight = s.lineHeightNumber >= 0 ? Length::Px(s.fontSize * s.lineHeightNumber) : Length();
    }
  } else if (s.lineHeightNumber >= 0) {
    s.lineHeight = Length::Px(s.fontSize * s.lineHeightNumber);
  }
  for (int i = 0; i < 4; ++i) {
    // (A width with no style is none; as written it is kept for the tables.)
    s.borderStyleRaw[i] = s.borderStyle[i];
    s.borderWidthRaw[i] = s.border[i];
    if (s.borderStyle[i] == BorderStyle::None || s.borderStyle[i] == BorderStyle::Hidden) s.border[i] = 0;
  }
  Finish(s, together);
  return made;
}

}  // namespace solar::layout
