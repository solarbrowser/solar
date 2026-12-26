/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/layout/Style.h"
#include "solar/layout/BoxFromStyle.h"
#include "solar/style/Computed.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

#include "solar/css/Calc.h"
#include "solar/css/Style.h"
#include "solar/css/Syntax.h"

namespace solar::layout {

namespace {

using solar::css::ComponentValue;
using solar::css::ComponentValues;

double Number(const std::string& text, double fallback = 0) {
  char* end = nullptr;
  const double v = std::strtod(text.c_str(), &end);
  return end == text.c_str() ? fallback : v;
}

// ---- calc() with percentages ----

struct Calc {
  double px = 0, percent = 0;  // a sum of both
  bool number = false;         // a plain number (no unit)
  bool ok = true;
};

Calc Evaluate(const ComponentValues& values, double basis);

Calc Term(const ComponentValue& v, double basis) {
  Calc c;
  using Type = solar::css::Token::Type;
  if (v.kind == ComponentValue::Kind::Token) {
    const solar::css::Token& t = v.token;
    if (t.type == Type::Percentage) {
      c.percent = t.number;
    } else if (t.type == Type::Dimension) {
      const std::optional<solar::css::MathValue> m = solar::css::EvaluateNumeric(v);
      if (!m) c.ok = false;
      else c.px = m->value;
    } else if (t.type == Type::Number) {
      c.px = t.number;
      c.number = true;
    } else {
      c.ok = false;
    }
    return c;
  }
  if (v.kind == ComponentValue::Kind::Block) return Evaluate(v.children, basis);
  if (v.kind == ComponentValue::Kind::Function) {
    std::string name = v.name;
    for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    // Arguments apart at commas.
    std::vector<Calc> args;
    ComponentValues current;
    const auto flush = [&] {
      args.push_back(Evaluate(current, basis));
      current.clear();
    };
    for (const ComponentValue& child : v.children) {
      if (child.IsToken(Type::Comma)) flush();
      else current.push_back(child);
    }
    flush();
    for (const Calc& a : args) if (!a.ok) { c.ok = false; return c; }
    const auto resolved = [&](const Calc& a) { return a.px + a.percent * basis / 100; };
    if (name == "calc" || name == "-webkit-calc") return args[0];
    if (name == "min" || name == "max") {
      double best = resolved(args[0]);
      for (const Calc& a : args) best = name == "min" ? std::min(best, resolved(a)) : std::max(best, resolved(a));
      c.px = best;
      return c;
    }
    if (name == "clamp" && args.size() == 3) {
      c.px = std::max(resolved(args[0]), std::min(resolved(args[1]), resolved(args[2])));
      return c;
    }
    c.ok = false;
    return c;
  }
  c.ok = false;
  return c;
}

Calc Evaluate(const ComponentValues& values, double basis) {
  // sum of products
  Calc total;
  bool first = true;
  int sign = 1;
  size_t i = 0;
  const auto next = [&]() -> const ComponentValue* {
    while (i < values.size() && values[i].IsWhitespace()) ++i;
    return i < values.size() ? &values[i] : nullptr;
  };
  const auto isDelim = [](const ComponentValue* v, char c) { return v && v->IsDelim(static_cast<char32_t>(c)); };
  for (;;) {
    const ComponentValue* v = next();
    if (!v) break;
    Calc product = Term(*v, basis);
    ++i;
    for (;;) {
      const ComponentValue* op = next();
      if (!(isDelim(op, '*') || isDelim(op, '/'))) break;
      ++i;
      const ComponentValue* rhs = next();
      if (!rhs) { product.ok = false; break; }
      Calc r = Term(*rhs, basis);
      ++i;
      if (!r.ok || !product.ok) { product.ok = false; break; }
      if (isDelim(op, '*')) {
        if (r.number) { product.px *= r.px; product.percent *= r.px; }
        else if (product.number) { const double f = product.px; product = r; product.px *= f; product.percent *= f; }
        else product.ok = false;
      } else {
        if (r.number && r.px != 0) { product.px /= r.px; product.percent /= r.px; }
        else product.ok = false;
      }
    }
    if (!product.ok) { total.ok = false; return total; }
    if (first) { total = product; first = false; }
    else { total.px += sign * product.px; total.percent += sign * product.percent; total.number = total.number && product.number; }
    const ComponentValue* op = next();
    if (!op) break;
    if (isDelim(op, '+')) sign = 1;
    else if (isDelim(op, '-')) sign = -1;
    else { total.ok = false; return total; }
    ++i;
  }
  return total;
}

}  // namespace

bool EvaluateCalc(const std::string& text, double basis, double& out) {
  const ComponentValues values = solar::css::ParseComponentValues(text);
  const ComponentValues trimmed = solar::css::Trimmed(values);
  if (trimmed.size() != 1) return false;
  const Calc c = Term(trimmed[0], basis);
  if (!c.ok) return false;
  out = c.px + c.percent * basis / 100;
  return true;
}

double Length::Resolve(double basis, double fallback) const {
  switch (kind) {
    case Kind::Px: return value;
    case Kind::Percent: return basis * value / 100;
    case Kind::Calc: {
      double v = 0;
      return EvaluateCalc(calc, basis, v) ? v : fallback;
    }
    default: return fallback;
  }
}

bool BoxStyle::IsBlockLevel() const {
  switch (display) {
    case Display::Block: case Display::ListItem: case Display::FlowRoot: case Display::Flex: case Display::Grid: case Display::Table: return true;
    default: return false;
  }
}

bool BoxStyle::CreatesBlockFormattingContext() const {
  if (floating != Float::None || IsOutOfFlow()) return true;
  switch (display) {
    case Display::InlineBlock: case Display::FlowRoot: case Display::TableCell: case Display::TableCaption: case Display::InlineFlex: case Display::Flex:
    case Display::Grid: case Display::InlineGrid: case Display::Table: case Display::InlineTable: return true;
    default: break;
  }
  if (containLayout || containPaint) return true;
  if (IsMulticol() && display != Display::Inline) return true;
  return (overflowX != Overflow::Visible && overflowX != Overflow::Clip) || (overflowY != Overflow::Visible && overflowY != Overflow::Clip);
}

int PhysicalSideOf(WritingMode mode, int logical) {
  // logical: 0 block-start, 1 line-right, 2 block-end, 3 line-left
  switch (mode) {
    case WritingMode::HorizontalTb: return logical;
    case WritingMode::VerticalRl: case WritingMode::SidewaysRl: {
      static const int map[4] = {1, 2, 3, 0};
      return map[logical];
    }
    case WritingMode::VerticalLr: {
      static const int map[4] = {3, 2, 1, 0};
      return map[logical];
    }
    case WritingMode::SidewaysLr: {
      static const int map[4] = {3, 0, 1, 2};
      return map[logical];
    }
  }
  return logical;
}

int LogicalSideOf(WritingMode mode, int physical) {
  for (int l = 0; l < 4; ++l) if (PhysicalSideOf(mode, l) == physical) return l;
  return physical;
}

std::shared_ptr<const BoxStyle> Logicalize(const std::shared_ptr<const BoxStyle>& physical) {
  const WritingMode mode = physical->writingMode;
  if (mode == WritingMode::HorizontalTb) return physical;
  auto l = std::make_shared<BoxStyle>(*physical);
  std::swap(l->width, l->height);
  std::swap(l->minWidth, l->minHeight);
  std::swap(l->maxWidth, l->maxHeight);
  std::swap(l->overflowX, l->overflowY);
  // (contain: inline-size is of the inline axis of the box already; the intrinsic sizes are of the width and the height.)
  std::swap(l->containIntrinsicWidth, l->containIntrinsicHeight);
  std::swap(l->containIntrinsicWidthSet, l->containIntrinsicHeightSet);
  std::swap(l->containIntrinsicWidthAuto, l->containIntrinsicHeightAuto);
  if (l->aspectRatio > 0) l->aspectRatio = 1 / l->aspectRatio;
  for (int i = 0; i < 4; ++i) {
    const int from = PhysicalSideOf(mode, i);
    l->margin[i] = physical->margin[from];
    l->padding[i] = physical->padding[from];
    l->inset[i] = physical->inset[from];
    l->border[i] = physical->border[from];
    l->borderStyle[i] = physical->borderStyle[from];
    l->borderStyleRaw[i] = physical->borderStyleRaw[from];
    l->borderWidthRaw[i] = physical->borderWidthRaw[from];
  }
  l->physicalStyle = physical;
  return l;
}

Length ParseLengthText(const std::string& text);

namespace {

Length ParseLength(const std::string& text) {
  Length l;
  if (text.empty() || text == "auto") return l;
  // An anchor() or an anchor-size() in it: known when the box is placed, against its anchor.
  if (text.find("anchor(") != std::string::npos || text.find("anchor-size(") != std::string::npos) {
    l.kind = Length::Kind::Anchor;
    l.calc = text;
    return l;
  }
  if (text == "none") { l.kind = Length::Kind::None; return l; }
  if (text == "min-content") { l.kind = Length::Kind::MinContent; return l; }
  if (text == "max-content") { l.kind = Length::Kind::MaxContent; return l; }
  if (text == "fit-content") { l.kind = Length::Kind::FitContent; return l; }
  if (text == "stretch" || text == "-webkit-fill-available" || text == "-moz-available") { l.kind = Length::Kind::Stretch; return l; }
  if (text.starts_with("calc(") || text.starts_with("min(") || text.starts_with("max(") || text.starts_with("clamp(")) {
    // Without a percentage in it it is known now.
    if (text.find('%') == std::string::npos) {
      double v = 0;
      if (EvaluateCalc(text, 0, v)) return Length::Px(v);
    }
    l.kind = Length::Kind::Calc;
    l.calc = text;
    return l;
  }
  char* end = nullptr;
  const double v = std::strtod(text.c_str(), &end);
  if (end == text.c_str()) return l;
  const std::string unit = end;
  if (unit == "%") return Length::Percent(v);
  if (unit == "px" || unit.empty()) return Length::Px(v);
  // (Other units are px by the time they are computed; a stray one is read as px.)
  return Length::Px(v);
}

template <typename T>
T Pick(const std::string& text, std::initializer_list<std::pair<const char*, T>> table, T fallback) {
  for (const auto& [name, value] : table) if (text == name) return value;
  return fallback;
}

}  // namespace

Length ParseLengthText(const std::string& text) { return ParseLength(text); }


std::shared_ptr<const BoxStyle> ReadStyle(Quanta::Context& ctx, dom::Element* element, const std::string& pseudo, const BoxStyle* parent) {
  solar::css::StyleReader reader(ctx, element, pseudo);
  // The new engine's style is made into this one whole. (SOLAR_BOX_VERIFY: and read the other way too, and what they differ in is told.)
  static const bool boxVerify = std::getenv("SOLAR_BOX_VERIFY") != nullptr;
  static bool verifying = false;
  std::shared_ptr<const BoxStyle> whole;
  if (!verifying && pseudo.empty()) {
    if (const std::shared_ptr<const solar::style::ComputedStyle> computed = reader.Whole()) whole = BoxFromStyle(*computed, element, parent);
    if (whole && !boxVerify) return whole;
  }
  if (whole) {
    verifying = true;
    const std::shared_ptr<const BoxStyle> read = ReadStyle(ctx, element, pseudo, nullptr);
    verifying = false;
    static int told = 0;
    if (const char* field = read->display == Display::None ? nullptr : FirstDifference(*read, *whole); field && ++told <= 40) {
      std::fprintf(stderr, "BOXVERIFY <%s>: %s\n", element->localName.c_str(), field);
    }
    return read;
  }
  auto style = std::make_shared<BoxStyle>();
  BoxStyle& s = *style;
  // A style made from the style of the element above and what is declared for the element: what nothing declares is what the element above has (inherited) or the initial value (the members
  // of a style that is made are the initial ones), and is not read property by property.
  static const bool noDelta = std::getenv("SOLAR_NO_DELTA_STYLE") != nullptr;
  const bool delta = parent && !noDelta && (pseudo.empty() || solar::css::DeltaPseudo(pseudo)) && reader.CanDelta();
  const auto get = [&](const char* property) { return reader.Get(property); };
  // Whether the properties are read: always when the style is not made from the one above, else when one of them is declared for the element.
#define DECLARED(...) (!delta || reader.AnyDeclared([]() -> const std::vector<int>* { static const std::vector<int> indices = solar::css::PropertyIndicesOf({__VA_ARGS__}); return &indices; }()))
  // The properties of each side, by number (looked up once).
  struct SideProperties {
    std::vector<int> margin, padding, inset, borderStyleOrWidth;
  };
  static const std::array<SideProperties, 4> sideProperties = [] {
    static const char* const names[4] = {"top", "right", "bottom", "left"};
    std::array<SideProperties, 4> all;
    for (int i = 0; i < 4; ++i) {
      const std::string side = names[i];
      all[static_cast<size_t>(i)].margin = solar::css::PropertyIndicesOf({("margin-" + side).c_str()});
      all[static_cast<size_t>(i)].padding = solar::css::PropertyIndicesOf({("padding-" + side).c_str()});
      all[static_cast<size_t>(i)].inset = solar::css::PropertyIndicesOf({side.c_str()});
      all[static_cast<size_t>(i)].borderStyleOrWidth = solar::css::PropertyIndicesOf({("border-" + side + "-style").c_str(), ("border-" + side + "-width").c_str()});
    }
    return all;
  }();

  if (DECLARED("display")) {
  const std::string display = get("display");
  s.display = Pick<Display>(display, {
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
  s.gridLanes = display == "grid-lanes" || display == "inline-grid-lanes" || display == "block grid-lanes" || display == "inline grid-lanes";
  }
  if (DECLARED("anchor-name", "anchor-scope", "position-anchor", "position-area", "position-try-fallbacks", "position-try-order", "position-visibility")) {
    // Anchor positioning: the names, the default anchor, the area and the fallbacks.
    const std::string names = get("anchor-name");
    if (!names.empty() && names != "none") {
      size_t start = 0;
      while (start <= names.size()) {
        size_t comma = names.find(',', start);
        std::string one = names.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        const size_t b = one.find_first_not_of(' '), e = one.find_last_not_of(' ');
        if (b != std::string::npos) s.anchorNames.push_back(one.substr(b, e - b + 1));
        if (comma == std::string::npos) break;
        start = comma + 1;
      }
    }
    const std::string scope = get("anchor-scope");
    if (!scope.empty() && scope != "none") {
      size_t start = 0;
      while (start <= scope.size()) {
        size_t comma = scope.find(',', start);
        std::string one = scope.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        const size_t b = one.find_first_not_of(' '), e = one.find_last_not_of(' ');
        if (b != std::string::npos) s.anchorScope.push_back(one.substr(b, e - b + 1));
        if (comma == std::string::npos) break;
        start = comma + 1;
      }
    }
    const std::string anchor = get("position-anchor");
    if (!anchor.empty()) s.positionAnchor = anchor;
    const std::string area = get("position-area");
    if (!area.empty()) s.positionArea = area;
    const std::string fallbacks = get("position-try-fallbacks");
    if (!fallbacks.empty()) s.positionTryFallbacks = fallbacks;
    const std::string order = get("position-try-order");
    if (!order.empty()) s.positionTryOrder = order;
    const std::string visibility = get("position-visibility");
    if (!visibility.empty()) s.positionVisibility = visibility;
  }
  if (DECLARED("position")) s.position = Pick<Position>(get("position"), {{"relative", Position::Relative}, {"absolute", Position::Absolute}, {"fixed", Position::Fixed}, {"sticky", Position::Sticky}, {"-webkit-sticky", Position::Sticky}}, Position::Static);
  if (DECLARED("float")) s.floating = Pick<Float>(get("float"), {{"left", Float::Left}, {"right", Float::Right}, {"inline-start", Float::InlineStart}, {"inline-end", Float::InlineEnd}}, Float::None);
  if (DECLARED("clear")) s.clear = Pick<Clear>(get("clear"), {{"left", Clear::Left}, {"right", Clear::Right}, {"both", Clear::Both}, {"inline-start", Clear::InlineStart}, {"inline-end", Clear::InlineEnd}}, Clear::None);
  if (DECLARED("box-sizing")) s.boxSizing = get("box-sizing") == "border-box" ? BoxSizing::BorderBox : BoxSizing::ContentBox;
  const auto overflow = [](const std::string& v) {
    return Pick<Overflow>(v, {{"hidden", Overflow::Hidden}, {"clip", Overflow::Clip}, {"scroll", Overflow::Scroll}, {"auto", Overflow::Auto}}, Overflow::Visible);
  };
  if (DECLARED("overflow-x", "overflow-y")) {
    s.overflowX = overflow(get("overflow-x"));
    s.overflowY = overflow(get("overflow-y"));
  }
  if (DECLARED("visibility")) s.visibility = Pick<Visibility>(get("visibility"), {{"hidden", Visibility::Hidden}, {"collapse", Visibility::Collapse}}, Visibility::Visible);
  else s.visibility = parent->visibility;
  if (DECLARED("direction")) s.direction = get("direction") == "rtl" ? Direction::Rtl : Direction::Ltr;
  else s.direction = parent->direction;
  if (DECLARED("unicode-bidi")) {
    const std::string bidi = get("unicode-bidi");
    s.unicodeBidi = bidi == "embed" ? UnicodeBidi::Embed : bidi == "isolate" ? UnicodeBidi::Isolate : bidi == "bidi-override" ? UnicodeBidi::BidiOverride :
                    bidi == "isolate-override" ? UnicodeBidi::IsolateOverride : bidi == "plaintext" ? UnicodeBidi::Plaintext : UnicodeBidi::Normal;
  }
  if (DECLARED("text-orientation")) s.sidewaysText = get("text-orientation") == "sideways";
  else s.sidewaysText = parent->sidewaysText;
  if (DECLARED("writing-mode")) s.writingMode = Pick<WritingMode>(get("writing-mode"), {{"vertical-rl", WritingMode::VerticalRl}, {"vertical-lr", WritingMode::VerticalLr}, {"sideways-rl", WritingMode::SidewaysRl}, {"sideways-lr", WritingMode::SidewaysLr}}, WritingMode::HorizontalTb);
  else s.writingMode = parent->writingMode;

  if (DECLARED("width")) s.width = ParseLength(get("width"));
  if (DECLARED("height")) s.height = ParseLength(get("height"));
  if (DECLARED("min-width")) s.minWidth = ParseLength(get("min-width"));
  if (DECLARED("min-height")) s.minHeight = ParseLength(get("min-height"));
  if (DECLARED("max-width")) s.maxWidth = ParseLength(get("max-width"));
  if (DECLARED("max-height")) s.maxHeight = ParseLength(get("max-height"));
  static const char* const sides[4] = {"top", "right", "bottom", "left"};
  for (int i = 0; i < 4; ++i) {
    const std::string side = sides[i];
    const SideProperties& props = sideProperties[static_cast<size_t>(i)];
    if (!delta || reader.AnyDeclared(&props.margin)) s.margin[i] = ParseLength(get(("margin-" + side).c_str()));
    else s.margin[i] = Length::Px(0);
    if (!delta || reader.AnyDeclared(&props.padding)) s.padding[i] = ParseLength(get(("padding-" + side).c_str()));
    else s.padding[i] = Length::Px(0);
    if (!delta || reader.AnyDeclared(&props.inset)) s.inset[i] = ParseLength(get(side.c_str()));
    if (!delta || reader.AnyDeclared(&props.borderStyleOrWidth)) {
    s.borderStyle[i] = Pick<BorderStyle>(get(("border-" + side + "-style").c_str()), {{"hidden", BorderStyle::Hidden}, {"dotted", BorderStyle::Dotted}, {"dashed", BorderStyle::Dashed}, {"solid", BorderStyle::Solid}, {"double", BorderStyle::Double}, {"groove", BorderStyle::Groove}, {"ridge", BorderStyle::Ridge}, {"inset", BorderStyle::Inset}, {"outset", BorderStyle::Outset}}, BorderStyle::None);
    s.border[i] = (s.borderStyle[i] == BorderStyle::None || s.borderStyle[i] == BorderStyle::Hidden) ? 0 : Number(get(("border-" + side + "-width").c_str()));
    }
  }
  const std::string ratio = DECLARED("aspect-ratio") ? get("aspect-ratio") : std::string("auto");
  if (ratio != "auto" && !ratio.empty()) {
    const size_t slash = ratio.find('/');
    const std::string numerator = ratio.substr(0, slash);
    const double w = Number(numerator, 0), h = slash == std::string::npos ? 1 : Number(ratio.substr(slash + 1), 1);
    if (w > 0 && h > 0) s.aspectRatio = w / h;
    s.aspectRatioAuto = ratio.starts_with("auto");
  }

  {
    if (DECLARED("flex-direction")) {
      const std::string direction = get("flex-direction");
      s.flexDirection = direction == "row-reverse" ? FlexDirection::RowReverse : direction == "column" ? FlexDirection::Column : direction == "column-reverse" ? FlexDirection::ColumnReverse : FlexDirection::Row;
    }
    if (DECLARED("flex-wrap")) {
      const std::string wrap = get("flex-wrap");
      s.flexWrap = wrap == "wrap" ? FlexWrap::Wrap : wrap == "wrap-reverse" ? FlexWrap::WrapReverse : FlexWrap::Nowrap;
    }
    if (DECLARED("flex-grow")) s.flexGrow = Number(get("flex-grow"), 0);
    if (DECLARED("flex-shrink")) s.flexShrink = Number(get("flex-shrink"), 1);
    if (DECLARED("flex-basis")) {
      const std::string basis = get("flex-basis");
      if (basis == "content") s.flexBasisContent = true;
      else s.flexBasis = ParseLength(basis);
    }
    if (DECLARED("order")) s.order = static_cast<int>(Number(get("order"), 0));
    const auto align = [&](const char* property) {
      std::string v = get(property);
      Align a;
      if (v.rfind("safe ", 0) == 0) { a.safe = true; v = v.substr(5); }
      else if (v.rfind("unsafe ", 0) == 0) { a.unsafe = true; v = v.substr(7); }
      if (v.rfind("first ", 0) == 0) v = v.substr(6);
      a.kind = Pick<Align::Kind>(v, {{"auto", Align::Kind::Auto}, {"normal", Align::Kind::Normal}, {"stretch", Align::Kind::Stretch}, {"baseline", Align::Kind::Baseline},
                                     {"last baseline", Align::Kind::LastBaseline}, {"start", Align::Kind::Start}, {"end", Align::Kind::End}, {"flex-start", Align::Kind::FlexStart},
                                     {"flex-end", Align::Kind::FlexEnd}, {"self-start", Align::Kind::SelfStart}, {"self-end", Align::Kind::SelfEnd}, {"center", Align::Kind::Center},
                                     {"left", Align::Kind::Left}, {"right", Align::Kind::Right}, {"space-between", Align::Kind::SpaceBetween}, {"space-around", Align::Kind::SpaceAround},
                                     {"space-evenly", Align::Kind::SpaceEvenly}, {"anchor-center", Align::Kind::AnchorCenter}}, Align::Kind::Normal);
      return a;
    };
    if (DECLARED("justify-content")) s.justifyContent = align("justify-content");
    if (DECLARED("align-items")) s.alignItems = align("align-items");
    if (DECLARED("align-self")) s.alignSelf = align("align-self");
    else s.alignSelf.kind = Align::Kind::Auto;
    if (DECLARED("align-content")) s.alignContent = align("align-content");
    if (DECLARED("justify-items")) s.justifyItems = align("justify-items");
    if (DECLARED("justify-self")) s.justifySelf = align("justify-self");
    else s.justifySelf.kind = Align::Kind::Auto;
    const auto gap = [&](const char* property) {
      const std::string v = get(property);
      return v == "normal" ? Length() : ParseLength(v);
    };
    if (DECLARED("transform")) s.transform = get("transform");
    if (DECLARED("transform-origin")) s.transformOrigin = get("transform-origin");
    else s.transformOrigin = "50% 50%";
    if (DECLARED("translate")) s.translate = get("translate");
    if (DECLARED("rotate")) s.rotate = get("rotate");
    if (DECLARED("scale")) s.scale = get("scale");
    if (DECLARED("perspective")) s.perspective = get("perspective");
    if (DECLARED("perspective-origin")) s.perspectiveOrigin = get("perspective-origin");
    else s.perspectiveOrigin = "50% 50%";
    if (DECLARED("transform-style")) s.preserve3d = get("transform-style") == "preserve-3d";
    if (DECLARED("counter-reset")) s.counterReset = get("counter-reset");
    else s.counterReset = "none";
    if (DECLARED("counter-increment")) s.counterIncrement = get("counter-increment");
    else s.counterIncrement = "none";
    if (DECLARED("counter-set")) s.counterSet = get("counter-set");
    else s.counterSet = "none";
    if (DECLARED("list-style-type")) s.listStyleType = get("list-style-type");
    else s.listStyleType = parent->listStyleType;
    if (DECLARED("list-style-position")) s.listStyleInside = get("list-style-position") == "inside";
    else s.listStyleInside = parent->listStyleInside;
    if (DECLARED("quotes")) s.quotes = get("quotes");
    else s.quotes = parent->quotes;
    if (DECLARED("table-layout")) s.tableLayoutFixed = get("table-layout") == "fixed";
    if (DECLARED("border-collapse")) s.borderCollapse = get("border-collapse") == "collapse";
    else s.borderCollapse = parent->borderCollapse;
    if (DECLARED("caption-side")) s.captionBottom = get("caption-side") == "bottom";
    else s.captionBottom = parent->captionBottom;
    if (DECLARED("empty-cells")) s.emptyCellsHide = get("empty-cells") == "hide";
    else s.emptyCellsHide = parent->emptyCellsHide;
    if (DECLARED("border-spacing")) {
      const std::string spacing = get("border-spacing");
      const size_t space = spacing.find(' ');
      s.borderSpacingH = Number(spacing, 0);
      s.borderSpacingV = space == std::string::npos ? s.borderSpacingH : Number(spacing.substr(space + 1), 0);
    } else {
      s.borderSpacingH = parent->borderSpacingH;
      s.borderSpacingV = parent->borderSpacingV;
    }
    for (int i = 0; i < 4; ++i) {
      if (!delta || reader.AnyDeclared(&sideProperties[static_cast<size_t>(i)].borderStyleOrWidth)) {
        s.borderStyleRaw[i] = s.borderStyle[i];
        s.borderWidthRaw[i] = Number(get((std::string("border-") + sides[i] + "-width").c_str()));
      }
    }
    if (DECLARED("grid-template-columns")) s.gridTemplateColumns = get("grid-template-columns");
    else s.gridTemplateColumns = "none";
    if (DECLARED("grid-template-rows")) s.gridTemplateRows = get("grid-template-rows");
    else s.gridTemplateRows = "none";
    if (DECLARED("grid-template-areas")) s.gridTemplateAreas = get("grid-template-areas");
    else s.gridTemplateAreas = "none";
    if (DECLARED("grid-auto-flow")) s.gridAutoFlow = get("grid-auto-flow");
    else s.gridAutoFlow = "row";
    if (s.gridLanes) {
      s.gridLanesDirection = get("grid-lanes-direction");
      s.flowTolerance = get("flow-tolerance");
      s.gridLanesDense = get("grid-lanes-pack") == "dense";
    }
    if (DECLARED("grid-auto-columns")) s.gridAutoColumns = get("grid-auto-columns");
    else s.gridAutoColumns = "auto";
    if (DECLARED("grid-auto-rows")) s.gridAutoRows = get("grid-auto-rows");
    else s.gridAutoRows = "auto";
    if (DECLARED("grid-column-start")) s.gridColumnStart = get("grid-column-start");
    else s.gridColumnStart = "auto";
    if (DECLARED("grid-column-end")) s.gridColumnEnd = get("grid-column-end");
    else s.gridColumnEnd = "auto";
    if (DECLARED("grid-row-start")) s.gridRowStart = get("grid-row-start");
    else s.gridRowStart = "auto";
    if (DECLARED("grid-row-end")) s.gridRowEnd = get("grid-row-end");
    else s.gridRowEnd = "auto";
    if (DECLARED("row-gap")) s.rowGap = gap("row-gap");
    if (DECLARED("column-gap")) s.columnGap = gap("column-gap");
  }
  {
    if (DECLARED("column-count", "column-width")) {
      const std::string count = get("column-count"), width = get("column-width");
      s.columnCount = count == "auto" || count.empty() ? 0 : std::max(0, static_cast<int>(Number(count, 0)));
      s.columnWidth = width == "auto" || width.empty() ? -1 : Number(width, -1);
    }
    if (DECLARED("scrollbar-width")) {
      const std::string scrollbarWidth = get("scrollbar-width");
      s.scrollbarWidth = scrollbarWidth == "thin" ? BoxStyle::ScrollbarWidth::Thin : scrollbarWidth == "none" ? BoxStyle::ScrollbarWidth::None : BoxStyle::ScrollbarWidth::Auto;
    }
    if (DECLARED("scrollbar-gutter")) {
      const std::string gutter = get("scrollbar-gutter");
      s.gutterStable = gutter.find("stable") != std::string::npos;
      s.gutterBothEdges = gutter.find("both-edges") != std::string::npos;
    }
    if (DECLARED("column-fill")) s.columnFillAuto = get("column-fill") == "auto";
    if (DECLARED("column-span")) s.columnSpanAll = get("column-span") == "all";
    const auto breakKind = [&](const char* property) {
      const std::string v = get(property);
      if (v == "avoid" || v == "avoid-column" || v == "avoid-page") return BreakKind::Avoid;
      if (v == "column") return BreakKind::Column;
      if (v == "page" || v == "left" || v == "right" || v == "recto" || v == "verso" || v == "region" || v == "always") return BreakKind::Always;
      return BreakKind::Auto;
    };
    if (DECLARED("break-before")) s.breakBefore = breakKind("break-before");
    if (DECLARED("break-after")) s.breakAfter = breakKind("break-after");
    if (DECLARED("break-inside")) s.breakInside = breakKind("break-inside");
    if (DECLARED("orphans")) s.orphans = std::max(1, static_cast<int>(Number(get("orphans"), 2)));
    else s.orphans = parent->orphans;
    if (DECLARED("widows")) s.widows = std::max(1, static_cast<int>(Number(get("widows"), 2)));
    else s.widows = parent->widows;
  }
  if (DECLARED("font-size")) s.fontSize = Number(get("font-size"), 16);
  else s.fontSize = parent->fontSize;
  if (DECLARED("font-weight")) s.fontWeight = static_cast<int>(Number(get("font-weight"), 400));
  else s.fontWeight = parent->fontWeight;
  if (DECLARED("font-style")) s.italic = get("font-style") != "normal";
  else s.italic = parent->italic;
  if (DECLARED("font-width", "font-stretch")) {
    // (The legacy name is asked about only when the other has nothing: it is the slow way, for the name is an alias.)
    const double width = Number(get("font-width"), -1e9);
    s.fontStretch = width != -1e9 ? width : Number(get("font-stretch"), 100);
  }
  else s.fontStretch = parent->fontStretch;
  if (DECLARED("line-height")) {
    const std::string lineHeight = get("line-height");
    if (lineHeight == "normal" || lineHeight.empty()) {
      s.lineHeight = Length();
    } else if (lineHeight.find("px") != std::string::npos || lineHeight.find('%') != std::string::npos) {
      s.lineHeight = ParseLength(lineHeight);
      if (s.lineHeight.kind == Length::Kind::Percent) s.lineHeight = Length::Px(s.fontSize * s.lineHeight.value / 100);
    } else {
      s.lineHeightNumber = Number(lineHeight, -1);
      s.lineHeight = s.lineHeightNumber >= 0 ? Length::Px(s.fontSize * s.lineHeightNumber) : Length();
    }
  } else {
    // (A number is of the size of the element: it is not the length that it came to above.)
    s.lineHeightNumber = parent->lineHeightNumber;
    s.lineHeight = parent->lineHeightNumber >= 0 ? Length::Px(s.fontSize * parent->lineHeightNumber) : parent->lineHeight;
  }
  if (DECLARED("vertical-align")) {
    const std::string va = get("vertical-align");
    s.verticalAlign = Pick<VerticalAlign>(va, {{"baseline", VerticalAlign::Baseline}, {"sub", VerticalAlign::Sub}, {"super", VerticalAlign::Super}, {"top", VerticalAlign::Top}, {"text-top", VerticalAlign::TextTop}, {"middle", VerticalAlign::Middle}, {"bottom", VerticalAlign::Bottom}, {"text-bottom", VerticalAlign::TextBottom}}, VerticalAlign::Length);
    if (s.verticalAlign == VerticalAlign::Length) s.verticalAlignLength = ParseLength(va);
  }
  const auto align = [](const std::string& v) {
    return Pick<TextAlign>(v, {{"end", TextAlign::End}, {"left", TextAlign::Left}, {"right", TextAlign::Right}, {"center", TextAlign::Center}, {"justify", TextAlign::Justify}, {"match-parent", TextAlign::MatchParent}, {"-webkit-left", TextAlign::Left}, {"-webkit-right", TextAlign::Right}, {"-webkit-center", TextAlign::Center}}, TextAlign::Start);
  };
  if (DECLARED("text-align")) s.textAlign = align(get("text-align"));
  else s.textAlign = parent->textAlign;
  if (DECLARED("text-align-last")) {
    const std::string last = get("text-align-last");
    s.textAlignLastAuto = last == "auto" || last.empty();
    s.textAlignLast = align(last);
  } else {
    s.textAlignLastAuto = parent->textAlignLastAuto;
    s.textAlignLast = parent->textAlignLast;
  }
  if (DECLARED("text-indent")) {
    const std::string indent = get("text-indent");
    s.textIndentHanging = indent.find("hanging") != std::string::npos;
    s.textIndentEachLine = indent.find("each-line") != std::string::npos;
    s.textIndent = ParseLength(indent.substr(0, indent.find(' ')));
    if (s.textIndent.IsAuto()) s.textIndent = Length::Px(0);
  } else {
    s.textIndentHanging = parent->textIndentHanging;
    s.textIndentEachLine = parent->textIndentEachLine;
    s.textIndent = parent->textIndent;
  }
  if (DECLARED("white-space-collapse")) s.whiteSpaceCollapse = Pick<WhiteSpaceCollapse>(get("white-space-collapse"), {{"preserve", WhiteSpaceCollapse::Preserve}, {"preserve-breaks", WhiteSpaceCollapse::PreserveBreaks}, {"preserve-spaces", WhiteSpaceCollapse::PreserveSpaces}, {"break-spaces", WhiteSpaceCollapse::BreakSpaces}}, WhiteSpaceCollapse::Collapse);
  else s.whiteSpaceCollapse = parent->whiteSpaceCollapse;
  if (DECLARED("text-wrap-mode")) s.wrap = get("text-wrap-mode") != "nowrap";
  else s.wrap = parent->wrap;
  if (DECLARED("letter-spacing")) s.letterSpacing = get("letter-spacing") == "normal" ? 0 : Number(get("letter-spacing"));
  else s.letterSpacing = parent->letterSpacing;
  if (DECLARED("word-spacing")) s.wordSpacing = get("word-spacing") == "normal" ? 0 : Number(get("word-spacing"));
  else s.wordSpacing = parent->wordSpacing;
  if (DECLARED("text-transform")) s.textTransform = Pick<TextTransform>(get("text-transform"), {{"capitalize", TextTransform::Capitalize}, {"uppercase", TextTransform::Uppercase}, {"lowercase", TextTransform::Lowercase}}, TextTransform::None);
  else s.textTransform = parent->textTransform;
  if (DECLARED("ruby-position")) {
    s.rubyUnder = get("ruby-position").find("under") != std::string::npos;
    s.rubyAlternate = get("ruby-position").find("alternate") != std::string::npos;
  } else {
    s.rubyUnder = parent->rubyUnder;
    s.rubyAlternate = parent->rubyAlternate;
  }
  if (DECLARED("ruby-align")) s.rubyStart = get("ruby-align") == "start";
  else s.rubyStart = parent->rubyStart;
  if (DECLARED("overflow-wrap")) s.overflowWrap = Pick<OverflowWrap>(get("overflow-wrap"), {{"break-word", OverflowWrap::BreakWord}, {"anywhere", OverflowWrap::Anywhere}}, OverflowWrap::Normal);
  else s.overflowWrap = parent->overflowWrap;
  if (DECLARED("word-break")) s.wordBreak = Pick<WordBreak>(get("word-break"), {{"break-all", WordBreak::BreakAll}, {"keep-all", WordBreak::KeepAll}, {"break-word", WordBreak::BreakWord}}, WordBreak::Normal);
  else s.wordBreak = parent->wordBreak;
  if (DECLARED("tab-size")) s.tabSize = static_cast<int>(Number(get("tab-size"), 8));
  else s.tabSize = parent->tabSize;
  {
    if (DECLARED("line-break")) {
      const std::string lb = get("line-break");
      s.lineBreak = lb == "loose" ? 1 : lb == "strict" ? 2 : lb == "anywhere" ? 3 : 0;
    } else {
      s.lineBreak = parent->lineBreak;
    }
    for (const dom::Node* n = element; n; n = dom::ParentOf(n)) {
      if (!n->IsElement()) continue;
      const dom::Element* e = static_cast<const dom::Element*>(n);
      const dom::Attr* a = e->FindAttribute("", "lang");
      if (!a) a = e->FindAttribute("http://www.w3.org/XML/1998/namespace", "lang");
      if (a) {
        s.lang = a->Value();
        { std::string low = s.lang; for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); s.lang = std::move(low); }
        break;
      }
    }
  }
  if (DECLARED("color")) s.color = get("color");
  else s.color = parent->color;
  if (DECLARED("background-color")) s.backgroundColor = get("background-color");
  if (DECLARED("background-image")) {
    const std::string images = get("background-image");
    const size_t start = images.find_first_not_of(" \t\n"), end = images.find_last_not_of(" \t\n");
    s.backgroundImageNone = start == std::string::npos || images.compare(start, end - start + 1, "none") == 0;
  }
  if (DECLARED("border-top-left-radius", "border-top-right-radius", "border-bottom-right-radius", "border-bottom-left-radius")) s.maybeRadius = true;
  if (DECLARED("box-shadow")) s.maybeBoxShadow = true;
  if (DECLARED("outline-style")) s.maybeOutline = true;
  if (DECLARED("mask-image")) {
    const std::string images = get("mask-image");
    const size_t start = images.find_first_not_of(" \t\n"), end = images.find_last_not_of(" \t\n");
    s.maskImageNone = start == std::string::npos || images.compare(start, end - start + 1, "none") == 0;
  }
  if (DECLARED("font-family")) s.fontFamily = get("font-family");
  else s.fontFamily = parent->fontFamily;
  if (DECLARED("z-index")) s.zIndex = get("z-index");
  if (DECLARED("content")) s.content = get("content");
  if (DECLARED("field-sizing")) s.fieldSizingContent = get("field-sizing") == "content";
  if (DECLARED("pointer-events")) s.pointerEventsNone = get("pointer-events") == "none";
  else s.pointerEventsNone = parent->pointerEventsNone;
  if (DECLARED("contain", "container-type", "will-change", "content-visibility", "transform", "perspective", "filter", "backdrop-filter", "translate", "rotate", "scale", "opacity", "position", "z-index",
               "isolation", "mix-blend-mode", "clip-path", "mask-image", "contain-intrinsic-width", "contain-intrinsic-height")) {
    const std::string contain = get("contain");
    const auto has = [&](const char* word) { return (" " + contain + " ").find(std::string(" ") + word + " ") != std::string::npos; };
    const bool strict = has("strict"), content = has("content");
    s.containStyle = strict || content || has("style");
    s.containLayout = strict || content || has("layout");
    s.containPaint = strict || content || has("paint");
    s.containSizeInline = strict || has("size") || has("inline-size");
    s.containSizeBlock = strict || has("size");
    const std::string type = get("container-type");
    s.sizeContainer = type.find("size") != std::string::npos;
    s.sizeContainerBothAxes = s.sizeContainer && type.find("inline-size") == std::string::npos;
    if (type == "size") { s.containLayout = s.containStyle = true; s.containSizeInline = s.containSizeBlock = true; }
    else if (type == "inline-size") { s.containLayout = s.containStyle = true; s.containSizeInline = true; }
    const auto none = [&](const char* property) { const std::string v = get(property); return v.empty() || v == "none"; };
    const std::string willChange = get("will-change");
    const bool willTransform = willChange.find("transform") != std::string::npos || willChange.find("perspective") != std::string::npos || willChange.find("filter") != std::string::npos;
    s.containsPositioned = !none("transform") || !none("perspective") || !none("filter") || !none("backdrop-filter") || !none("translate") || !none("rotate") || !none("scale") ||
                           willTransform || s.containLayout || s.containPaint;
    s.opacity = Number(get("opacity"), 1);
    s.filtered = !none("filter");
    s.clipPath = get("clip-path");
    const bool positionedZ = s.position != Position::Static && get("z-index") != "auto";
    s.stackingContext = positionedZ || s.position == Position::Fixed || s.position == Position::Sticky || s.opacity < 1 || s.containsPositioned || get("isolation") == "isolate" ||
                        get("mix-blend-mode") != "normal" || !none("clip-path") || !none("mask-image") || willChange.find("opacity") != std::string::npos;
    const auto intrinsic = [&](const char* property, Length& l, bool& set, bool& automatic) {
      std::string v = get(property);
      if (v.rfind("auto", 0) == 0) automatic = true;
      if (v.rfind("auto ", 0) == 0) v = v.substr(5);
      if (v == "none" || v.empty()) return;
      l = ParseLength(v);
      set = l.kind == Length::Kind::Px;
    };
    intrinsic("contain-intrinsic-width", s.containIntrinsicWidth, s.containIntrinsicWidthSet, s.containIntrinsicWidthAuto);
    intrinsic("contain-intrinsic-height", s.containIntrinsicHeight, s.containIntrinsicHeightSet, s.containIntrinsicHeightAuto);
    const std::string visibility = get("content-visibility");
    if (visibility == "hidden") {
      s.containLayout = s.containPaint = s.containSizeInline = s.containSizeBlock = true;
      s.containStyle = s.containsPositioned = s.stackingContext = true;
      s.skipContents = true;
    } else if (visibility == "auto") {
      // Layout and paint containment always; size containment and skipped contents when the user has no use of them (Build, from where the box is).
      s.containLayout = s.containPaint = s.containStyle = true;
      s.containsPositioned = s.stackingContext = true;
      s.contentVisibilityAuto = true;
    }
  }
  if (delta) {
    // (SOLAR_VERIFY_STYLE: the style made from the one above is made the other way too, and what they differ in is told.)
    static const bool verify = std::getenv("SOLAR_VERIFY_STYLE") != nullptr;
    if (verify) {
      const std::shared_ptr<const BoxStyle> whole = ReadStyle(ctx, element, pseudo, nullptr);
      // (An element with no box has no style that anything reads: what is computed for one that is not in the tree of the boxes is not looked at.)
      if (const char* field = s.display == Display::None ? nullptr : FirstDifference(*whole, s)) {
        std::fprintf(stderr, "STYLE MISMATCH <%s class=%s>: %s\n", element->localName.c_str(), element->FindAttribute("class") ? element->FindAttribute("class")->Value().c_str() : "", field);
      if (std::string(field) == "maxWidth") std::fprintf(stderr, "  maxWidth whole kind %d value %g, delta kind %d value %g display %d\n", (int)whole->maxWidth.kind, whole->maxWidth.value, (int)s.maxWidth.kind, s.maxWidth.value, (int)s.display);
      }
    }
  }
#undef DECLARED
  return style;
}

}  // namespace solar::layout
