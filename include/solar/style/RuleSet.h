/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "solar/css/MediaQuery.h"
#include "solar/css/Selectors.h"
#include "solar/style/Cascade.h"
#include "solar/style/Invalidation.h"
#include "solar/style/Selector.h"

namespace solar::css {
struct CssRule;
struct CssStyleSheet;
}

namespace solar::style {

struct MatchedRule {
  const css::CssRule* rule;  // a style rule, or the declarations a rule has among its nested rules
  css::Specificity specificity;  // the highest of its selectors that matched
  int layer;
  uint32_t proximity = UINT32_MAX;  // from the root of its @scope
  int context = 0;                  // further out (::part()) is more, further in (::slotted()) less
};

// The style rules of a tree's sheets, compiled and put by what an element must have for them to be possible: its id, a class, its name.
// What the sheets and the environment alone decide (@media, @supports, @import, the order of the cascade layers) is settled here; what is a matter of the
// element (@container, @scope) is asked when it is matched, as is whether the rules of @starting-style count.
class RuleSet {
 public:
  // `unlayered` is the rank of what is in no layer and `layerBase` is added to the ranks of the layers: a shadow tree's rules for its host are below those
  // around the host.
  RuleSet(const std::vector<css::CssStyleSheet*>& sheets, const css::MediaEnvironment& media, int unlayered = kUnlayered, int layerBase = 0);

  // Makes it the set of the sheets as they are now, where that is less than making another: the sheets are gone through without compiling anything, and only
  // what comes after the first rule that is not as it was is compiled again. `Same`: it is that set as it stands. `Other`: another has to be made, as this one
  // may not be changed (`own`: nothing else holds it) or none of it is left.
  enum class Update : uint8_t { Same, Changed, Other };
  Update Refresh(const std::vector<css::CssStyleSheet*>& sheets, const css::MediaEnvironment& media, bool own);
  // The set as it is, and the rules of `more`, sheets that came after all the others, added to it: nothing of what is there is gone through again. False (nothing done)
  // where that is not the same as making it anew: a cascade layer, in what is there or in what came, has its rank by all of them.
  bool Append(const std::vector<css::CssStyleSheet*>& more, const css::MediaEnvironment& media);
  // The @keyframes rule that a name is of: the last of the highest layer (what script's walk of the sheets found by hand, for every animation it made). Null where there is none.
  const css::CssRule* Keyframes(const std::string& name) const {
    const auto found = keyframes_.find(name);
    return found == keyframes_.end() ? nullptr : found->second.rule;
  }
  // Whether it is being gone through just now (a container's question comes back to the rules).
  bool InUse() const { return matching_ != 0; }
  // The rules that are for the element, in cascade order. `container` says whether the condition of an @container rule holds for it. `above`, where it is given,
  // has what the elements above the element have.
  // `notes`, where it is given, is told what of the answer is not settled by the names and attributes of the element and those above it: the selectors that are not
  // CompiledSelector::Pure, with what each came to, and whether anything else (an @scope) was looked at.
  struct Notes {
    std::vector<std::pair<uint32_t, bool>> impure;  // (into the selectors, for SelectorMatches)
    bool other = false;
  };
  void Match(const dom::Element* element, const css::MatchContext& context, const std::function<bool(const css::CssRule&)>& container, std::vector<MatchedRule>& out,
             const AncestorFilter* above = nullptr, bool starting = false, Notes* notes = nullptr) const;
  // What one selector (as Notes numbers it) answers for the element.
  bool SelectorMatches(uint32_t selector, const dom::Element* element, const css::MatchContext& context) const { return selectors_[selector].compiled->Matches(element, context); }
  bool SelectorPointerPure(uint32_t selector) const { return selectors_[selector].compiled->PointerPure(); }
  // Whether a rule that can be for a pseudo-element of the element, going by its id, classes and name, declares `content`.
  bool MayGiveContent(const dom::Element* element) const;
  // What the set is made of, one entry for each selector of each rule, in order: a number that is another when the rule, its declarations, its layer or what it is
  // in are, and the key its subject must have (0: any element, or one that is not found by a key).
  struct Entry {
    uint64_t id;
    uint32_t key;
  };
  std::shared_ptr<const std::vector<Entry>> Signature() const { return signature_; }
  // Whether any set made so far had a rule in @starting-style: where none had, the style an element comes from is the one it has.
  static bool AnyStarting();
  // Another for each set that is made.
  uint64_t Serial() const { return serial_; }
  // What its selectors look at.
  const Invalidation& Features() const { return features_; }
  // The ::slotted() rules of the tree for an element assigned to `slot`; `context` is of that tree.
  void MatchSlotted(const dom::Element* element, const dom::Element* slot, const css::MatchContext& context, const std::function<bool(const css::CssRule&)>& container, std::vector<MatchedRule>& out) const;
  // The ::part() rules of the tree for an element that has the part names `names` in the shadow tree of `host`.
  void MatchPart(const dom::Element* host, const std::vector<std::string>& names, const css::MatchContext& context, int distance, const std::function<bool(const css::CssRule&)>& container, std::vector<MatchedRule>& out) const;

