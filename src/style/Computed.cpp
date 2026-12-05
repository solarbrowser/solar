/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Computed.h"

#include <algorithm>

#include "solar/css/Color.h"
#include "solar/css/Logical.h"
#include "solar/css/Shorthands.h"
#include "solar/css/Syntax.h"
#include "solar/css/Values.h"

namespace solar::style {

namespace {

PropertyId FontSizeProperty() {
  static const PropertyId id = PropertyIdOf("font-size");
  return id;
}

std::string Lowered(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
  }
  return out;
}

Value Pixels(double px) {
  Value v;
  v.kind = Value::Kind::Dimension;
  v.unit = Unit::Px;
  v.number = px;
  return v;
}

bool Contains(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

Value Word(std::string_view word) {
  Value v;
  v.kind = Value::Kind::Keyword;
  v.keyword = KeywordOf(word);
  return v;
}

// The properties whose value is a color (a shadow's, a gradient's are in lists, which are not worked out yet).
bool IsColorProperty(const css::PropertyDefinition& definition) {
  const std::string_view name = definition.name, syntax = definition.syntax;
  return name == "color" || name == "fill" || name == "stroke" || name.ends_with("-color") || syntax == "<color>";
}

bool IsLineWidth(std::string_view name) {
  return (name.starts_with("border-") && name.ends_with("-width") && name != "border-image-width") || name == "outline-width" || name == "column-rule-width";
}

Value Percent(double number) {
  Value v;
  v.kind = Value::Kind::Percentage;
  v.number = number;
  return v;
}

Value Number(double number) {
  Value v;
  v.kind = Value::Kind::Number;
  v.number = number;
  return v;
}

// What the lengths in a value are relative to.
struct Uses {
  bool em = false, rem = false, currentColor = false, url = false, other = false;  // (other: of the font's own measures, the line's height, a container: not yet)
};

void FindUses(const css::ComponentValues& values, Uses& uses) {
  for (const css::ComponentValue& value : values) {
    if (value.kind != css::ComponentValue::Kind::Token) {
      if (value.kind == css::ComponentValue::Kind::Function && Lowered(value.name) == "url") uses.url = true;
      FindUses(value.children, uses);
      continue;
    }
    if (value.token.type == css::Token::Type::Url) uses.url = true;
    if (value.IsIdent() && Lowered(value.token.value) == "currentcolor") uses.currentColor = true;
    if (value.token.type != css::Token::Type::Dimension) continue;
    const std::string unit = Lowered(value.token.value);
    static const std::string_view elsewhere[] = {"ex", "rex", "ch", "rch", "cap", "rcap", "ic", "ric", "lh", "rlh", "cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax"};
    if (unit == "em") uses.em = true;
    else if (unit == "rem") uses.rem = true;
    else if (std::find(std::begin(elsewhere), std::end(elsewhere), unit) != std::end(elsewhere)) uses.other = true;
  }
}

}  // namespace

double FontSizeKeyword(const std::string& word) {
  static const std::pair<std::string_view, double> sizes[] = {{"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24}, {"xx-large", 32}, {"xxx-large", 48}};
  for (const auto& [name, size] : sizes) {
    if (name == word) return size;
  }
  return -1;
}

std::string NormalizeShadows(const std::string& text, size_t lengths, const std::string& currentColor) {
  const css::ComponentValues values = css::Trimmed(css::ParseComponentValues(text));
  if (values.size() == 1 && values[0].IsIdent()) return text;
  std::string out;
  for (const css::ComponentValues& layer : css::SplitOnCommas(values)) {
    std::string color;
    std::vector<std::string> parts;
    bool inset = false;
    for (const css::ComponentValue& v : layer) {
      if (v.IsWhitespace()) continue;
      if (v.IsIdent() && Lowered(v.token.value) == "inset") inset = true;
      else if (v.kind == css::ComponentValue::Kind::Token && (v.token.type == css::Token::Type::Dimension || v.token.type == css::Token::Type::Number)) parts.push_back(css::Serialize(v));
      else if (v.IsIdent() && Lowered(v.token.value) == "currentcolor") color = currentColor;
      else color = css::Serialize(v);
    }
    if (color.empty()) color = currentColor;
    while (parts.size() < lengths) parts.push_back("0px");
    std::string piece = color;
    for (const std::string& part : parts) piece += " " + part;
    if (inset) piece += " inset";
    out += (out.empty() ? "" : ", ") + piece;
  }
  return out;
}

std::optional<Value> ComputedStyle::Matched(PropertyId property, const Value& specified, const std::string& base) const {
  const css::PropertyDefinition& definition = Definition(property);
  const std::string_view name = definition.name;
  const bool fontSize = property == FontSizeProperty();
  const css::ComponentValues values = specified.tokens ? *specified.tokens : css::ParseComponentValues(specified.Text());
  Uses uses;
  FindUses(values, uses);
  if (uses.other) return std::nullopt;
  const bool shadow = name == "box-shadow" || name == "-webkit-box-shadow" || name == "text-shadow";
  css::ComputeContext context;
  context.viewportWidth = environment_.viewportWidth;
  context.viewportHeight = environment_.viewportHeight;
  // (In font-size itself an em, and a percentage, are of the size above.)
  const std::optional<double> size = fontSize ? (parent_ ? parent_->FontSize() : std::optional<double>(16)) : FontSize();
  if (size) context.fontSize = *size;
  else if (uses.em || fontSize) return std::nullopt;
  if (uses.rem) {
    const std::optional<double> root = fontSize && !parent_ ? std::optional<double>(16) : Root().FontSize();
    if (!root) return std::nullopt;
    context.rootFontSize = *root;
  }
  if (uses.currentColor || shadow) {
    static const PropertyId color = PropertyIdOf("color");
    const std::optional<Value> current = Get(color);
    if (!current) return std::nullopt;
    context.currentColor = current->Text();
  }
  css::ValueMatch match;
  css::SetValueBaseUrl(uses.url ? base : std::string());
  const bool matched = css::MatchPropertyValue(definition, values, match, &context);
  css::SetValueBaseUrl("");
  if (!matched) return std::nullopt;
  static const std::string_view opacities[] = {"opacity", "shape-image-threshold", "fill-opacity", "stroke-opacity", "flood-opacity", "stop-opacity"};
  if (std::find(std::begin(opacities), std::end(opacities), name) != std::end(opacities) && match.normalized.size() == 1 && match.normalized[0].kind == css::ComponentValue::Kind::Token &&
      match.normalized[0].token.type == css::Token::Type::Number) {
    match.normalized[0].token.number = std::clamp(match.normalized[0].token.number, 0.0, 1.0);
  }
  // (A length alone is given as one: what stands on it, an em of the font's size, reads the number.)
  if (match.normalized.size() == 1 && match.normalized[0].kind == css::ComponentValue::Kind::Token && match.normalized[0].token.type == css::Token::Type::Dimension && match.normalized[0].token.value == "px") {
    return Pixels(match.normalized[0].token.number);
  }
  Value out;
  out.kind = Value::Kind::Other;
  if (shadow) out.tokens = std::make_shared<const css::ComponentValues>(css::ParseComponentValues(NormalizeShadows(css::SerializeValue(match.normalized), name == "text-shadow" ? 3 : 4, context.currentColor)));
  else out.tokens = std::make_shared<const css::ComponentValues>(std::move(match.normalized));
  return out;
}

ComputedStyle::ComputedStyle(std::vector<Won> winners, std::vector<CustomDeclared> custom, std::shared_ptr<const ComputedStyle> parent, Environment environment, std::vector<Animated> animated)
    : animated_(std::move(animated)), environment_(environment), winners_(std::move(winners)), custom_(std::move(custom)), parent_(std::move(parent)) {
  hasLogical_ = std::any_of(winners_.begin(), winners_.end(), [](const Won& w) { return css::IsLogicalProperty(Definition(w.property).name); });
}

std::optional<css::ComponentValues> ComputedStyle::Custom(const std::string& name, std::vector<std::string>& visiting, bool& unknown) const {
  // (What is above was worked out there, with a way of its own.)
  const auto above = [&]() -> std::optional<css::ComponentValues> {
    std::vector<std::string> theirs;
    return parent_ ? parent_->Custom(name, theirs, unknown) : std::nullopt;
  };
  const auto at = std::lower_bound(custom_.begin(), custom_.end(), name, [](const CustomDeclared& c, const std::string& n) { return c.name < n; });
  if (at == custom_.end() || at->name != name) return above();
  const css::ComponentValues& tokens = *at->tokens;
  if (css::IsCssWideKeyword(tokens)) {
    const std::string word = Lowered(css::Serialize(css::Trimmed(tokens)));
    if (word == "initial") return std::nullopt;
    if (word == "inherit" || word == "unset") return above();
    unknown = true;  // (revert and its kind: not yet)
    return std::nullopt;
  }
  // (One that comes to itself has no value.)
  if (std::find(visiting.begin(), visiting.end(), name) != visiting.end()) return std::nullopt;
  if (visiting.size() > 32) {
    unknown = true;
    return std::nullopt;
  }
  visiting.push_back(name);
  std::optional<css::ComponentValues> out = Substitute(tokens, visiting, unknown);
  visiting.pop_back();
  return out;
}

std::optional<css::ComponentValues> ComputedStyle::Substitute(const css::ComponentValues& tokens, std::vector<std::string>& visiting, bool& unknown) const {
  using Kind = css::ComponentValue::Kind;
  css::ComponentValues out;
  for (const css::ComponentValue& value : tokens) {
    if (value.kind == Kind::Token) {
      out.push_back(value);
      continue;
    }
    std::string function = value.kind == Kind::Function ? value.name : std::string();
    for (char& c : function) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    if (function == "env" || function == "attr" || function == "if" || function.starts_with("--")) {
      unknown = true;
      return std::nullopt;
    }
    if (function != "var") {
      css::ComponentValue copy = value;
      std::optional<css::ComponentValues> inside = Substitute(value.children, visiting, unknown);
      if (!inside) return std::nullopt;
      copy.children = std::move(*inside);
      out.push_back(std::move(copy));
      continue;
    }
    size_t i = 0;
    while (i < value.children.size() && value.children[i].IsWhitespace()) ++i;
    if (i == value.children.size() || !value.children[i].IsIdent()) {
      unknown = true;
      return std::nullopt;
    }
    std::optional<css::ComponentValues> found = Custom(value.children[i].token.value, visiting, unknown);
    if (unknown) return std::nullopt;
    if (!found) {
      ++i;
      while (i < value.children.size() && value.children[i].IsWhitespace()) ++i;
      if (i == value.children.size() || !value.children[i].IsToken(css::Token::Type::Comma)) return std::nullopt;
      found = Substitute(css::ComponentValues(value.children.begin() + static_cast<std::ptrdiff_t>(i) + 1, value.children.end()), visiting, unknown);
      if (!found) return std::nullopt;
    }
    if (found->size() > 4096 || out.size() > 4096) {
      unknown = true;
      return std::nullopt;
    }
    out.insert(out.end(), found->begin(), found->end());
  }
  return out;
}

std::optional<Value> ComputedStyle::Inherited(PropertyId property) const { return parent_ ? parent_->Get(property) : Initial(property); }

std::optional<Value> ComputedStyle::Initial(PropertyId property) const {
  if (property == FontSizeProperty()) return Pixels(16);
  // (An initial value given in words only stays the word.)
  const std::string text = css::InitialValueText(Definition(property));
  if (text == "initial") return Word("initial");
  const Value initial = ParseValue(property, css::ParseComponentValues(text));
  return initial.Valid() ? Computed(property, initial, std::string()) : std::nullopt;
}

const Won* ComputedStyle::Find(PropertyId property) const {
  const auto at = std::lower_bound(winners_.begin(), winners_.end(), property, [](const Won& w, PropertyId p) { return w.property < p; });
  return at != winners_.end() && at->property == property ? &*at : nullptr;
}

// What is declared for a property: what the cascade gave it, or a logical property that is this one here and beat that.
const Declared* ComputedStyle::Winner(PropertyId property) const {
  const Won* winner = Find(property);
  const std::string name = Definition(property).name;
  if (hasLogical_ && css::HasLogicalCounterparts(name)) {
    const std::optional<css::WritingContext> writing = Writing();
    if (writing) {
      for (const std::string& logical : css::LogicalsOf(name, *writing)) {
        const Won* candidate = Find(PropertyIdOf(logical));
        if (candidate && (!winner || candidate->precedence.Beats(winner->precedence))) winner = candidate;
      }
    }
  }
  return winner ? &winner->declared : nullptr;
}

std::optional<css::WritingContext> ComputedStyle::Writing() const {
  static const PropertyId mode = PropertyIdOf("writing-mode"), direction = PropertyIdOf("direction");
  const std::optional<Value> m = Get(mode), d = Get(direction);
  if (!m || !d) return std::nullopt;
  return css::WritingContext{m->Text(), d->Text()};
}

const ComputedStyle& ComputedStyle::Root() const { return parent_ ? parent_->Root() : *this; }

std::optional<double> ComputedStyle::FontSize() const {
  const std::optional<Value> size = Get(FontSizeProperty());
  if (!size || size->kind != Value::Kind::Dimension || size->unit != Unit::Px) return std::nullopt;
  return size->number;
}

std::string ComputedStyle::Declaration(PropertyId property) const {
  const Declared* declared = Winner(property);
  if (!declared) return parent_ && Definition(property).inherited ? "(inherited) " + parent_->Declaration(property) : "(initial)";
  if (declared->shorthand != kNoProperty) return std::string("(") + Definition(declared->shorthand).name + " with var) " + declared->value.Text().substr(0, 50);
  return declared->value.Text().substr(0, 60);
}

std::optional<Value> ComputedStyle::Get(PropertyId property) const {
  const auto below = [](const std::pair<PropertyId, std::optional<Value>>& entry, PropertyId p) { return entry.first < p; };
  const auto at = std::lower_bound(computed_.begin(), computed_.end(), property, below);
  if (at != computed_.end() && at->first == property) return at->second;
  const std::optional<Value> value = Work(property);
  // (Working it out may have asked for others, and put them in.)
  computed_.insert(std::lower_bound(computed_.begin(), computed_.end(), property, below), {property, value});
  return value;
}

std::optional<Value> ComputedStyle::Work(PropertyId property) const {
  const css::PropertyDefinition& definition = Definition(property);
  if (css::IsLogicalProperty(definition.name)) {
    // It computes to what the physical one it is here computes to.
    const std::optional<css::WritingContext> writing = Writing();
    if (!writing) return std::nullopt;
    const PropertyId physical = PropertyIdOf(css::PhysicalOf(definition.name, *writing));
    return physical == kNoProperty ? std::nullopt : Get(physical);
  }
  if (hasLogical_ && css::HasLogicalCounterparts(definition.name) && !Writing()) return std::nullopt;
  const Declared* declared = Winner(property);
  Declared moving;
  const auto animated = std::lower_bound(animated_.begin(), animated_.end(), property, [](const Animated& a, PropertyId p) { return a.property < p; });
  if (animated != animated_.end() && animated->property == property) {
    moving.property = property;
    moving.value = animated->value;
    declared = &moving;
  }
  Value specified;
  if (declared) {
    specified = declared->value;
    if (specified.kind == Value::Kind::Pending) {
      std::vector<std::string> visiting;
      bool unknown = false;
      std::optional<css::ComponentValues> substituted = Substitute(*specified.tokens, visiting, unknown);
      if (unknown) return std::nullopt;
      if (substituted && declared->shorthand != kNoProperty) {
        // (The shorthand is read once its variables are in, and this longhand taken from what it comes to.)
        std::vector<css::Longhand> longhands;
        css::ExpandDeclaration(Definition(declared->shorthand).name, css::SerializeValue(*substituted), longhands);
        const auto mine = std::find_if(longhands.begin(), longhands.end(), [&](const css::Longhand& l) { return l.name == Definition(declared->property).name; });
        if (mine == longhands.end()) substituted.reset();
        else substituted = css::ParseComponentValues(mine->value);
      }
      specified = substituted ? ParseValue(property, *substituted) : Value();
      // (Not a value of the property once the variables are in: it is as if it were not declared.)
      if (!specified.Valid()) declared = nullptr;
      else if (specified.kind == Value::Kind::Pending) return std::nullopt;
    }
  }
  const std::string wide = declared && specified.kind == Value::Kind::Wide ? KeywordText(specified.keyword) : std::string();
  if (wide == "revert" || wide == "revert-layer" || wide == "revert-rule") return std::nullopt;  // (not yet)
  if (wide == "inherit" || ((!declared || wide == "unset") && definition.inherited)) return Inherited(property);
  if (!declared || !wide.empty()) return Initial(property);
  return Computed(property, specified, declared->base.str());
}

std::optional<Value> ComputedStyle::ColorValue(PropertyId property, const Value& specified) const {
  if (specified.kind != Value::Kind::Color && specified.kind != Value::Kind::Keyword) return std::nullopt;
  const std::string text = specified.Text();
  if (text == "none" || text == "auto" || text.starts_with("context-")) return specified;
  static const PropertyId color = PropertyIdOf("color"), scheme = PropertyIdOf("color-scheme");
  if (const std::optional<Value> used = Get(scheme); !used || used->Text() != "normal") return std::nullopt;  // (dark schemes: not yet)
  std::string current = "rgb(0, 0, 0)";
  if (text == "currentcolor") {
    // (For color itself it is the color above.)
    const std::optional<Value> own = property == color ? (parent_ ? parent_->Get(color) : std::optional<Value>(Word("canvastext"))) : Get(color);
    if (!own) return std::nullopt;
    if (property == color && !parent_) return ColorValue(property, Word("canvastext"));
    return own;
  }
  const css::ComponentValues values = css::ParseComponentValues(text);
  if (values.empty()) return std::nullopt;
  const std::optional<css::ComponentValue> computed = css::ComputeColor(values[0], current, "light");
  if (!computed) return std::nullopt;
  Value out;
  out.kind = Value::Kind::Other;
  out.tokens = std::make_shared<const css::ComponentValues>(css::ComponentValues{*computed});
  return out;
}

std::optional<Value> ComputedStyle::Computed(PropertyId property, const Value& specified, const std::string& base) const {
  const css::PropertyDefinition& definition = Definition(property);
  const std::string_view name = definition.name;
  const bool fontSize = property == FontSizeProperty();
  if (IsColorProperty(definition) && (specified.kind == Value::Kind::Color || specified.kind == Value::Kind::Keyword)) return ColorValue(property, specified);
  if (name == "font-weight") {
    if (specified.kind == Value::Kind::Number) return specified;
    if (specified.kind != Value::Kind::Keyword) return std::nullopt;
    const std::string& word = KeywordText(specified.keyword);
    if (word == "normal") return Number(400);
    if (word == "bold") return Number(700);
    const std::optional<Value> above = parent_ ? parent_->Get(property) : std::optional<Value>(Number(400));
    if (!above || above->kind != Value::Kind::Number) return std::nullopt;
    const double w = above->number;
    if (word == "bolder") return Number(w < 350 ? 400 : w < 550 ? 700 : w < 900 ? 900 : w);
    if (word == "lighter") return Number(w < 100 ? w : w < 550 ? 100 : w < 750 ? 400 : 700);
    return std::nullopt;
  }
  if (name == "font-width") {
    if (specified.kind == Value::Kind::Percentage) return specified;
    if (specified.kind != Value::Kind::Keyword) return std::nullopt;
    static const std::pair<const char*, double> kWidths[] = {{"ultra-condensed", 50}, {"extra-condensed", 62.5}, {"condensed", 75}, {"semi-condensed", 87.5}, {"normal", 100},
                                                            {"semi-expanded", 112.5}, {"expanded", 125}, {"extra-expanded", 150}, {"ultra-expanded", 200}};
    for (const auto& [word, percent] : kWidths) {
      if (KeywordText(specified.keyword) == word) return Percent(percent);
    }
    return std::nullopt;
  }
  if (IsLineWidth(name)) {
    const std::string styleName = std::string(name.substr(0, name.size() - 5)) + "style";
    const PropertyId styleId = PropertyIdOf(styleName);
    if (styleId == kNoProperty) return std::nullopt;
    const std::optional<Value> style = Get(styleId);
    if (!style) return std::nullopt;
    const std::string drawn = style->Text();
    if (drawn == "none" || drawn == "hidden") return Pixels(0);
    if (specified.kind == Value::Kind::Keyword) {
      const std::string& word = KeywordText(specified.keyword);
      if (word == "thin") return Pixels(1);
      if (word == "medium") return Pixels(3);
      if (word == "thick") return Pixels(5);
      return std::nullopt;
    }
    // (A width is snapped to whole device pixels: only the whole ones are given for now.)
    if (specified.kind != Value::Kind::Dimension || specified.unit != Unit::Px || specified.number != static_cast<double>(static_cast<long>(specified.number))) return std::nullopt;
    return specified;
  }
  if (name == "line-height" && specified.kind == Value::Kind::Percentage) {
    const std::optional<double> size = FontSize();
    return size ? std::optional<Value>(Pixels(*size * specified.number / 100)) : std::nullopt;
  }
  switch (specified.kind) {
    case Value::Kind::Keyword:
      if (fontSize) {
        const std::string& word = KeywordText(specified.keyword);
        if (const double size = FontSizeKeyword(word); size > 0) return Pixels(size);
        const std::optional<double> above = parent_ ? parent_->FontSize() : std::optional<double>(16);
        if (!above || (word != "larger" && word != "smaller")) return std::nullopt;
        return Pixels(word == "larger" ? *above * 1.2 : *above / 1.2);
      }
      return specified;
    case Value::Kind::Number:
      return Matched(property, specified, base);
    case Value::Kind::Percentage: {
      if (!fontSize) return specified;
      const std::optional<double> above = parent_ ? parent_->FontSize() : std::optional<double>(16);
      if (!above) return std::nullopt;
      return Pixels(*above * specified.number / 100);
    }
    case Value::Kind::Dimension: {
      if (specified.unit == Unit::Px) return specified;
      if (specified.unit == Unit::Em) {
        const std::optional<double> size = fontSize ? (parent_ ? parent_->FontSize() : std::optional<double>(16)) : FontSize();
        return size ? std::optional<Value>(Pixels(specified.number * *size)) : std::nullopt;
      }
      return Matched(property, specified, base);
    }
    case Value::Kind::Color:
      return specified;
    case Value::Kind::Other:
      return Matched(property, specified, base);
    case Value::Kind::Invalid:
    case Value::Kind::Wide:
    case Value::Kind::Pending:
      return std::nullopt;
  }
  return std::nullopt;
}

}  // namespace solar::style
