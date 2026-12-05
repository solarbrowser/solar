/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Engine.h"

#include <algorithm>

#include "solar/css/Cssom.h"
#include "solar/dom/Damage.h"
#include "solar/dom/Node.h"

namespace solar::style {

namespace {

ElementStyleSlot* SlotOf(const dom::Element* element) { return element->styleAtoms ? element->styleAtoms->style.get() : nullptr; }

// The element above in the tree, and for what is in a shadow tree its host.
dom::Element* Above(const dom::Node* node) {
  dom::Node* up = dom::ParentOf(node);
  if (!up) return nullptr;
  if (up->IsElement()) return static_cast<dom::Element*>(up);
  if (up->IsFragment() && static_cast<dom::DocumentFragment*>(up)->isShadowRoot) return static_cast<dom::DocumentFragment*>(up)->host;
  return nullptr;
}

std::vector<std::string_view> Words(std::string_view text) {
  std::vector<std::string_view> out;
  for (size_t i = 0; i < text.size();) {
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\f' || text[i] == '\r')) ++i;
    const size_t start = i;
    while (i < text.size() && !(text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\f' || text[i] == '\r')) ++i;
    if (i > start) out.push_back(text.substr(start, i - start));
  }
  return out;
}

bool SameDeclaration(const Declared& a, const Declared& b) {
  return a.property == b.property && a.shorthand == b.shorthand && a.important == b.important && a.value.kind == b.value.kind && a.value.unit == b.value.unit && a.value.keyword == b.value.keyword &&
         a.value.rgba == b.value.rgba && a.value.number == b.value.number && a.value.tokens == b.value.tokens && a.base == b.base;
}

// Whether a style made of these is the one there is.
bool Same(const ComputedStyle& a, const ComputedStyle& b) {
  return a.Parent() == b.Parent() &&
         std::equal(a.Winners().begin(), a.Winners().end(), b.Winners().begin(), b.Winners().end(),
                    [](const Won& x, const Won& y) { return SameDeclaration(x.declared, y.declared) && !x.precedence.Beats(y.precedence) && !y.precedence.Beats(x.precedence); }) &&
         std::equal(a.CustomWinners().begin(), a.CustomWinners().end(), b.CustomWinners().begin(), b.CustomWinners().end(),
                    [](const CustomDeclared& x, const CustomDeclared& y) { return x.name == y.name && x.important == y.important && x.tokens == y.tokens; });
}

}  // namespace

const RuleSet* Engine::Rules(dom::Node* tree, bool host) {
  const RuleSet* set = sources_.rules(tree, host);
  if (set) features_.Merge(set->Features());
  return set;
}

std::shared_ptr<const ComputedStyle> Engine::Match(dom::Element* element, const css::MatchContext& context, std::shared_ptr<const ComputedStyle> parent, bool* askedContainers) {
  css::MatchContext matching = context;
  matching.quirks = sources_.quirks;
  std::vector<MatchedRule> rules;
  AncestorFilter above;
  above.AddAbove(element);
  MatchTrees(
      element, matching, [&](dom::Node* tree, bool host) { return Rules(tree, host); },
      [&](const css::CssRule& rule) {
        if (askedContainers) *askedContainers = true;
        return sources_.container(element, rule, context.pseudoElement != nullptr);
      },
      rules, &above);

  // (The cascade is one for all: it is as large as the list of properties.)
  static Cascade cascade;
  cascade.Clear();
  uint32_t order = 0;
  const auto add = [&](const Block& block, bool author, bool attached, int layer, css::Specificity specificity, uint32_t proximity = UINT32_MAX, int treeContext = 0) {
    const auto precedence = [&](bool important) {
      Precedence p = PrecedenceOf(author, important, attached, layer, specificity, ++order, proximity);
      p.context = treeContext;
      return p;
    };
    for (const Declared& declared : block.longhands) cascade.Add(declared.property, &declared, precedence(declared.important));
    for (const CustomDeclared& custom : block.custom) cascade.AddCustom(custom.name, &custom, precedence(custom.important));
  };
  sources_.agent(element, matching, [&](const Block& block, css::Specificity specificity) { add(block, false, false, kUnlayered, specificity); });
  // (The blocks of the element itself are held until the winners are taken out of them.)
  const std::shared_ptr<const Block> attribute = context.pseudoElement ? nullptr : StyleAttribute(element);
  const std::shared_ptr<const Block> hints = context.pseudoElement || !(element->IsHtml() || element->namespaceUri == dom::kSvgNamespace) ? nullptr : Hints(element);
  if (hints) add(*hints, true, false, -1000000, css::Specificity{});
  for (const MatchedRule& matched : rules) add(matched.rule->style->items.Compiled(), true, false, matched.layer, matched.specificity, matched.proximity, matched.context);
  if (attribute) add(*attribute, true, true, kUnlayered, css::Specificity{});

  std::vector<Won> winners;
  for (size_t i = 0; i < css::kPropertyDefinitionCount; ++i) {
    const auto property = static_cast<PropertyId>(i);
    if (const void* winner = cascade.Winner(property)) winners.push_back({property, *static_cast<const Declared*>(winner), cascade.PrecedenceOfWinner(property)});
  }
  std::vector<CustomDeclared> custom;
  cascade.ForEachCustom([&](const void* declaration) { custom.push_back(*static_cast<const CustomDeclared*>(declaration)); });
  std::sort(custom.begin(), custom.end(), [](const CustomDeclared& a, const CustomDeclared& b) { return a.name < b.name; });
  Environment environment;
  sources_.environment(environment);
  return std::make_shared<const ComputedStyle>(std::move(winners), std::move(custom), std::move(parent), environment);
}

// Brings the element's slot up to date, those above it first; the latest of the stamps that reach what is under it.
uint64_t Engine::Ensure(dom::Element* element) {
  dom::Element* up = Above(element);
  const uint64_t reached = std::max(all_, up ? Ensure(up) : 0);
  AtomsOf(element);
  std::shared_ptr<ElementStyleSlot>& slot = element->styleAtoms->style;
  if (!slot) slot = std::make_shared<ElementStyleSlot>();
  if (slot->checked == clock_) return std::max(reached, slot->below);

  dom::Element* from = sources_.styleParent(element);
  std::shared_ptr<const ComputedStyle> parent;
  if (from) {
    Ensure(from);
    parent = SlotOf(from)->computed;
  }
  if (!slot->computed || slot->always || slot->matched < std::max(reached, slot->self)) {
    bool asked = false;
    std::shared_ptr<const ComputedStyle> made = Match(element, css::MatchContext(), parent, &asked);
    if (!slot->computed || !Same(*slot->computed, *made)) slot->computed = std::move(made);
    slot->always = asked;
    slot->matched = clock_;
  } else if (slot->computed->Parent() != parent) {
    // (What it matches is as it was: only what it inherits is another.)
    Environment environment;
    sources_.environment(environment);
    slot->computed = std::make_shared<const ComputedStyle>(slot->computed->Winners(), slot->computed->CustomWinners(), parent, environment);
  }
  slot->checked = clock_;
  return std::max(reached, slot->below);
}

std::shared_ptr<const ComputedStyle> Engine::StyleOf(dom::Element* element) {
  const uint64_t version = sources_.version();
  if (version != version_) {
    version_ = version;
    features_ = Invalidation();
    all_ = ++clock_;
  }
  Ensure(element);
  return SlotOf(element)->computed;
}

void Engine::Stamp(const dom::Element* element, uint64_t ElementStyleSlot::*which, uint64_t now) {
  // (One with no style yet gets its place too: what is made for it from a committed view has to be known to be stale.)
  AtomsOf(element);
  std::shared_ptr<ElementStyleSlot>& slot = element->styleAtoms->style;
  if (!slot) slot = std::make_shared<ElementStyleSlot>();
  (*slot).*which = now;
  if (uncommitted_.size() < 65536) uncommitted_.push_back({slot, which});
  else allUncommitted_ = true;
}

void Engine::Apply(dom::Element* element, uint8_t reach) {
  if (!reach) return;
  const uint64_t now = ++clock_;
  dom::Element* up = element ? Above(element) : nullptr;
  // (The siblings after it are among what is under its parent.)
  if ((reach & Invalidation::kAll) || ((reach & Invalidation::kSiblings) && !up)) {
    all_ = now;
    allUncommitted_ = true;
    return;
  }
  if (reach & Invalidation::kSelf) Stamp(element, &ElementStyleSlot::self, now);
  if (reach & Invalidation::kBelow) Stamp(element, &ElementStyleSlot::below, now);
  if (reach & Invalidation::kSiblings) Stamp(up, &ElementStyleSlot::below, now);
}

void Engine::Committed() {
  if (uncommitted_.empty() && !allUncommitted_) return;
  const uint64_t now = ++clock_;
  for (const auto& [weak, which] : uncommitted_) {
    if (const std::shared_ptr<ElementStyleSlot> slot = weak.lock()) (*slot).*which = now;
  }
  if (allUncommitted_) all_ = now;
  uncommitted_.clear();
  allUncommitted_ = false;
}

void Engine::Changed(dom::Node* node, uint8_t flags) {
  // (Something asked for a style may have changed since: what was found good is looked at again.)
  ++clock_;
  if (flags & dom::kDamageStyleSheets) Apply(nullptr, Invalidation::kAll);
  if (flags & dom::kDamageText) {
    if (dom::Element* up = Above(node)) Apply(up, features_.OfEmpty());
  }
  if (!node->IsElement()) {
    // (A shadow root's children are its host's as far as :host and the slots go.)
    if ((flags & dom::kDamageChildren) && features_.OfChildren()) Apply(nullptr, Invalidation::kAll);
    return;
  }
  dom::Element* element = static_cast<dom::Element*>(node);
  if (flags & dom::kDamageChildren) {
    const uint8_t children = features_.OfChildren();
    if (children & Invalidation::kAll) Apply(element, Invalidation::kAll);
    else if (children) Apply(element, Invalidation::kBelow);
    if (const uint8_t empty = features_.OfEmpty()) Apply(element, static_cast<uint8_t>(empty | Invalidation::kSelf));
    // (Which slot a child is assigned to, and what a slot's name gives it, may be another.)
    if (element->shadowRoot || element->IsHtml("slot")) Apply(element, Invalidation::kBelow);
  }
  if (flags & dom::kDamageState) Apply(element, static_cast<uint8_t>(features_.OfState() | Invalidation::kSelf));
  if (!(flags & dom::kDamageAttributes)) return;
  const auto& log = element->AttrLog();
  if (log.empty() || log.back().version != element->attrVersion) {
    // (A state, or an attribute there is no record of.)
    Apply(element, static_cast<uint8_t>(features_.OfState() | Invalidation::kSelf | Invalidation::kBelow));
    return;
  }
  const auto& change = log.back();
  uint8_t reach = Invalidation::kSelf;
  const std::string_view name = change.name;
  if (name == "class") {
    const std::vector<std::string_view> before = Words(change.oldValue), after = Words(change.newValue);
    for (const auto* list : {&before, &after}) {
      const auto& other = list == &before ? after : before;
      for (const std::string_view word : *list) {
        if (std::find(other.begin(), other.end(), word) == other.end()) reach |= features_.OfClass(word);
      }
    }
  } else if (name == "id") {
    reach |= static_cast<uint8_t>(features_.OfId(change.oldValue) | features_.OfId(change.newValue));
  } else if (name == "slot" || name == "name" || name == "part" || name == "exportparts") {
    reach |= Invalidation::kBelow;
  }
  reach |= features_.OfAttribute(name);
  if (name != "class" && name != "style" && name != "id") reach |= features_.OfState();
  Apply(element, reach);
}

void Engine::Inserted(dom::Node* node) {
  ++clock_;
  if (!node->IsElement()) return;
  Apply(static_cast<dom::Element*>(node), Invalidation::kSelf | Invalidation::kBelow);
}

}  // namespace solar::style
