/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "solar/style/Block.h"
#include "solar/style/Cascade.h"
#include "solar/css/Logical.h"
#include "solar/css/Registry.h"
#include "solar/css/Values.h"

namespace solar::style {

// The computed style of an element: what won the cascade for it, and the style of the element it inherits from. A property is worked out from the typed values when it is asked;
// what is not worked out yet answers nothing, rather than something else than the old engine says.
// What an animation gives an element for a property, over what is declared. (The animations leave out what is !important and not theirs to change.)
struct Animated {
  PropertyId property = kNoProperty;
  Value value;
};

struct Won {
  const Declared* declared = nullptr;  // (in a block the Winners hold)
  PropertyId property = kNoProperty;
  // Where its precedence stands among the winners (the greater wins): what a logical property and the physical one it is here are told apart by. Given only where
  // a logical property is among them: 0 for all otherwise.
  uint16_t rank = 0;
};

// What won the cascade for an element: the declarations by property (sorted) and the custom properties (by name, sorted). It does not change once made and is one
// for all the styles it came out the same for, whatever they inherit from: a list of a thousand items has one, and a theme that is switched makes none.
struct Winners {
  std::vector<Won> list;
  std::vector<CustomDeclared> custom;
  std::vector<std::shared_ptr<const Block>> blocks;  // where `list` points into
  // What is found once of them.
  bool containerUnits = false, viewportUnits = false, pending = false, asksParent = false, logical = false, customContainer = false, customViewport = false;
  bool animating = false;  // a property of animations or of transitions is among them
  void Find();  // ... that
};

// Whether a value has a container query unit in it.
bool UsesContainerUnits(const Value& value);
bool UsesContainerUnits(const css::ComponentValues& values);
// Whether a value has a viewport unit (vw, svh, dvmin, ...): what is made of it changes with the window.
bool UsesViewportUnits(const Value& value);
bool UsesViewportUnits(const css::ComponentValues& values);
// The size of the font a keyword of font-size stands for; negative for another word.
double FontSizeKeyword(const std::string& word);
// A computed box-shadow or text-shadow in its one form: the color first (the current one where none is given), then `lengths` lengths.
std::string NormalizeShadows(const std::string& text, size_t lengths, const std::string& currentColor);

// What values come from outside the document.
struct Environment {
  double viewportWidth = 800, viewportHeight = 600;
  bool prefersDark = false;
  // Of the nearest size container of the element, for a style with container query units; -1 where there is none, or the style has no such unit.
  double containerWidth = -1, containerHeight = -1;
  bool containerVertical = false;
  bool legend = false;  // the element is a fieldset's legend, which is block-level whatever its display says
  std::string metaScheme;  // what <meta name=color-scheme> says
  // The registered custom properties of the document (@property, CSS.registerProperty), by name; null where there are none. One list until they change.
  std::shared_ptr<const std::map<std::string, css::RegisteredProperty>> registered;
};

// attr() is worked out from the attributes of an element, which a style shared by many elements does not know: while one of these is there, what is asked of a
// style on this thread is asked for that element (the one a pseudo-element is of), and what comes from its attributes is not kept in the style.
struct AttrElementScope {
  explicit AttrElementScope(const dom::Element* element);
  ~AttrElementScope();
  const dom::Element* previous;
};

class ComputedStyle {
 public:
  // (`animated` by property, sorted.) One environment for the styles that have the same.
  ComputedStyle(std::shared_ptr<const Winners> winners, std::shared_ptr<const ComputedStyle> parent, std::shared_ptr<const Environment> environment, std::vector<Animated> animated = {});

