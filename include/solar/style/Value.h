/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "solar/css/Properties.h"
#include "solar/css/Syntax.h"

// The style engine (it replaces src/css/Style.cpp piece by piece). Its first rule: the text of a value is read once, when it is declared; what is computed, kept and handed
// to layout after that is the typed value.
namespace solar::style {

// A property by its place in css::kPropertyDefinitions.
using PropertyId = uint16_t;
inline constexpr PropertyId kNoProperty = 0xFFFF;
PropertyId PropertyIdOf(std::string_view name);  // aliases give the property they are another name of
const css::PropertyDefinition& Definition(PropertyId id);

// A word of a value (auto, block, solid), by number: one for the whole process.
using Keyword = uint16_t;
Keyword KeywordOf(std::string_view word);
const std::string& KeywordText(Keyword keyword);

enum class Unit : uint8_t {
  Px, Em, Rem, Ex, Rex, Ch, Rch, Cap, Rcap, Ic, Ric, Lh, Rlh, Vw, Vh, Vi, Vb, Vmin, Vmax, Svw, Svh, Svi, Svb, Svmin, Svmax, Lvw, Lvh, Lvi, Lvb, Lvmin, Lvmax,
  Dvw, Dvh, Dvi, Dvb, Dvmin, Dvmax, Cqw, Cqh, Cqi, Cqb, Cqmin, Cqmax, Cm, Mm, Q, In, Pt, Pc, Deg, Grad, Rad, Turn, S, Ms, Hz, Khz, Dpi, Dpcm, Dppx, X, Fr,
  Count,
};
const char* UnitText(Unit unit);

class Value {
 public:
  enum class Kind : uint8_t {
    Invalid,     // not in the language of the property
    Wide,        // initial, inherit, unset, revert, revert-layer: `keyword`
    Keyword,     // `keyword`
    Number,      // `number`
    Percentage,  // `number`
    Dimension,   // `number` of `unit`
    Color,       // an sRGB color with channels of whole numbers: `rgba` (0xRRGGBBAA, the alpha in 1/255ths) and `number` the alpha as written
    Pending,     // has var(), env() or attr(): `tokens`, as declared, to be parsed when they are known
    Other,       // everything not typed yet (lists, functions, calculations, strings): `tokens`, normalized
  };

  Kind kind = Kind::Invalid;
  Unit unit = Unit::Px;
  style::Keyword keyword = 0;
  uint32_t rgba = 0;
  double number = 0;
  std::shared_ptr<const css::ComponentValues> tokens;

  bool Valid() const { return kind != Kind::Invalid; }
  // The text of the specified value, as CSSOM gives it.
  std::string Text() const;
};

// The value a declaration of the longhand has (without !important).
Value ParseValue(PropertyId property, const css::ComponentValues& values);

}  // namespace solar::style
