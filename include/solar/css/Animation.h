/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <map>
#include <optional>
#include <string>

#include "solar/dom/Node.h"

// Animation (https://drafts.csswg.org/css-values/#combining-values, web-animations-1): the values animations give to properties,
// which come over the declared ones in the cascade, and how two values of a property are combined.
namespace solar::css {

using AnimatedValues = std::map<std::string, std::string>;

// The values (longhand → text) animations give the element's pseudo-element ("" for the element). Replaces what was there;
// an empty map takes them away. Computed styles are made again.
// `probe`: the values are there only while something of the style is worked out, and are given back: that is no change to lay out or draw.
void SetAnimatedValues(dom::Element* element, const std::string& pseudo, AnimatedValues values, bool probe = false);
// Layout looked at the containers while the animations that were new since the last time were running: whether it found one of another size than the styles were made with.
void NoteSizingVerdict(bool containersChanged);
// The value of the property that animations give, or null; always null while suppressed.
const std::string* AnimatedValue(dom::Element* element, const std::string& pseudo, const std::string& property);
// Whether an animation has ever given the element, or one it inherits from, a value: where none has, the computed values with and without animations are the same.
// (One that had a value and lost it is not enough: some properties are given back without the style being made again.)
bool EverAnimated(const dom::Element* element);
// While suppressed computed styles are the ones without animations (the value an effect adds to or interpolates from).
void SuppressAnimatedValues(bool suppressed);
// Whether any element is being animated in a way that can change sizes (what a container query looks at).
bool AnyAnimationAffectsSizes();
bool AnimatedValuesSuppressed();
// While set, the style of that element (or its pseudo-element) is its starting style: the rules in @starting-style are in the cascade.
void SetStartingStyleElement(const dom::Element* element, const std::string& pseudo);
bool StartingStyleFor(const dom::Element* element, const std::string& pseudo);

// While one of these is alive, reading a computed style does not bring what animations give up to date first (the animations are
// themselves reading styles).
struct NoStyleFlush {
  NoStyleFlush();
  ~NoStyleFlush();
};
bool StyleFlushSuppressed();

// The value between two computed values of the property: `from` at 0, `to` at 1 (beyond that too, for easing that overshoots).
// Nothing if the two cannot be interpolated (the property is not animatable, or the values are of shapes that do not match).
std::optional<std::string> InterpolateValues(const std::string& property, const std::string& from, const std::string& to, double progress);
// `a` plus `b` (composite add), and `a` accumulated onto `b` (b is the underlying value, a the effect's, scaled by `count` times).
std::optional<std::string> AddValues(const std::string& property, const std::string& a, const std::string& b);
std::optional<std::string> ScaleValue(const std::string& property, const std::string& value, double factor);
// Whether values of the property interpolate (not only flip), and the distance between two values (for paced timing).
bool IsInterpolableProperty(const std::string& property);
// The value with its numbers clamped to what the property allows.
std::string ClampValue(const std::string& property, const std::string& value);

}  // namespace solar::css