  // Worked out when first asked for, and kept.
  std::optional<Value> Get(PropertyId property) const;
  // What is declared for the property, for the compare mode to say why it was not worked out.
  std::string Declaration(PropertyId property) const;
  const std::vector<Won>& Winners() const { return made_->list; }
  const std::vector<CustomDeclared>& CustomWinners() const { return made_->custom; }
  bool DeclaresAnimating() const { return made_->animating; }
  const std::shared_ptr<const style::Winners>& From() const { return made_; }
  const std::shared_ptr<const ComputedStyle>& Parent() const { return parent_; }
  const Environment& MadeIn() const { return *environment_; }
  const std::vector<Animated>& FromAnimations() const { return animated_; }
  bool Moving() const { return !animated_.empty(); }  // an animation gives it values
  // The style as it is without what animations give, to it or to those above: `self` where none does.
  static std::shared_ptr<const ComputedStyle> Still(const std::shared_ptr<const ComputedStyle>& self);
  // Whether what is made of it is the same for every element that has it: false where a value asks the element (attr()), its font (ex, ch, lh) or its containers.
  bool Shareable() const;
  // Whether a custom property here or above has a container query unit: a var() may bring one in.
  bool CustomsAskContainer() const { return containerCustom_; }
  // Whether it takes from the parent what is not inherited (`inherit`): another parent style is then another style, whatever changed.
  bool AsksParent() const { return asksParent_; }
  // Whether it was made with the size of a container: found once, as it is made.
  bool Contained() const { return contained_; }
  // Whether what is made of it can change with the size of the viewport: a viewport unit of its own, a var() under a custom that has one, or what animations give.
  bool Viewported() const { return viewported_; }
  // What the animation engine made of the style once (the parameters of its transitions): kept with the style, which many elements share.
  mutable std::shared_ptr<const void> animationMemo;
  // Whether animation-name is other than none or a transition time is not zero, as the transitions and animations ask it of each element they walk over
  // (-1: not asked yet). Most elements share their style with many others, and the texts of its three values were made for each of them.
  mutable int8_t asksForAnimation = -1;
  // What the painter read of the style as text (borders, corners, shadow, outline): kept with the style like the above, so that a list made again after a
  // change does not read them again for every box whose style did not change.
  mutable std::shared_ptr<void> paintMemo;
  // The computed value of a custom property as text, "" where it has none; none where it is not worked out yet.
  std::optional<std::string> CustomText(const std::string& name) const;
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
  // The value `tokens` has as one of the registered property's syntax; none where it is not one.
  std::optional<css::ComponentValues> Typed(const css::RegisteredProperty& registration, const css::ComponentValues& tokens, bool& unknown) const;
  // What lengths and colors in a value are worked out against; false where something it uses is not known (`fontSize`: in font-size itself).
  bool ContextFor(const css::ComponentValues& values, bool fontSize, bool color, css::ComputeContext& out) const;
  std::optional<css::ComponentValues> Substitute(const css::ComponentValues& tokens, std::vector<std::string>& visiting, bool& unknown) const;
  std::optional<Value> Computed(PropertyId property, const Value& specified, const std::string& base) const;
  std::optional<Value> ColorValue(PropertyId property, const Value& specified) const;
  // "light" or "dark": which of them system colors and light-dark() are here; none where color-scheme is not known.
  std::optional<std::string> UsedScheme() const;
  // A value read by the grammar of its property, with the relative units and the colors in it worked out.
  std::optional<Value> Matched(PropertyId property, const Value& specified, const std::string& base) const;

  std::optional<css::WritingContext> Writing() const;

  mutable std::vector<std::pair<PropertyId, std::optional<Value>>> computed_;  // by property
  mutable std::vector<std::pair<std::string, std::optional<css::ComponentValues>>> substituted_;  // the custom properties declared here that were asked for
  std::vector<Animated> animated_;
  mutable int8_t shareable_ = -1;
  mutable std::shared_ptr<const ComputedStyle> still_;
  bool containerCustom_ = false;
  bool asksParent_ = false;
  bool contained_ = false;
  bool viewportCustom_ = false;
  bool viewported_ = false;
  mutable bool sizing_ = false;    // font-size is being worked out: what stands on it can not be asked for
  mutable bool coloring_ = false;  // color is: currentcolor in it is the color above
  std::shared_ptr<const Environment> environment_;
  std::shared_ptr<const style::Winners> made_;
  std::shared_ptr<const ComputedStyle> parent_;
};

}  // namespace solar::style
