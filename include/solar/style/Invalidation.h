/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

#include "solar/css/Selectors.h"

namespace solar::style {

// What a change to one element can make another match, or no longer match: read off the selectors of the rules.
class Invalidation {
 public:
  enum Reach : uint8_t {
    kSelf = 1,
    kBelow = 2,     // what is under it
    kSiblings = 4,  // the siblings after it, and what is under them
    kAll = 8,       // anywhere
  };

  void Add(const css::ComplexSelector& selector);
  // A selector whose subject is not where its other compounds are looked for (::slotted(), ::part()): what is before the end of it reaches anywhere.
  void AddReaching(const css::ComplexSelector& head);
  void Merge(const Invalidation& other);

  uint8_t OfClass(std::string_view name) const { return Of(classes_, name); }
  uint8_t OfId(std::string_view name) const { return Of(ids_, name); }
  uint8_t OfAttribute(std::string_view name) const { return Of(attributes_, name); }
  uint8_t OfState() const { return state_; }       // a pseudo-class of the element
  uint8_t OfChildren() const { return children_; }  // children put in or taken out: what the siblings are of each other
  uint8_t OfEmpty() const { return empty_; }

 private:
  using Names = std::unordered_map<std::string, uint8_t>;  // by the name in lower case
  static uint8_t Of(const Names& names, std::string_view name);
  static void Note(Names& names, std::string_view name, uint8_t reach);
  void Walk(const css::ComplexSelector& selector, uint8_t outer);
  void Simple(const css::SimpleSelector& simple, uint8_t reach);

  Names classes_, ids_, attributes_;
  uint8_t state_ = 0, children_ = 0, empty_ = 0;
};

}  // namespace solar::style
