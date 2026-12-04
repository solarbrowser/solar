/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Cascade.h"

namespace solar::style {

bool Precedence::Beats(const Precedence& other) const {
  if (origin != other.origin) return origin > other.origin;
  if (context != other.context) return origin >= 2 ? context < other.context : context > other.context;
  if (layer != other.layer) return layer > other.layer;
  if (other.specificity < specificity) return true;
  if (specificity < other.specificity) return false;
  if (proximity != other.proximity) return proximity < other.proximity;
  return order > other.order;
}

Precedence PrecedenceOf(bool author, bool important, bool attached, int layer, css::Specificity specificity, uint32_t order, uint32_t proximity) {
  Precedence p;
  // Normal: user agent, author; important: author, user agent. Layers reverse for important declarations.
  p.origin = important ? (author ? 2 : 3) : (author ? 1 : 0);
  p.layer = important ? (layer == kUnlayered ? -1 : 1000000 - layer) : layer;
  if (attached) p.layer = 0x7FFFFFFF;  // (what is on the element comes before the layers are looked at)
  p.specificity = attached ? css::Specificity{1000000, 0, 0} : specificity;
  p.order = order;
  p.proximity = proximity;
  return p;
}

Cascade::Cascade() : slots_(css::kPropertyDefinitionCount) {}

void Cascade::Clear() {
  for (const PropertyId property : touched_) slots_[property] = Slot();
  touched_.clear();
  custom_.clear();
}

void Cascade::Add(PropertyId property, const void* declaration, const Precedence& precedence) {
  Slot& slot = slots_[property];
  if (!slot.declaration) {
    touched_.push_back(property);
  } else if (!precedence.Beats(slot.precedence)) {
    return;
  }
  slot = {declaration, precedence};
}

void Cascade::AddCustom(std::string_view name, const void* declaration, const Precedence& precedence) {
  Slot& slot = custom_[name];
  if (slot.declaration && !precedence.Beats(slot.precedence)) return;
  slot = {declaration, precedence};
}

const void* Cascade::Winner(PropertyId property) const { return slots_[property].declaration; }

const void* Cascade::CustomWinner(std::string_view name) const {
  const auto found = custom_.find(name);
  return found == custom_.end() ? nullptr : found->second.declaration;
}

}  // namespace solar::style