 private:
  // A @container or @scope around a rule, and the next one out.
  struct Group {
    const css::CssRule* rule;
    int outer;  // in groups_, or -1
  };
  struct Rule {
    const css::CssRule* rule;
    int container;  // in groups_, or -1
    int scope;      // in groups_, or -1
    int layer;
    bool starting;  // in an @starting-style: for the style an element comes from
  };
  struct Selector {
    uint32_t rule;  // in rules_
    std::shared_ptr<const CompiledSelector> compiled;  // (one of the rule's, which all the sets share)
    css::Specificity specificity;
    bool content = false;  // (of a pseudo-element's rule) it declares content
  };
  // A selector that ends in ::slotted() or ::part(): what is before it, and its argument.
  struct Reaching {
    uint32_t rule;
    css::ComplexSelector head;
    std::string argument;
    css::Specificity specificity;
  };
  // Where in the rules the walk is.
  struct Place {
    int layer;
    int container = -1;
    int scope = -1;
    const css::CssRule* style = nullptr;  // the style rule around, for the declarations among its nested rules
    bool starting = false;
    std::string layerName;
  };
  struct Layers;
  using Roots = std::vector<std::pair<const dom::Element*, uint32_t>>;  // each with how far it is from the element

  void Take(uint32_t number, css::Specificity specificity, int context, const std::function<bool(const css::CssRule&)>& container, uint32_t& last, std::vector<MatchedRule>& out) const;
  void Walk(const std::vector<css::CssRule*>& rules, const Place& place, Layers& layers);
  void Add(const css::CssRule& rule, const css::CssRule& selectors, const Place& place);
  void AddBare(const css::CssRule& rule, const Place& place);
  Roots ScopeRoots(int group, const dom::Element* element, const css::MatchContext& context) const;

  const css::MediaEnvironment* media_ = nullptr;  // (while the sheets are walked)
  bool signingOnly_ = false;
  struct KeyframesWinner {
    const css::CssRule* rule = nullptr;
    int layer = 0;
    uint32_t order = 0;
  };
  std::unordered_map<std::string, KeyframesWinner> keyframes_;  // by name
  uint32_t keyframesSeen_ = 0;
  uint32_t keep_ = 0, seen_ = 0;  // (while the sheets are walked) the rules that are there already, and those come to
  mutable int matching_ = 0;
  struct Matching {
    explicit Matching(const RuleSet& of) : set(of) { ++set.matching_; }
    ~Matching() { --set.matching_; }
    const RuleSet& set;
  };
  std::vector<uint32_t> signedBy_;  // the rule (in rules_) of each entry of the signature
  bool Kept(const Place& place);
  void Truncate(uint32_t rules);
  RuleSet(int unlayered, int layerBase) : unlayered_(unlayered), layerBase_(layerBase), signingOnly_(true) {}
  void Read(const std::vector<css::CssStyleSheet*>& sheets, const css::MediaEnvironment& media);
  std::vector<Group> groups_;
  std::vector<Reaching> slotted_, parts_;
  Invalidation features_;
  std::shared_ptr<std::vector<Entry>> signature_ = std::make_shared<std::vector<Entry>>();
  uint64_t serial_ = 0;
  void Sign(const Rule& rule, const css::CssRule& selectors, uint32_t key);
  int unlayered_ = kUnlayered, layerBase_ = 0;
  bool layered_ = false;  // some rule names a cascade layer
  std::vector<Rule> rules_;
  std::vector<Selector> selectors_;
  uint32_t contentSelectors_ = 0;  // of those, the ones for a pseudo-element whose rule declares content
  // The selectors (into selectors_) by what an element must have: those for elements, and apart from them those for a pseudo-element.
  struct Index {
    std::unordered_map<std::string_view, std::vector<uint32_t>> byId, byClass, byName;
    std::unordered_map<std::string_view, std::vector<uint32_t>> byAttribute;  // for what names no id, class or type: the name of an attribute it asks for
    std::vector<uint32_t> root, any;  // `root`: for what only the root element can be
  };
  Index index_[2];
  static bool PutByKey(Index& index, const css::CompoundSelector& compound, uint32_t at);
  std::vector<uint32_t> bare_;  // into rules_: declarations straight in an @scope, which are for its root and have no selector
};

}  // namespace solar::style
