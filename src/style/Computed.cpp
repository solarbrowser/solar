/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Computed.h"

#include <algorithm>
#include <functional>
#include <unordered_map>

#include "solar/css/Color.h"
#include "solar/css/Logical.h"
#include "solar/css/Shorthands.h"
#include "solar/css/Syntax.h"
#include "solar/css/Values.h"
#include "solar/dom/Node.h"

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
  bool em = false, rem = false, currentColor = false, url = false, container = false, other = false;  // (other: of the font's own measures, the line's height, a container: not yet)
};

bool Plain(const css::ComponentValues& values) {
  return std::all_of(values.begin(), values.end(), [](const css::ComponentValue& value) {
    // (A position is kept as a group whose name is the one byte 1.)
    if (value.kind == css::ComponentValue::Kind::Function && (value.name.empty() || value.name == "\x01")) return Plain(value.children);
    if (value.kind != css::ComponentValue::Kind::Token) return false;
    const css::Token::Type type = value.token.type;
    return type == css::Token::Type::Percentage || type == css::Token::Type::Whitespace || type == css::Token::Type::Comma || (type == css::Token::Type::Dimension && value.token.value == "px");
  });
}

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
    static const std::string_view elsewhere[] = {"ex", "rex", "ch", "rch", "cap", "rcap", "ic", "ric", "lh", "rlh"};
    if (unit.starts_with("cq")) uses.container = true;
    if (unit == "em") uses.em = true;
    else if (unit == "rem") uses.rem = true;
    else if (std::find(std::begin(elsewhere), std::end(elsewhere), unit) != std::end(elsewhere)) uses.other = true;
  }
}

// What is asked of the name of a property each time one is worked out, found once for each.
struct Facts {
  std::vector<char> logical, counterpart;
  Facts() : logical(css::kPropertyDefinitionCount), counterpart(css::kPropertyDefinitionCount) {
    for (size_t i = 0; i < css::kPropertyDefinitionCount; ++i) {
      logical[i] = css::IsLogicalProperty(css::kPropertyDefinitions[i].name);
      counterpart[i] = css::HasLogicalCounterparts(css::kPropertyDefinitions[i].name);
    }
  }
};
const Facts& FactsOf() {
  static const Facts facts;
  return facts;
}

// The words that are colors of the scheme, or light-dark(), wherever they are in the values (asked without writing them out).
bool SaysSchemeColor(const css::ComponentValues& values) {
  static const std::string_view words[] = {"canvas", "text", "field", "button", "mark", "highlight", "accentcolor", "selecteditem", "light-dark"};
  const auto says = [](std::string_view text) {
    char low[64];
    const size_t n = std::min(text.size(), sizeof(low));
    for (size_t i = 0; i < n; ++i) low[i] = text[i] >= 'A' && text[i] <= 'Z' ? static_cast<char>(text[i] + 32) : text[i];
    const std::string_view lowered = text.size() <= sizeof(low) ? std::string_view(low, n) : text;
    return std::any_of(std::begin(words), std::end(words), [&](std::string_view word) { return lowered.find(word) != std::string_view::npos; });
  };
  for (const css::ComponentValue& value : values) {
    if (value.kind == css::ComponentValue::Kind::Function && says(value.name.str())) return true;
    if (value.kind != css::ComponentValue::Kind::Token) {
      if (SaysSchemeColor(value.children)) return true;
    } else if (value.token.type == css::Token::Type::Ident && says(value.token.value)) {
      return true;
    }
  }
  return false;
}

// Bytes of a key for one of the memos below.
template <class T>
void Put(std::string& key, const T& value) {
  key.append(reinterpret_cast<const char*>(&value), sizeof(value));
}
void PutText(std::string& key, std::string_view text) {
  Put(key, static_cast<uint32_t>(text.size()));
  key.append(text);
}

}  // namespace

bool UsesContainerUnits(const css::ComponentValues& values) {
  for (const css::ComponentValue& value : values) {
    if (value.kind != css::ComponentValue::Kind::Token) {
      if (UsesContainerUnits(value.children)) return true;
    } else if (value.token.type == css::Token::Type::Dimension && value.token.value.size() >= 3 && (value.token.value[0] == 'c' || value.token.value[0] == 'C') &&
               (value.token.value[1] == 'q' || value.token.value[1] == 'Q')) {
      return true;
    }
  }
  return false;
}

