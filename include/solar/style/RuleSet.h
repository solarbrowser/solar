/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include "solar/css/Selectors.h"
#include "solar/style/Selector.h"

namespace solar::css {
struct CssRule;
}

namespace solar::style {

struct MatchedRule {
  const css::CssRule* rule;
  css::Specificity specificity;  // the highest of its selectors that matched
  int layer;
};

// The style rules of a tree's sheets, compiled and put by what an element must have for them to be possible: its id, a class, its name.
// Built from the rules with the conditions of their groups already settled, in cascade order. Rules with rules nested in them and @scope are not taken yet.
class RuleSet {
 public:
  RuleSet(const std::vector<css::CssRule*>& rules, const std::vector<int>& layers);

  // The rules that are for the element, in order. `container` says whether the condition of an @container rule holds for it.
  void Match(const dom::Element* element, const css::MatchContext& context, const std::function<bool(const css::CssRule&)>& container, std::vector<MatchedRule>& out) const;
  // Whether the rule is one of those this takes.
  static bool Takes(const css::CssRule& rule);

 private:
  struct Rule {
    const css::CssRule* rule;
    const css::CssRule* container;  // the @container it is in, or null
    int layer;
  };
  struct Selector {
    uint32_t rule;  // in rules_
    CompiledSelector compiled;
    css::Specificity specificity;
  };
  void Add(const css::CssRule& rule, const css::CssRule* container, int layer);

  std::vector<Rule> rules_;
  std::vector<Selector> selectors_;
  std::unordered_map<std::string_view, std::vector<uint32_t>> byId_, byClass_, byName_;  // into selectors_
  std::vector<uint32_t> any_;
};

}  // namespace solar::style
