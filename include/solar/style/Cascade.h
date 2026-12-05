/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "solar/css/Selectors.h"
#include "solar/style/Value.h"

namespace solar::style {

// Where a declaration stands in the cascade (https://drafts.csswg.org/css-cascade/#cascade-sort): the greater wins.
struct Precedence {
  int origin = 0;                 // user agent, author, author important, user agent important
  int context = 0;                // further out (::part()) is more, further in (::slotted()) less; the other way round when important
  int layer = 0;                  // already turned round for important declarations
  css::Specificity specificity;
  uint32_t proximity = UINT32_MAX;  // from the root of an @scope: nearer wins
  uint32_t order = 0;
  bool Beats(const Precedence& other) const;
};

// Of a declaration of a rule or a style attribute: `layer` is the rank of its layer (css's unlayered is the greatest), `order` counts the declarations as they come.
Precedence PrecedenceOf(bool author, bool important, bool attached, int layer, css::Specificity specificity, uint32_t order, uint32_t proximity = UINT32_MAX);
inline constexpr int kUnlayered = 0x3FFFFFFF;

// The declarations that win for an element, by the number of the property. Only the winner is kept: what wants what lost to it (revert, revert-layer) goes through the
// rules again. One is used for element after element: what it holds is let go of by Clear, the room stays.
class Cascade {
 public:
  Cascade();
  void Clear();
  // `declaration` is the caller's: it is given back as it came.
  void Add(PropertyId property, const void* declaration, const Precedence& precedence);
  void AddCustom(std::string_view name, const void* declaration, const Precedence& precedence);
  const void* Winner(PropertyId property) const;
  // Of the winner of a property that has one.
  const Precedence& PrecedenceOfWinner(PropertyId property) const { return slots_[property].precedence; }
  const void* CustomWinner(std::string_view name) const;
  template <class F>
  void ForEachCustom(F&& f) const {
    for (const auto& [name, slot] : custom_) f(slot.declaration, slot.precedence);
  }
  // The properties that have a winner, in the order they first got one.
  const std::vector<PropertyId>& Touched() const { return touched_; }
  size_t Count() const { return touched_.size() + custom_.size(); }

 private:
  struct Slot {
    const void* declaration = nullptr;
    Precedence precedence;
  };
  std::vector<Slot> slots_;  // by property
  std::vector<PropertyId> touched_;
  std::unordered_map<std::string_view, Slot> custom_;
};

}  // namespace solar::style