bool UsesViewportUnits(const css::ComponentValues& values) {
  for (const css::ComponentValue& value : values) {
    if (value.kind != css::ComponentValue::Kind::Token) {
      if (UsesViewportUnits(value.children)) return true;
    } else if (value.token.type == css::Token::Type::Dimension) {
      // (vw vh vi vb vmin vmax, and the same with s, l or d before them.)
      const std::string& unit = value.token.value;
      size_t at = 0;
      if (unit.size() >= 3 && (unit[0] | 0x20) != 'v') at = 1;
      if (unit.size() > at + 1 && (unit[at] | 0x20) == 'v') {
        const char next = unit[at + 1] | 0x20;
        if (next == 'w' || next == 'h' || next == 'i' || next == 'b' || next == 'm') return true;
      }
    }
  }
  return false;
}

bool UsesViewportUnits(const Value& value) {
  if (value.kind == Value::Kind::Dimension) return value.unit >= Unit::Vw && value.unit <= Unit::Dvmax;
  return value.tokens && UsesViewportUnits(*value.tokens);
}

bool UsesContainerUnits(const Value& value) {
  if (value.kind == Value::Kind::Dimension) return value.unit >= Unit::Cqw && value.unit <= Unit::Cqmax;
  return value.tokens && UsesContainerUnits(*value.tokens);
}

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

bool ComputedStyle::ContextFor(const css::ComponentValues& values, bool fontSize, bool color, css::ComputeContext& context) const {
  Uses uses;
  FindUses(values, uses);
  if (uses.other) return false;
  context.viewportWidth = environment_->viewportWidth;
  context.viewportHeight = environment_->viewportHeight;
  // (Without a container the units are of the small viewport.)
  context.containerWidth = environment_->containerWidth;
  context.containerHeight = environment_->containerHeight;
  context.containerVertical = environment_->containerVertical;
  // (In font-size itself an em, and a percentage, are of the size above.)
  if (uses.em || fontSize) {
    if (!fontSize && sizing_) return false;
    const std::optional<double> size = fontSize ? (parent_ ? parent_->FontSize() : std::optional<double>(16)) : FontSize();
    if (!size) return false;
    context.fontSize = *size;
  } else if (!sizing_) {
    if (const std::optional<double> size = FontSize()) context.fontSize = *size;
  }
  if (uses.rem) {
    if (!parent_ && sizing_) {
      context.rootFontSize = 16;
    } else {
      const std::optional<double> root = Root().FontSize();
      if (!root) return false;
      context.rootFontSize = *root;
    }
  }
  // (Looked for only for a value that may say one of them.)
  static const PropertyId schemeProperty = PropertyIdOf("color-scheme");
  if (schemeProperty != kNoProperty && SaysSchemeColor(values)) {
    const std::optional<std::string> scheme = UsedScheme();
    if (!scheme) return false;
    context.colorScheme = *scheme;
  }
  if (uses.currentColor || color) {
    static const PropertyId property = PropertyIdOf("color");
    const std::optional<Value> current = !coloring_ ? Get(property) : parent_ ? parent_->Get(property) : std::optional<Value>();
    if (!current) {
      if (!coloring_ || parent_) return false;
    } else {
      context.currentColor = current->Text();
    }
  }
  return true;
}

