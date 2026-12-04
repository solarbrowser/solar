/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "solar/css/Selectors.h"
#include "solar/dom/Node.h"

namespace solar::style {

// The id and the classes of an element, taken apart once for each change of its attributes: a class is asked of an element by every selector that names one, and each
// time its attribute was found and read through.
struct ElementAtoms {
  uint32_t version = 0;
  bool hasId = false;
  std::string id, classes;
  struct Class {
    uint32_t hash, start, length;
  };
  std::vector<Class> list;
};
const ElementAtoms& AtomsOf(const dom::Element* element);

// A selector as the engine matches it: the tests of each compound one after the other. What is not among them yet is asked of css::MatchesSimpleSelector.
struct Test {
  enum class Code : uint8_t { Type, Class, Id, Universal, Other };
  Code code = Code::Other;
  uint32_t hash = 0;                              // Class: of the name
  const css::SimpleSelector* simple = nullptr;    // what it was made from
  dom::Name lowered;                              // Type: the name as an HTML element of an HTML document has it
};

class CompiledSelector {
 public:
  explicit CompiledSelector(const css::ComplexSelector& selector);
  // As css::MatchesComplex answers.
  bool Matches(const dom::Element* element, const css::MatchContext& context) const;

 private:
  struct Compound {
    uint16_t begin, end;  // in tests_
  };
  bool MatchesFrom(size_t compound, const dom::Element* element, const css::MatchContext& context) const;
  const css::ComplexSelector* source_;
  std::vector<Test> tests_;
  std::vector<Compound> compounds_;
  bool endsInPseudoElement_ = false;
};

}  // namespace solar::style
