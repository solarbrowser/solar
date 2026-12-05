/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "solar/style/Block.h"
#include "solar/style/Cascade.h"
#include "solar/css/Logical.h"

namespace solar::style {

// The computed style of an element: what won the cascade for it, and the style of the element it inherits from. A property is worked out from the typed values when it is asked;
// what is not worked out yet answers nothing, rather than something else than the old engine says.
// What an animation gives an element for a property, over what is declared. (The animations leave out what is !important and not theirs to change.)
struct Animated {
  PropertyId property = kNoProperty;
  Value value;
};

struct Won {
  PropertyId property = kNoProperty;
  Declared declared;
  Precedence precedence;  // (what a logical property and the physical one it is here are told apart by)
};

// The size of the font a keyword of font-size stands for; negative for another word.
double FontSizeKeyword(const std::string& word);
// A computed box-shadow or text-shadow in its one form: the color first (the current one where none is given), then `lengths` lengths.
std::string NormalizeShadows(const std::string& text, size_t lengths, const std::string& currentColor);

// What values come from outside the document.
struct Environment {
  double viewportWidth = 800, viewportHeight = 600;
};

class ComputedStyle {
 public:
  // `winners` by property, sorted; `custom` the custom properties that won, by name, sorted.
  ComputedStyle(std::vector<Won> winners, std::vector<CustomDeclared> custom, std::shared_ptr<const ComputedStyle> parent, Environment environment = {}, std::vector<Animated> animated = {});  // (`animated` by property, sorted)

  // Worked out when first asked for, and kept.
  std::optional<Value> Get(PropertyId property) const;
  // What is declared for the property, for the compare mode to say why it was not worked out.
  std::string Declaration(PropertyId property) const;
  const std::vector<Won>& Winners() const { return winners_; }
  const std::vector<CustomDeclared>& CustomWinners() const { return custom_; }
  const std::shared_ptr<const ComputedStyle>& Parent() const { return parent_; }
  const Environment& MadeIn() const { return environment_; }
  // The size of the font in px, where it is known.
  std::optional<double> FontSize() const;

 private:
  std::optional<Value> Work(PropertyId property) const;
  const Won* Find(PropertyId property) const;
  const Declared* Winner(PropertyId property) const;
  const ComputedStyle& Root() const;
  std::optional<Value> Inherited(PropertyId property) const;
  std::optional<Value> Initial(PropertyId property) const;
  // The value of a custom property with its own var()s put in; none where there is none, `unknown` set where it is not worked out yet.
  std::optional<css::ComponentValues> Custom(const std::string& name, std::vector<std::string>& visiting, bool& unknown) const;
  // `tokens` with every var() put in; none where one has no value and no fallback.
  std::optional<css::ComponentValues> Substitute(const css::ComponentValues& tokens, std::vector<std::string>& visiting, bool& unknown) const;
  std::optional<Value> Computed(PropertyId property, const Value& specified, const std::string& base) const;
  std::optional<Value> ColorValue(PropertyId property, const Value& specified) const;
  // A value read by the grammar of its property, with the relative units and the colors in it worked out.
  std::optional<Value> Matched(PropertyId property, const Value& specified, const std::string& base) const;

  std::optional<css::WritingContext> Writing() const;

  mutable std::vector<std::pair<PropertyId, std::optional<Value>>> computed_;  // by property
  std::vector<Animated> animated_;
  bool hasLogical_ = false;
  Environment environment_;
  std::vector<Won> winners_;
  std::vector<CustomDeclared> custom_;
  std::shared_ptr<const ComputedStyle> parent_;
};

}  // namespace solar::style