std::optional<Value> ComputedStyle::Matched(PropertyId property, const Value& specified, const std::string& base) const {
  const css::PropertyDefinition& definition = Definition(property);
  const std::string_view name = definition.name;
  const bool fontSize = property == FontSizeProperty();
  const css::ComponentValues values = specified.tokens ? *specified.tokens : css::ParseComponentValues(specified.Text());
  Uses uses;
  FindUses(values, uses);
  const bool shadow = name == "box-shadow" || name == "-webkit-box-shadow" || name == "text-shadow";
  css::ComputeContext context;
  if (!ContextFor(values, fontSize, shadow, context)) return std::nullopt;
  // What the grammar makes of a value of a property is settled by the tokens and what they are worked out against: the same is the case for every element of a
  // kind, and for every element once a variable of the theme changed. It is matched once, and the tokens of what comes out are one for all of them.
  struct Made {
    std::shared_ptr<const css::ComponentValues> from;  // (held, so that the address stays its)
    std::optional<Value> value;
  };
  static std::unordered_map<std::string, Made> memo;
  static std::string key;
  if (specified.tokens) {
    key.clear();
    Put(key, specified.tokens.get());
    Put(key, property);
    Put(key, context.fontSize);
    Put(key, context.rootFontSize);
    Put(key, context.viewportWidth);
    Put(key, context.viewportHeight);
    Put(key, context.containerWidth);
    Put(key, context.containerHeight);
    Put(key, context.containerVertical);
    PutText(key, context.colorScheme);
    PutText(key, context.currentColor);
    if (uses.url) PutText(key, base);
    if (const auto found = memo.find(key); found != memo.end()) return found->second.value;
  }
  // (The key is taken before the matching, which may come back here.)
  const std::string mine = specified.tokens ? key : std::string();
  const auto keep = [&](std::optional<Value> value) {
    if (specified.tokens) {
      if (memo.size() >= 8192) memo.clear();
      memo.emplace(mine, Made{specified.tokens, value});
    }
    return value;
  };
  css::ValueMatch match;
  css::SetValueBaseUrl(uses.url ? base : std::string());
  const bool matched = css::MatchPropertyValue(definition, values, match, &context);
  css::SetValueBaseUrl("");
  if (!matched) {
    // (Percentages and lengths in px are computed as they are: the grammar does not take every such value a second time, a position given in percentages.)
    if (!Plain(values)) return keep(std::nullopt);
    match.normalized = values;
  }
  static const std::string_view opacities[] = {"opacity", "shape-image-threshold", "fill-opacity", "stroke-opacity", "flood-opacity", "stop-opacity"};
  if (std::find(std::begin(opacities), std::end(opacities), name) != std::end(opacities) && match.normalized.size() == 1 && match.normalized[0].kind == css::ComponentValue::Kind::Token &&
      match.normalized[0].token.type == css::Token::Type::Number) {
    match.normalized[0].token.number = std::clamp(match.normalized[0].token.number, 0.0, 1.0);
  }
  // (A length alone is given as one: what stands on it, an em of the font's size, reads the number.)
  if (match.normalized.size() == 1 && match.normalized[0].kind == css::ComponentValue::Kind::Token && match.normalized[0].token.type == css::Token::Type::Dimension && match.normalized[0].token.value == "px") {
    return keep(Pixels(match.normalized[0].token.number));
  }
  Value out;
  out.kind = Value::Kind::Other;
  if (shadow) out.tokens = std::make_shared<const css::ComponentValues>(css::ParseComponentValues(NormalizeShadows(css::SerializeValue(match.normalized), name == "text-shadow" ? 3 : 4, context.currentColor)));
  else out.tokens = std::make_shared<const css::ComponentValues>(std::move(match.normalized));
  return keep(out);
}

namespace {

bool SaysInherit(const css::ComponentValues& values) {
  for (const css::ComponentValue& value : values) {
    if (value.kind != css::ComponentValue::Kind::Token ? SaysInherit(value.children) : Lowered(css::Serialize(css::ComponentValues{value})) == "inherit") return true;
  }
  return false;
}

bool TakesFromParent(PropertyId property, const Value& value) {
  static const Keyword inherit = KeywordOf("inherit");
  if (value.kind == Value::Kind::Wide) return value.keyword == inherit && !Definition(property).inherited;
  return value.kind == Value::Kind::Pending && value.tokens && SaysInherit(*value.tokens);
}

}  // namespace

void Winners::Find() {
  for (const Won& won : list) {
    const Value& value = won.declared->value;
    containerUnits = containerUnits || UsesContainerUnits(value);
    viewportUnits = viewportUnits || UsesViewportUnits(value);
    pending = pending || value.kind == Value::Kind::Pending;
    asksParent = asksParent || TakesFromParent(won.property, value);
    logical = logical || FactsOf().logical[won.property] != 0;
    if (!animating) {
      const std::string_view name = Definition(won.property).name;
      animating = name.starts_with("animation") || name.starts_with("transition");
    }
  }
  for (const CustomDeclared& each : custom) {
    customContainer = customContainer || UsesContainerUnits(*each.tokens);
    customViewport = customViewport || UsesViewportUnits(*each.tokens);
  }
}

ComputedStyle::ComputedStyle(std::shared_ptr<const style::Winners> winners, std::shared_ptr<const ComputedStyle> parent, std::shared_ptr<const Environment> environment, std::vector<Animated> animated)
    : animated_(std::move(animated)), environment_(std::move(environment)), made_(std::move(winners)), parent_(std::move(parent)) {
  containerCustom_ = (parent_ && parent_->containerCustom_) || made_->customContainer;
  // (One own custom with such a unit, or a var() under one that may bring it in, or the unit written out.)
  contained_ = made_->containerUnits || (containerCustom_ && made_->pending);
  viewportCustom_ = (parent_ && parent_->viewportCustom_) || made_->customViewport;
  viewported_ = !animated_.empty() || made_->viewportUnits || (viewportCustom_ && made_->pending);
  asksParent_ = made_->asksParent || std::any_of(animated_.begin(), animated_.end(), [](const Animated& each) { return TakesFromParent(each.property, each.value); });
}

