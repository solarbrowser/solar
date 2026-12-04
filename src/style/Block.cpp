/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Block.h"

#include <cstdio>
#include <cstdlib>

#include "solar/css/Cssom.h"

namespace solar::style {

namespace {

// SOLAR_STYLE_VERIFY=1: every typed value is written back and compared with the text the CSSOM has for it.
bool Verifying() {
  static const bool verifying = std::getenv("SOLAR_STYLE_VERIFY") != nullptr;
  return verifying;
}

void Verify(const css::DeclarationEntry& entry, const Value& value) {
  static long checked = 0, differ = 0;
  ++checked;
  const std::string text = value.Text();
  if (value.kind != Value::Kind::Pending && text != entry.value && ++differ <= 40) std::fprintf(stderr, "STYLEVERIFY %s: \"%s\" typed \"%s\" kind %d\n", entry.name.c_str(), entry.value.c_str(), text.c_str(), static_cast<int>(value.kind));
  if (checked % 5000 == 0) std::fprintf(stderr, "STYLEVERIFY checked %ld, differ %ld\n", checked, differ);
}

}  // namespace

std::shared_ptr<const Block> Compile(const std::vector<css::DeclarationEntry>& entries) {
  auto block = std::make_shared<Block>();
  block->longhands.reserve(entries.size());
  for (const css::DeclarationEntry& entry : entries) {
    if (entry.name.starts_with("--")) {
      block->custom.push_back({entry.name, std::make_shared<const css::ComponentValues>(css::ParseComponentValues(entry.value)), entry.important});
      continue;
    }
    Declared declared;
    declared.property = PropertyIdOf(entry.name);
    if (declared.property == kNoProperty) continue;
    declared.important = entry.important;
    declared.base = entry.base;
    if (!entry.pendingShorthand.empty()) {
      declared.shorthand = PropertyIdOf(entry.pendingShorthand.str());
      declared.value.kind = Value::Kind::Pending;
      declared.value.tokens = std::make_shared<const css::ComponentValues>(css::ParseComponentValues(entry.pendingText.str()));
    } else {
      declared.value = ParseValue(declared.property, css::ParseComponentValues(entry.value));
      if (Verifying()) Verify(entry, declared.value);
      // (What the CSSOM holds was found to be a value when it was declared: one this does not take for one is kept as it is written.)
      if (!declared.value.Valid()) {
        declared.value.kind = Value::Kind::Other;
        declared.value.tokens = std::make_shared<const css::ComponentValues>(css::ParseComponentValues(entry.value));
      }
    }
    block->pending = block->pending || declared.value.kind == Value::Kind::Pending;
    block->longhands.push_back(std::move(declared));
  }
  block->longhands.shrink_to_fit();
  return block;
}

}  // namespace solar::style
