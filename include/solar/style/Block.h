/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "solar/dom/Node.h"
#include "solar/style/Value.h"

namespace solar::css {
struct DeclarationEntry;
}

namespace solar::style {

struct Declared {
  PropertyId property = kNoProperty;
  // Set by a shorthand with a var() in it: the value is the shorthand's (Pending), and this is which.
  PropertyId shorthand = kNoProperty;
  bool important = false;
  Value value;
  dom::Name base;  // what a relative url() in the value is taken against
};

struct CustomDeclared {
  std::string name;
  std::shared_ptr<const css::ComponentValues> tokens;
  bool important = false;
};

// A block of declarations as the engine takes it: read once from the CSSOM's, which stay the source, and made again when script changes those.
struct Block : std::enable_shared_from_this<Block> {
  std::vector<Declared> longhands;  // in the order of the block
  std::vector<CustomDeclared> custom;
  bool pending = false;  // some value waits for var(), env() or attr()
};

std::shared_ptr<const Block> Compile(const std::vector<css::DeclarationEntry>& entries);

}  // namespace solar::style