std::optional<css::ComponentValues> ComputedStyle::Custom(const std::string& name, std::vector<std::string>& visiting, bool& unknown) const {
  const css::RegisteredProperty* registration = nullptr;
  if (environment_->registered) {
    const auto found = environment_->registered->find(name);
    if (found != environment_->registered->end()) registration = &found->second;
  }
  const bool inherits = !registration || registration->inherits;  // (one that is not registered always does)
  const auto initial = [&]() -> std::optional<css::ComponentValues> {
    if (!registration || !registration->initialValue) return std::nullopt;
    const css::ComponentValues tokens = css::ParseComponentValues(*registration->initialValue);
    return registration->universal() ? std::optional<css::ComponentValues>(tokens) : Typed(*registration, tokens, unknown);
  };
  // (What is above was worked out there, with a way of its own.)
  const auto above = [&]() -> std::optional<css::ComponentValues> {
    std::vector<std::string> theirs;
    return parent_ ? parent_->Custom(name, theirs, unknown) : initial();
  };
  const std::vector<CustomDeclared>& customs = made_->custom;
  const auto at = std::lower_bound(customs.begin(), customs.end(), name, [](const CustomDeclared& c, const std::string& n) { return c.name < n; });
  if (at == customs.end() || at->name != name) return inherits ? above() : initial();
  const css::ComponentValues& tokens = *at->tokens;
  if (css::IsCssWideKeyword(tokens)) {
    const std::string word = Lowered(css::Serialize(css::Trimmed(tokens)));
    if (word == "initial") return initial();
    if (word == "inherit") return above();
    if (word == "unset") return inherits ? above() : initial();
    unknown = true;  // (revert and its kind: not yet)
    return std::nullopt;
  }
  // (Kept for the next var() that names it: only what was asked for from outside, as one asked for on the way round a cycle is not what it is by itself.)
  const bool whole = visiting.empty();
  if (whole) {
    for (const auto& [kept, value] : substituted_) {
      if (kept == name) return value;
    }
  }
  // (One that comes to itself has no value.)
  if (std::find(visiting.begin(), visiting.end(), name) != visiting.end()) return std::nullopt;
  if (visiting.size() > 32) {
    unknown = true;
    return std::nullopt;
  }
  visiting.push_back(name);
  std::optional<css::ComponentValues> out = Substitute(tokens, visiting, unknown);
  if (out && registration && !registration->universal()) {
    out = Typed(*registration, *out, unknown);
    // (Not a value of its syntax once the variables are in: as unset.)
    if (!out && !unknown) out = inherits ? above() : initial();
  } else if (out) {
    out = css::Trimmed(*out);
  } else if (!unknown && registration) {
    out = inherits ? above() : initial();
  }
  visiting.pop_back();
  if (whole && !unknown) substituted_.emplace_back(name, out);
  return out;
}

std::optional<css::ComponentValues> ComputedStyle::Typed(const css::RegisteredProperty& registration, const css::ComponentValues& tokens, bool& unknown) const {
  css::ComputeContext context;
  if (!ContextFor(tokens, false, false, context)) {
    unknown = true;
    return std::nullopt;
  }
  css::ValueMatch match;
  if (!css::MatchSyntax(registration.matcherSyntax, css::Trimmed(tokens), match, &context)) return std::nullopt;
  // (The tokens of a length worked out keep the text they were written with: another property that takes the value through var() is given it as it is written out.)
  return css::ParseComponentValues(css::SerializeValue(match.normalized));
}

namespace {
// The element attr() reads (AttrElementScope), and how many values were read from one or could not be for want of one: a value that was is not kept in the style.
thread_local const dom::Element* t_attrElement = nullptr;
thread_local uint64_t t_attrTouched = 0;
}  // namespace

AttrElementScope::AttrElementScope(const dom::Element* element) : previous(t_attrElement) { t_attrElement = element; }
AttrElementScope::~AttrElementScope() { t_attrElement = previous; }

