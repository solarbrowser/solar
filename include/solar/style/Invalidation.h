/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "solar/css/Selectors.h"

namespace solar::style {

// What a change to one element can make another match, or no longer match: read off the selectors of the rules.
class Invalidation {
 public:
  enum Reach : uint8_t {
    kSelf = 1,
    kBelow = 2,     // what is under it
    kSiblings = 4,  // the siblings after it
    kAll = 8,       // anywhere
    kHas = 16,      // a :has() asks it of what is under or after the element it is on
    kGroup = 32,    // another's state goes with it: the radio buttons of a group, a form and its controls
    kUnder = 64,    // the siblings after it and what is under them
    kChildren = 128,  // its children
  };

  // Some keys, or all there are.
  struct Keys {
    bool any = false;
    std::unordered_set<uint32_t> set;
  };
  // How far a change reaches, and to which elements: those that have one of the keys (AncestorFilter::HashOf of an id, a class or a name), or, with the key 0 among
  // them, any. `below` and `child` have keys the subject must have (an attribute's name among them); `beside` and `under` keys of the sibling the selector goes on from.
  struct Effect {
    uint8_t reach = 0;
    std::shared_ptr<Keys> below, beside, under, child;  // (kept by those a change was told to, and only ever added to)
    void Add(uint8_t bits, uint32_t subject, uint32_t sibling);
    void Merge(const Effect& other);
  };

  // A :has(): what it is on is looked for among the elements around a change, and from there it reaches as `from` says.
  struct Anchor {
    Effect from;
    bool beside = false;  // the argument looks at siblings: what it is on can be before the change, not only above
  };

  void Add(const css::ComplexSelector& selector);
  // A key the elements the compound is for must have; 0 where it names none.
  static uint32_t KeyOf(const css::CompoundSelector& compound);
  // A selector whose subject is not where its other compounds are looked for (::slotted(), ::part(), the bounds of an @scope): what is before the end of it reaches
  // anywhere.
  void AddReaching(const css::ComplexSelector& head);
  void Merge(const Invalidation& other);

  const Effect* OfClass(std::string_view name) const { return Of(classes_, name); }
  // Each class a selector names (in lower case), for what wants all of them.
  template <typename F>
  void ForEachClass(F&& f) const {
    for (const auto& [name, effect] : classes_) f(std::string_view(name));
  }
  const Effect* OfId(std::string_view name) const { return Of(ids_, name); }
  const Effect* OfAttribute(std::string_view name) const { return Of(attributes_, name); }
  // Whether a selector asks what the value of the attribute is (and not only whether it is there). By the name in lower case.
  bool ReadsValueOf(std::string_view name) const { return valued_.count(std::string(name)) != 0; }
  const Effect& OfState() const { return state_; }        // a pseudo-class of the element
  // Children put in or taken out: what the siblings are of each other, by a key of the parent the selector asks to be its parent (0: any parent).
  const std::unordered_map<uint32_t, Effect>& OfChildren() const { return children_; }
  const Effect& OfEmpty() const { return empty_; }
  bool CountsFromEnd() const { return fromEnd_; }  // :nth-last-child() and its kind: a child at the end counts for all before it
  // The :has() by the key of what they are on (0: on anything).
  const std::unordered_map<uint32_t, Anchor>& Anchors() const { return anchors_; }

 private:
  using Names = std::unordered_map<std::string, Effect>;  // by the name in lower case
  // Where in the selectors the walk is.
  struct At {
    uint8_t reach;
    uint32_t subject;
    uint32_t compound = 0;  // the key of the compound the simple selector is in
    uint32_t sibling = 0;   // the key of the sibling the way to the subject goes through, where it goes through one
    bool has = false;       // in the argument of a :has()
    uint32_t parent = 0;    // the key of the parent of the compound, where a child combinator says it
  };
  static const Effect* Of(const Names& names, std::string_view name);
  void Walk(const css::ComplexSelector& selector, At at);
  void Simple(const css::SimpleSelector& simple, At at);

  Names classes_, ids_, attributes_;
  std::unordered_set<std::string> valued_;  // the attributes a selector compares the value of
  Effect state_, empty_;
  bool fromEnd_ = false;
  std::unordered_map<uint32_t, Effect> children_;
  // The siblings that are the subject, or are above it, under a parent with the key `parent`.
  void AddChildren(uint32_t parent, uint8_t reach, uint32_t subject, uint32_t sibling);
  std::unordered_map<uint32_t, Anchor> anchors_;
};

}  // namespace solar::style
