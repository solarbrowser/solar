/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/RuleSet.h"

#include <algorithm>

#include "solar/css/Cssom.h"

namespace solar::style {

namespace {
using css::SimpleSelector;
}

bool RuleSet::Takes(const css::CssRule& rule) {
  if (rule.kind != css::RuleKind::Style || !rule.selectors || !rule.style || !rule.rules.empty()) return false;
  for (const css::CssRule* up = rule.parentRule; up; up = up->parentRule) {
    if (up->kind == css::RuleKind::Style || up->kind == css::RuleKind::Scope) return false;
  }
  return true;
}

RuleSet::RuleSet(const std::vector<css::CssRule*>& rules, const std::vector<int>& layers) {
  for (size_t i = 0; i < rules.size(); ++i) {
    const css::CssRule& rule = *rules[i];
    if (rule.kind == css::RuleKind::Container) {
      for (const css::CssRule* inner : rule.rules) {
        if (Takes(*inner)) Add(*inner, &rule, layers[i]);
      }
    } else if (Takes(rule)) {
      Add(rule, nullptr, layers[i]);
    }
  }
}

void RuleSet::Add(const css::CssRule& rule, const css::CssRule* container, int layer) {
  const auto number = static_cast<uint32_t>(rules_.size());
  rules_.push_back({&rule, container, layer});
  for (const css::ComplexSelector& selector : *rule.selectors) {
    if (selector.compounds.empty()) continue;
    const auto at = static_cast<uint32_t>(selectors_.size());
    selectors_.push_back({number, CompiledSelector(selector), css::SpecificityOf(selector)});
    // (By the rightmost compound: an id before a class before a name, as the rarer it is the fewer elements look at the selector.)
    const SimpleSelector* id = nullptr;
    const SimpleSelector* klass = nullptr;
    const SimpleSelector* name = nullptr;
    for (const SimpleSelector& simple : selector.compounds.back().simples) {
      if (simple.kind == SimpleSelector::Kind::Id) id = &simple;
      else if (simple.kind == SimpleSelector::Kind::Class) klass = &simple;
      else if (simple.kind == SimpleSelector::Kind::Type) name = &simple;
    }
    if (id) {
      byId_[id->name.str()].push_back(at);
    } else if (klass) {
      byClass_[klass->name.str()].push_back(at);
    } else if (name) {
      // (As written and in lower case: an HTML element has its name in lower case, another as it was written.)
      std::string lowered = name->name.str();
      for (char& c : lowered) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
      }
      byName_[dom::Name(lowered).str()].push_back(at);
      if (lowered != name->name.str()) byName_[name->name.str()].push_back(at);
    } else {
      any_.push_back(at);
    }
  }
}

void RuleSet::Match(const dom::Element* element, const css::MatchContext& context, const std::function<bool(const css::CssRule&)>& container, std::vector<MatchedRule>& out) const {
  std::vector<uint32_t> candidates = any_;
  const auto take = [&](const std::unordered_map<std::string_view, std::vector<uint32_t>>& map, std::string_view key) {
    const auto found = map.find(key);
    if (found != map.end()) candidates.insert(candidates.end(), found->second.begin(), found->second.end());
  };
  const ElementAtoms& atoms = AtomsOf(element);
  if (atoms.hasId) take(byId_, atoms.id);
  for (const ElementAtoms::Class& c : atoms.list) take(byClass_, std::string_view(atoms.classes).substr(c.start, c.length));
  take(byName_, element->localName.str());
  // (The selectors are numbered in the order of the rules: sorted, they are in cascade order, and a class twice on the element is one.)
  std::sort(candidates.begin(), candidates.end());
  candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
  const css::CssRule* asked = nullptr;
  bool holds = false;
  uint32_t last = UINT32_MAX;
  for (const uint32_t at : candidates) {
    const Selector& selector = selectors_[at];
    if (!selector.compiled.Matches(element, context)) continue;
    const Rule& rule = rules_[selector.rule];
    if (rule.container) {
      if (asked != rule.container) {
        asked = rule.container;
        holds = container(*rule.container);
      }
      if (!holds) continue;
    }
    if (selector.rule == last) {
      if (out.back().specificity < selector.specificity) out.back().specificity = selector.specificity;
      continue;
    }
    last = selector.rule;
    out.push_back({rule.rule, selector.specificity, rule.layer});
  }
}

}  // namespace solar::style