std::optional<css::ComponentValues> ComputedStyle::Substitute(const css::ComponentValues& tokens, std::vector<std::string>& visiting, bool& unknown) const {
  using Kind = css::ComponentValue::Kind;
  css::ComponentValues out;
  for (const css::ComponentValue& value : tokens) {
    if (value.kind == Kind::Token) {
      out.push_back(value);
      continue;
    }
    std::string function = value.kind == Kind::Function ? value.name.str() : std::string();
    for (char& c : function) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    if (function == "env") {
      // (The areas a screen keeps for itself are none here; another name has only its fallback.)
      size_t i = 0;
      while (i < value.children.size() && value.children[i].IsWhitespace()) ++i;
      if (i < value.children.size() && value.children[i].IsIdent() && value.children[i].token.value.starts_with("safe-area-inset-")) {
        const css::ComponentValues zero = css::ParseComponentValues("0px");
        out.insert(out.end(), zero.begin(), zero.end());
        continue;
      }
      while (i < value.children.size() && !value.children[i].IsToken(css::Token::Type::Comma)) ++i;
      if (i == value.children.size()) return std::nullopt;
      std::optional<css::ComponentValues> fallback = Substitute(css::ComponentValues(value.children.begin() + static_cast<std::ptrdiff_t>(i) + 1, value.children.end()), visiting, unknown);
      if (!fallback) return std::nullopt;
      out.insert(out.end(), fallback->begin(), fallback->end());
      continue;
    }
    if (function == "attr") {
      // (As the cascade of the old engine reads it: see Resolver::SubstituteValues. What is not read here, a type given by a syntax, is left to it.)
      ++t_attrTouched;
      if (!t_attrElement) {
        unknown = true;
        return std::nullopt;
      }
      css::ComponentValue head = value;
      if (css::ContainsSubstitution(value.children)) {
        size_t comma = value.children.size();
        for (size_t i = 0; i < value.children.size(); ++i) {
          if (value.children[i].IsToken(css::Token::Type::Comma)) {
            comma = i;
            break;
          }
        }
        std::optional<css::ComponentValues> before = Substitute(css::ComponentValues(value.children.begin(), value.children.begin() + static_cast<std::ptrdiff_t>(comma)), visiting, unknown);
        if (!before) return std::nullopt;
        head.children = std::move(*before);
        head.children.insert(head.children.end(), value.children.begin() + static_cast<std::ptrdiff_t>(comma), value.children.end());
      }
      css::AttrCall call;
      if (!css::ParseAttrCall(head, call)) return std::nullopt;
      if (call.type == css::AttrCall::Type::Syntax) {
        unknown = true;
        return std::nullopt;
      }
      const dom::Attr* attribute = nullptr;
      if (!call.hasNamespace) {
        attribute = call.anyNamespace ? t_attrElement->FindAttribute(call.name) : t_attrElement->FindAttribute("", call.name);
        if (!attribute && t_attrElement->namespaceUri == "http://www.w3.org/1999/xhtml") {
          std::string lower = call.name;
          for (char& c : lower) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
          }
          attribute = call.anyNamespace ? t_attrElement->FindAttribute(lower) : t_attrElement->FindAttribute("", lower);
        }
      }
      bool ok = false;
      if (attribute) {
        const std::string& text = attribute->Value();
        if (call.type == css::AttrCall::Type::Raw) {
          css::ComponentValue string;
          string.token.type = css::Token::Type::String;
          string.token.value = text;
          out.push_back(std::move(string));
          ok = true;
        } else {
          css::ComponentValues parsed = css::ParseComponentValues(text);
          while (!parsed.empty() && parsed.front().IsWhitespace()) parsed.erase(parsed.begin());
          while (!parsed.empty() && parsed.back().IsWhitespace()) parsed.pop_back();
          if (parsed.size() == 1 && parsed[0].IsToken(css::Token::Type::Number)) {
            css::ComponentValue number = parsed[0];
            if (call.type == css::AttrCall::Type::Unit) {
              number.token.type = call.unit == "%" ? css::Token::Type::Percentage : css::Token::Type::Dimension;
              if (call.unit != "%") number.token.value = call.unit;
            }
            out.push_back(std::move(number));
            ok = true;
          }
        }
      }
      if (ok) continue;
      if (call.hasFallback) {
        std::optional<css::ComponentValues> fallback = Substitute(call.fallback, visiting, unknown);
        if (!fallback) return std::nullopt;
        out.insert(out.end(), fallback->begin(), fallback->end());
        continue;
      }
      if (!call.explicitType || call.type == css::AttrCall::Type::Raw) {
        css::ComponentValue empty;
        empty.token.type = css::Token::Type::String;
        out.push_back(std::move(empty));
        continue;
      }
      return std::nullopt;
    }
    if (function == "if" || function.starts_with("--")) {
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
  // (A keyword that is no color, a number, a percentage or a length in px says the same everywhere; but a line's width is by its style, and a legend's display its own.)
  struct Kept {
    int8_t state = 0;  // 0: not looked at; 1: `value` is it everywhere; 2: it is not, `value` is as declared; 3: it is the word
    Value value;
  };
  static std::vector<Kept> kept(css::kPropertyDefinitionCount);
  Kept& known = kept[property];
  if (known.state == 1) return known.value;
  if (known.state == 0) {
    const css::PropertyDefinition& definition = Definition(property);
    const std::string_view name = definition.name;
    known.state = 2;
    const std::string initialText = css::InitialValueText(definition);
    const Value initial = initialText == "initial" ? Word("initial") : ParseValue(property, css::ParseComponentValues(initialText));
    known.value = initial;
    if (initialText == "initial") known.state = 3;
    const bool plain = initial.kind == Value::Kind::Keyword || initial.kind == Value::Kind::Number || initial.kind == Value::Kind::Percentage ||
                       (initial.kind == Value::Kind::Dimension && initial.unit == Unit::Px);
    if (plain && !IsColorProperty(definition) && !IsLineWidth(name) && name != "display" && name != "font-weight" && name != "font-width" && name != "line-height" &&
        !name.starts_with("grid-")) {
      if (const std::optional<Value> value = Computed(property, initial, std::string())) {
        known.value = *value;
        known.state = 1;
        return known.value;
      }
    }
  }
  // (An initial value given in words only stays the word.)
  if (known.state == 3) return known.value;
  return known.value.Valid() ? Computed(property, known.value, std::string()) : std::nullopt;
}

const Won* ComputedStyle::Find(PropertyId property) const {
  const std::vector<Won>& winners = made_->list;
  const auto at = std::lower_bound(winners.begin(), winners.end(), property, [](const Won& w, PropertyId p) { return w.property < p; });
  return at != winners.end() && at->property == property ? &*at : nullptr;
}

// What is declared for a property: what the cascade gave it, or a logical property that is this one here and beat that.
const Declared* ComputedStyle::Winner(PropertyId property) const {
  const Won* winner = Find(property);
  if (made_->logical && FactsOf().counterpart[property]) {
    const std::optional<css::WritingContext> writing = Writing();
    if (writing) {
      for (const std::string& logical : css::LogicalsOf(Definition(property).name, *writing)) {
        const Won* candidate = Find(PropertyIdOf(logical));
        if (candidate && (!winner || candidate->rank > winner->rank)) winner = candidate;
      }
    }
  }
  return winner ? winner->declared : nullptr;
}

std::optional<css::WritingContext> ComputedStyle::Writing() const {
  static const PropertyId mode = PropertyIdOf("writing-mode"), direction = PropertyIdOf("direction");
  const std::optional<Value> m = Get(mode), d = Get(direction);
  if (!m || !d) return std::nullopt;
  return css::WritingContext{m->Text(), d->Text()};
}

const ComputedStyle& ComputedStyle::Root() const { return parent_ ? parent_->Root() : *this; }

std::shared_ptr<const ComputedStyle> ComputedStyle::Still(const std::shared_ptr<const ComputedStyle>& self) {
  if (!self) return self;
  if (self->still_) return self->still_;
  const std::shared_ptr<const ComputedStyle> above = Still(self->parent_);
  if (above == self->parent_ && self->animated_.empty()) return self;
  self->still_ = std::make_shared<const ComputedStyle>(self->made_, above, self->environment_);
  return self->still_;
}

bool ComputedStyle::Shareable() const {
  if (shareable_ >= 0) return shareable_;
  const std::function<bool(const css::ComponentValues&)> asks = [&](const css::ComponentValues& values) {
    for (const css::ComponentValue& value : values) {
      if (value.kind != css::ComponentValue::Kind::Token) {
        if (value.kind == css::ComponentValue::Kind::Function && Lowered(value.name) == "attr") return true;
        if (asks(value.children)) return true;
      }
    }
    Uses uses;
    FindUses(values, uses);
    return uses.other;
  };
  bool good = !parent_ || parent_->Shareable();
  for (const Won& won : made_->list) {
    const Value& value = won.declared->value;
    if (!good) break;
    if (value.kind == Value::Kind::Dimension) good = value.unit == Unit::Px || value.unit == Unit::Em || value.unit == Unit::Rem || value.unit == Unit::S || value.unit == Unit::Ms || value.unit == Unit::Deg;
    else if (value.tokens) good = !asks(*value.tokens);
    if (good) good = !UsesContainerUnits(value);
  }
  for (const CustomDeclared& each : made_->custom) {
    if (good) good = !asks(*each.tokens);
  }
  shareable_ = good;
  return good;
}

std::optional<std::string> ComputedStyle::CustomText(const std::string& name) const {
  std::vector<std::string> visiting;
  bool unknown = false;
  const std::optional<css::ComponentValues> value = Custom(name, visiting, unknown);
  if (unknown) return std::nullopt;
  if (!value) return std::string();
  // (One of a registered syntax is written as a value is; another as its tokens were.)
  if (environment_->registered) {
    const auto found = environment_->registered->find(name);
    if (found != environment_->registered->end() && !found->second.universal()) return css::SerializeValue(css::Trimmed(*value));
  }
  return css::Serialize(css::Trimmed(*value));
}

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
  static const PropertyId color = PropertyIdOf("color");
  const bool outer = sizing_, outerColor = coloring_;
  sizing_ = sizing_ || property == FontSizeProperty();
  coloring_ = coloring_ || property == color;
  const uint64_t attrBefore = t_attrTouched;
  const std::optional<Value> value = Work(property);
  sizing_ = outer;
  coloring_ = outerColor;
  // (What came from an element's attributes, or could not for want of the element, is that element's, or the next one's to work out: not the style's to keep.)
  if (t_attrTouched != attrBefore) return value;
  // (Working it out may have asked for others, and put them in.)
  computed_.insert(std::lower_bound(computed_.begin(), computed_.end(), property, below), {property, value});
  return value;
}

