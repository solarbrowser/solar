/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Value.h"

#include <cmath>
#include <deque>
#include <unordered_map>
#include <vector>

#include "solar/css/Values.h"

namespace solar::style {

namespace {

using css::ComponentValue;
using css::ComponentValues;
using T = css::Token::Type;

constexpr const char* kUnits[] = {
    "px", "em", "rem", "ex", "rex", "ch", "rch", "cap", "rcap", "ic", "ric", "lh", "rlh", "vw", "vh", "vi", "vb", "vmin", "vmax", "svw", "svh", "svi", "svb", "svmin", "svmax",
    "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax", "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax", "cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax", "cm", "mm", "q", "in", "pt", "pc",
    "deg", "grad", "rad", "turn", "s", "ms", "hz", "khz", "dpi", "dpcm", "dppx", "x", "fr"};
static_assert(sizeof(kUnits) / sizeof(kUnits[0]) == static_cast<size_t>(Unit::Count));

struct Words {
  std::deque<std::string> text{""};  // (a deque: what is handed out stays where it is)
  std::unordered_map<std::string_view, style::Keyword> numbers;
};
Words& AllWords() {
  static Words words;
  return words;
}

std::string ColorText(uint32_t rgba, double alpha) {
  const std::string channels = std::to_string(rgba >> 24) + ", " + std::to_string((rgba >> 16) & 0xFF) + ", " + std::to_string((rgba >> 8) & 0xFF);
  if (alpha == 1) return "rgb(" + channels + ")";
  return "rgba(" + channels + ", " + css::FormatNumber(alpha) + ")";
}

// rgb(r, g, b) and rgba(r, g, b, a) with whole channels, as the normalized form of the legacy colors is.
bool ReadColor(const ComponentValue& function, Value& out) {
  if (function.kind != ComponentValue::Kind::Function) return false;
  double channels[4] = {0, 0, 0, 1};
  size_t n = 0;
  for (const ComponentValue& part : function.children) {
    if (part.IsWhitespace() || part.IsToken(T::Comma)) continue;
    if (n >= 4 || !part.IsToken(T::Number)) return false;
    channels[n++] = part.token.number;
  }
  if (n < 3) return false;
  for (size_t i = 0; i < 3; ++i) {
    if (channels[i] < 0 || channels[i] > 255 || channels[i] != std::floor(channels[i])) return false;
  }
  if (channels[3] < 0 || channels[3] > 1) return false;
  out.kind = Value::Kind::Color;
  out.rgba = static_cast<uint32_t>(channels[0]) << 24 | static_cast<uint32_t>(channels[1]) << 16 | static_cast<uint32_t>(channels[2]) << 8 | static_cast<uint32_t>(std::lround(channels[3] * 255));
  out.number = channels[3];
  return true;
}

// The typed form of a normalized value of one part; false where there is none.
bool ReadSingle(const ComponentValue& value, Value& out) {
  if (value.kind == ComponentValue::Kind::Function) return ReadColor(value, out);
  if (value.kind != ComponentValue::Kind::Token) return false;
  switch (value.token.type) {
    case T::Ident:
      out.kind = Value::Kind::Keyword;
      out.keyword = KeywordOf(value.token.value);
      return true;
    case T::Number:
      out.kind = Value::Kind::Number;
      out.number = value.token.number;
      return true;
    case T::Percentage:
      out.kind = Value::Kind::Percentage;
      out.number = value.token.number;
      return true;
    case T::Dimension: {
      std::string unit = value.token.value;
      for (char& c : unit) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
      }
      for (size_t i = 0; i < static_cast<size_t>(Unit::Count); ++i) {
        if (unit != kUnits[i]) continue;
        out.kind = Value::Kind::Dimension;
        out.unit = static_cast<Unit>(i);
        out.number = value.token.number;
        return true;
      }
      return false;
    }
    default:
      return false;
  }
}

}  // namespace

PropertyId PropertyIdOf(std::string_view name) {
  const css::PropertyDefinition* definition = css::FindProperty(name);
  return definition ? static_cast<PropertyId>(definition - css::kPropertyDefinitions) : kNoProperty;
}

const css::PropertyDefinition& Definition(PropertyId id) { return css::kPropertyDefinitions[id]; }

Keyword KeywordOf(std::string_view word) {
  Words& words = AllWords();
  if (word.empty()) return 0;
  const auto found = words.numbers.find(word);
  if (found != words.numbers.end()) return found->second;
  if (words.text.size() >= 0xFFFF) return 0;
  const auto number = static_cast<Keyword>(words.text.size());
  words.text.emplace_back(word);
  words.numbers.emplace(words.text.back(), number);
  return number;
}

const std::string& KeywordText(Keyword keyword) { return AllWords().text[keyword]; }

const char* UnitText(Unit unit) { return kUnits[static_cast<size_t>(unit)]; }

std::string Value::Text() const {
  switch (kind) {
    case Kind::Invalid: return "";
    case Kind::Wide:
    case Kind::Keyword: return KeywordText(keyword);
    case Kind::Number: return css::FormatNumber(number);
    case Kind::Percentage: return css::FormatNumber(number) + "%";
    case Kind::Dimension: return css::FormatNumber(number) + UnitText(unit);
    case Kind::Color: return ColorText(rgba, number);
    case Kind::Pending:
    case Kind::Other: return css::SerializeValue(*tokens);
  }
  return "";
}

Value ParseValue(PropertyId property, const ComponentValues& values) {
  Value out;
  if (property == kNoProperty) return out;
  size_t first = 0, last = values.size();
  while (first < last && values[first].IsWhitespace()) ++first;
  while (last > first && values[last - 1].IsWhitespace()) --last;
  if (first == last) return out;
  const ComponentValues trimmed(values.begin() + static_cast<std::ptrdiff_t>(first), values.begin() + static_cast<std::ptrdiff_t>(last));
  if (css::ContainsSubstitution(trimmed)) {
    out.kind = Value::Kind::Pending;
    out.tokens = std::make_shared<const ComponentValues>(trimmed);
    return out;
  }
  if (css::IsCssWideKeyword(trimmed)) {
    std::string word = trimmed[0].token.value;
    for (char& c : word) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    out.kind = Value::Kind::Wide;
    out.keyword = KeywordOf(word);
    return out;
  }
  css::ValueMatch match;
  if (!css::MatchPropertyValue(Definition(property), trimmed, match)) return out;
  // (Typed only where the typed value says the same, to the letter, as what it was read from: CSSOM gives it back.)
  if (match.normalized.size() == 1 && ReadSingle(match.normalized[0], out) && out.Text() == css::SerializeValue(match.normalized)) return out;
  out = Value();
  out.kind = Value::Kind::Other;
  out.tokens = std::make_shared<const ComponentValues>(std::move(match.normalized));
  return out;
}

}  // namespace solar::style
