/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <memory>

#include "solar/css/Selectors.h"
#include "solar/dom/Node.h"

namespace solar::style {

// The id and the classes of an element, taken apart once for each change of its attributes: a class is asked of an element by every selector that names one, and each
// time its attribute was found and read through.
struct ElementStyleSlot;

// What the walk for animations saw of an element the last time (see css/JsAnimation.cpp): kept with the element, not in a table by its address (which kept them for
// elements long gone, up to two hundred thousand, and gave a new element at the same address what the walk saw of the one before it).
struct AnimWalked {
  uint32_t subtree = 0, children = 0, childAttr = 0;
  uint32_t stamp = 0, epoch = 0;
};
struct AnimSeen {
  uint32_t epoch = 0;
  int mask = 0;
};
struct AnimGiven {
  AnimSeen seen;
  uint32_t delivered = 0;
};

struct ElementAtoms {
  uint32_t version = 0;
  uint32_t hasId : 1 = 0;
  uint32_t identityEpoch : 31 = 0;  // of the style engine's identities, when `identity` was found (style/Engine.h); none matches once the attributes change
  struct Class {  // (start is in Classes())
    uint32_t hash, start, length;
  };
  // The id, then the class attribute, as one text, and the classes found in it: one for all the elements that have the same (a page's elements have the same few
  // class lists over and over, and each kept its own copy of the text and of the list).
  struct Words {
    std::string text;
    uint32_t idLength = 0;
    std::vector<Class> list;
  };
  std::shared_ptr<const Words> words;
  std::string_view Id() const { return std::string_view(words->text).substr(0, words->idLength); }
  std::string_view Classes() const { return std::string_view(words->text).substr(words->idLength); }
  const std::vector<Class>& List() const { return words->list; }
  std::shared_ptr<ElementStyleSlot> style;  // what the engine keeps of the element's style (style/Engine.h)
  AnimWalked animWalked;
  AnimGiven animGiven, animGivenPseudos;  // (without pseudo-elements, and with them)
  const void* identity = nullptr;  // which of the elements alike it is (Engine::Identity), as of identityEpoch
};
const ElementAtoms& AtomsOf(const dom::Element* element);

// What the elements above an element have (ids, classes, names), as a Bloom filter: a selector that needs one of them above and is not in it is not looked at. The
// hashes are of the text in lower case, which is a match more now and then and never one less.
class AncestorFilter {
 public:
  enum class Key : uint8_t { Id, Class, Name, Attribute };  // (of the elements above, the filter has no attributes)
  static uint32_t HashOf(Key kind, std::string_view text);
  void Add(uint32_t hash) {
    Set(hash);
    Set(hash >> 16);
  }
  void AddElement(const dom::Element* element);
  // Those of the elements above `element`, across shadow roots.
  void AddAbove(const dom::Element* element);
  bool MayHave(uint32_t hash) const { return Has(hash) && Has(hash >> 16); }

 private:
  void Set(uint32_t bit) { words_[(bit >> 6) & 31] |= 1ull << (bit & 63); }
  bool Has(uint32_t bit) const { return words_[(bit >> 6) & 31] >> (bit & 63) & 1; }
  uint64_t words_[32] = {};
};

// A selector as the engine matches it: the tests of each compound one after the other. What is not among them yet is asked of css::MatchesSimpleSelector.
struct Test {
  enum class Code : uint8_t { Type, Class, Id, Universal, Other };
  Code code = Code::Other;
  uint32_t hash = 0;                              // Class: of the name
  const css::SimpleSelector* simple = nullptr;    // what it was made from
  dom::Name lowered;                              // Type: the name as an HTML element of an HTML document has it
};

// See CompiledSelector::Pure.
bool PureSelector(const css::ComplexSelector& selector, bool pointerAndFocus = false);

class CompiledSelector {
 public:
  explicit CompiledSelector(const css::ComplexSelector& selector);
  // As css::MatchesComplex answers.
  bool Matches(const dom::Element* element, const css::MatchContext& context) const;
  // False where the elements above lack something the selector needs of them.
  // Whether what it answers for an element is settled by the names and attributes of the element and of those above it alone (no state, no siblings, no
  // pseudo-class): two elements that are alike in those get the same answer from it.
  bool Pure() const { return pure_; }
  // Pure but for :hover, :active, :focus, :focus-visible and :focus-within: settled too by which of the element and those above it the pointer is over or pressed on,
  // or the focus is in or on.
  bool PointerPure() const { return pointerPure_; }
  bool CanMatch(const AncestorFilter& above) const {
    for (const uint32_t hash : needed_) {
      if (!hash) return true;
      if (!above.MayHave(hash)) return false;
    }
    return true;
  }

 private:
  struct Compound {
    uint16_t begin, end;  // in tests_
  };
  bool MatchesFrom(size_t compound, const dom::Element* element, const css::MatchContext& context) const;
  const css::ComplexSelector* source_;
  std::vector<Test> tests_;
  std::vector<Compound> compounds_;
  bool endsInPseudoElement_ = false;
  bool pure_ = false;
  bool pointerPure_ = false;
  uint32_t needed_[4] = {};  // of the elements above, the first that are 0 ends them
};

}  // namespace solar::style