std::optional<Value> ComputedStyle::Work(PropertyId property) const {
  const css::PropertyDefinition& definition = Definition(property);
  if (FactsOf().logical[property]) {
    // It computes to what the physical one it is here computes to.
    const std::optional<css::WritingContext> writing = Writing();
    if (!writing) return std::nullopt;
    const PropertyId physical = PropertyIdOf(css::PhysicalOf(definition.name, *writing));
    return physical == kNoProperty ? std::nullopt : Get(physical);
  }
  if (made_->logical && FactsOf().counterpart[property] && !Writing()) return std::nullopt;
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
      specified = Value();
      if (substituted) {
        // (A value once the variables are in is read once for each text it comes to: elements of a kind come to the same, and a shorthand was expanded and read
        // again for each longhand of it on each of them.)
        static std::unordered_map<std::string, Value> read;
        static std::string key;
        key.clear();
        Put(key, property);
        Put(key, declared->shorthand);
        const std::string text = css::SerializeValue(*substituted);
        key.append(text);
        if (const auto found = read.find(key); found != read.end()) {
          specified = found->second;
        } else {
          const std::string mine = key;
          if (declared->shorthand != kNoProperty) {
            // (The shorthand is read once its variables are in, and this longhand taken from what it comes to.)
            std::vector<css::Longhand> longhands;
            css::ExpandDeclaration(Definition(declared->shorthand).name, text, longhands);
            const auto longhand = std::find_if(longhands.begin(), longhands.end(), [&](const css::Longhand& l) { return l.name == Definition(declared->property).name; });
            if (longhand != longhands.end()) specified = ParseValue(property, css::ParseComponentValues(longhand->value));
          } else {
            specified = ParseValue(property, *substituted);
          }
          if (read.size() >= 8192) read.clear();
          read.emplace(mine, specified);
        }
      }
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

// Dark only for what says it can be dark (the color-scheme property, and where that says nothing the document's meta) when the user asks for dark, or can only be dark.
std::optional<std::string> ComputedStyle::UsedScheme() const {
  static const PropertyId property = PropertyIdOf("color-scheme");
  const std::optional<Value> value = Get(property);
  if (!value) return std::nullopt;
  std::string supported = value->Text();
  if (supported.empty() || supported == "normal") supported = environment_->metaScheme;
  const std::string words = " " + supported + " ";
  const bool dark = Contains(words, " dark "), light = Contains(words, " light ");
  return std::string(dark && (!light || environment_->prefersDark) ? "dark" : "light");
}

std::optional<Value> ComputedStyle::ColorValue(PropertyId property, const Value& specified) const {
  if (specified.kind != Value::Kind::Color && specified.kind != Value::Kind::Keyword) return std::nullopt;
  const std::string text = specified.Text();
  if (text == "none" || text == "auto" || text.starts_with("context-")) return specified;
  static const PropertyId color = PropertyIdOf("color");
  const std::optional<std::string> scheme = UsedScheme();
  if (!scheme) return std::nullopt;
  std::string current = "rgb(0, 0, 0)";
  if (text == "currentcolor") {
    // (For color itself it is the color above.)
    const std::optional<Value> own = property == color ? (parent_ ? parent_->Get(color) : std::optional<Value>(Word("canvastext"))) : Get(color);
    if (!own) return std::nullopt;
    if (property == color && !parent_) return ColorValue(property, Word("canvastext"));
    return own;
  }
  // (A color as it is written and the scheme settle what it comes to: the tokens of it, over a kilobyte for an rgb(), are one for every style that has it, and it
  // is parsed once.)
  static std::unordered_map<std::string, std::shared_ptr<const css::ComponentValues>> colors;
  const std::string key = *scheme + '\x1f' + text;
  Value out;
  out.kind = Value::Kind::Other;
  if (const auto found = colors.find(key); found != colors.end()) {
    out.tokens = found->second;
    return out;
  }
  const css::ComponentValues values = css::ParseComponentValues(text);
  if (values.empty()) return std::nullopt;
  const std::optional<css::ComponentValue> computed = css::ComputeColor(values[0], current, *scheme);
  if (!computed) return std::nullopt;
  out.tokens = std::make_shared<const css::ComponentValues>(css::ComponentValues{*computed});
  if (colors.size() >= 4096) colors.clear();
  colors.emplace(key, out.tokens);
  return out;
}

std::optional<Value> ComputedStyle::Computed(PropertyId property, const Value& specified, const std::string& base) const {
  const css::PropertyDefinition& definition = Definition(property);
  const std::string_view name = definition.name;
  const bool fontSize = property == FontSizeProperty();
  // The legend of a fieldset is blockified (https://html.spec.whatwg.org/multipage/rendering.html#fieldset-and-legend).
  if (name == "display" && environment_->legend && specified.kind == Value::Kind::Keyword) {
    const std::string& word = KeywordText(specified.keyword);
    if (word == "inline") return Word("block");
    if (word == "inline-block") return Word("flow-root");
    if (word == "inline-flex") return Word("flex");
    if (word == "inline-grid") return Word("grid");
    if (word == "inline-table") return Word("table");
  }
  // A subgrid is a grid container in a grid: elsewhere what it says of itself does not count. (The axis grid lanes run along has no lines to be a subgrid of.)
  if ((name == "grid-template-columns" || name == "grid-template-rows") && Lowered(specified.Text()).starts_with("subgrid")) {
    const auto text = [](const ComputedStyle* style, std::string_view property) -> std::string {
      const std::optional<Value> value = style ? style->Get(PropertyIdOf(property)) : std::nullopt;
      return value ? value->Text() : std::string();
    };
    const auto grid = [](const std::string& display) { return display == "grid" || display == "inline-grid" || display == "grid-lanes" || display == "inline-grid-lanes"; };
    if (grid(text(this, "display"))) {
      const std::string up = text(parent_.get(), "display");
      if (!grid(up)) return Word("none");
      if (up == "grid-lanes" || up == "inline-grid-lanes") {
        const std::string direction = text(parent_.get(), "grid-lanes-direction");
        const bool rows = direction.starts_with("row") ||
                          (direction.starts_with("normal") && text(parent_.get(), "grid-template-columns") == "none" && text(parent_.get(), "grid-template-rows") != "none");
        if ((name == "grid-template-columns") == rows) return Word("none");
      }
    }
  }
  // The reversals come in one order: fill-reverse, then track-reverse.
  if (name == "grid-lanes-direction" && specified.kind == Value::Kind::Other) {
    std::string base;
    bool fill = false, track = false;
    for (const css::ComponentValue& value : *specified.tokens) {
      if (!value.IsIdent()) continue;
      const std::string word = Lowered(value.token.value);
      if (word == "fill-reverse") fill = true;
      else if (word == "track-reverse") track = true;
      else base = word;
    }
    if (!base.empty()) {
      Value out;
      out.kind = Value::Kind::Other;
      out.tokens = std::make_shared<const css::ComponentValues>(css::ParseComponentValues(base + (fill ? " fill-reverse" : "") + (track ? " track-reverse" : "")));
      return out;
    }
  }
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
