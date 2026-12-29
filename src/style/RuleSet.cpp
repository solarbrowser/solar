/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/RuleSet.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <map>
#include <optional>

#include "solar/css/Cssom.h"

namespace solar::style {

namespace {
std::atomic<bool> g_anyStarting{false};
}  // namespace

bool RuleSet::AnyStarting() { return g_anyStarting.load(std::memory_order_relaxed); }


namespace {

using css::SimpleSelector;

bool Supported(const std::string& condition) {
  static std::unordered_map<std::string, bool> answers;
  const auto found = answers.find(condition);
  if (found != answers.end()) return found->second;
  const bool result = css::SupportsCondition(css::ParseComponentValues(condition));
  answers.emplace(condition, result);
  return result;
}

const dom::Element* ParentElement(const dom::Element* element) { return dom::ParentOf(element) ? dom::AsElement(dom::ParentOf(element)) : nullptr; }

// What the root of an @scope with no <scope-start> is: the parent of the element that has the sheet.
const dom::Element* ImplicitRoot(const css::CssRule& scope) {
  const css::CssStyleSheet* sheet = scope.parentSheet;
  while (sheet && sheet->ownerRule && sheet->ownerRule->parentSheet) sheet = sheet->ownerRule->parentSheet;
  if (!sheet || !sheet->ownerNode || !dom::ParentOf(sheet->ownerNode)) return nullptr;
  const dom::Node* parent = dom::ParentOf(sheet->ownerNode);
  if (const dom::Element* element = dom::AsElement(parent)) return element;
  if (parent->IsFragment() && static_cast<const dom::DocumentFragment*>(parent)->isShadowRoot) return static_cast<const dom::DocumentFragment*>(parent)->host;
  return nullptr;
}

}  // namespace

// The cascade layers by path ("A.B"; one without a name has a name no one can write), in the order they are first named, a layer's sublayers below it. The sheets are
// walked twice: the first time to find the names, the second with the ranks they have.
struct RuleSet::Layers {
  std::map<std::string, std::vector<std::string>> children;
  std::map<std::string, int> ranks;
  int anonymous = 0;
  bool naming = true;

  static std::string Child(const std::string& path, const std::string& name) { return path.empty() ? name : path + "." + name; }
  std::string Anonymous() { return "\x01" + std::to_string(++anonymous); }
  void Name(const std::string& path) {
    if (!naming || path.empty() || ranks.count(path)) return;
    ranks[path] = -1;
    const size_t dot = path.rfind('.');
    const std::string parent = dot == std::string::npos ? "" : path.substr(0, dot);
    Name(parent);
    children[parent].push_back(path);
  }
  void Rank() {
    int counter = 0;
    const std::function<void(const std::string&)> visit = [&](const std::string& path) {
      for (const std::string& child : children[path]) visit(child);
      if (!path.empty()) ranks[path] = counter++;
    };
    visit("");
    naming = false;
  }
  int RankOf(const std::string& path) const {
    const auto found = ranks.find(path);
    return found == ranks.end() ? 0 : found->second;
  }
};

RuleSet::RuleSet(const std::vector<css::CssStyleSheet*>& sheets, const css::MediaEnvironment& media, int unlayered, int layerBase) : unlayered_(unlayered), layerBase_(layerBase) {
  static uint64_t made = 0;
  serial_ = ++made;
  Read(sheets, media);
}

RuleSet::Update RuleSet::Refresh(const std::vector<css::CssStyleSheet*>& sheets, const css::MediaEnvironment& media, bool own) {
  RuleSet now(unlayered_, layerBase_);
  now.Read(sheets, media);
  const std::vector<Entry>& was = *signature_;
  const std::vector<Entry>& is = *now.signature_;
  size_t same = 0;
  while (same < was.size() && same < is.size() && was[same].id == is[same].id) ++same;
  if (same == was.size() && same == is.size()) {
    // (The signature is of the style rules: what the sheets say of @keyframes is taken as it is now.)
    keyframes_ = std::move(now.keyframes_);
    return Update::Same;
  }
  // (A rule is kept whole or not at all.)
  const uint32_t keep = std::min(same < was.size() ? signedBy_[same] : static_cast<uint32_t>(rules_.size()), same < is.size() ? now.signedBy_[same] : static_cast<uint32_t>(now.rules_.size()));
  if (!own || matching_ || !keep) return Update::Other;
  Truncate(keep);
  static uint64_t changed = 0;
  serial_ = (1ull << 63) + ++changed;
  keep_ = keep;
  Read(sheets, media);
  keep_ = 0;
  return Update::Changed;
}

bool RuleSet::Append(const std::vector<css::CssStyleSheet*>& more, const css::MediaEnvironment& media) {
  if (layered_ || matching_) return false;
  const auto takes = [&](const css::CssStyleSheet* sheet) {
    return !sheet->disabled && css::MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), media);
  };
  media_ = &media;
  Layers layers;
  {
    // (The first pass only notes the layers' names; what it makes of groups and keyframes is put back.)
    const size_t groups = groups_.size();
    for (const css::CssStyleSheet* sheet : more) {
      if (takes(sheet)) Walk(sheet->rules, Place{unlayered_}, layers);
    }
    groups_.erase(groups_.begin() + static_cast<std::ptrdiff_t>(groups), groups_.end());
  }
  if (!layers.ranks.empty()) {
    media_ = nullptr;
    return false;
  }
  layers.naming = false;
  // (The engine holds the signature there was, to say what changed.)
  signature_ = std::make_shared<std::vector<Entry>>(*signature_);
  static uint64_t appended = 0;
  serial_ = (1ull << 62) + ++appended;
  for (const css::CssStyleSheet* sheet : more) {
    if (takes(sheet)) Walk(sheet->rules, Place{unlayered_}, layers);
  }
  media_ = nullptr;
  return true;
}

void RuleSet::Truncate(uint32_t rules) {
  const auto selectors = static_cast<uint32_t>(std::partition_point(selectors_.begin(), selectors_.end(), [&](const Selector& s) { return s.rule < rules; }) - selectors_.begin());
  selectors_.erase(selectors_.begin() + selectors, selectors_.end());
  contentSelectors_ = static_cast<uint32_t>(std::count_if(selectors_.begin(), selectors_.end(), [](const Selector& s) { return s.content; }));
  // (The numbers in each list go up.)
  const auto cut = [](std::vector<uint32_t>& list, uint32_t end) {
    while (!list.empty() && list.back() >= end) list.pop_back();
  };
  for (Index& index : index_) {
    for (auto* map : {&index.byId, &index.byClass, &index.byName, &index.byAttribute}) {
      for (auto& [key, list] : *map) cut(list, selectors);
    }
    cut(index.root, selectors);
    cut(index.any, selectors);
  }
  std::erase_if(slotted_, [&](const Reaching& r) { return r.rule >= rules; });
  std::erase_if(parts_, [&](const Reaching& r) { return r.rule >= rules; });
  cut(bare_, rules);
  const auto entries = static_cast<size_t>(std::partition_point(signedBy_.begin(), signedBy_.end(), [&](uint32_t rule) { return rule < rules; }) - signedBy_.begin());
  // (The engine holds the one there was, to say what changed.)
  signature_ = std::make_shared<std::vector<Entry>>(signature_->begin(), signature_->begin() + static_cast<std::ptrdiff_t>(entries));
  signedBy_.resize(entries);
  rules_.erase(rules_.begin() + rules, rules_.end());
}

// A rule that is there already: only its place among the groups is taken again.
bool RuleSet::Kept(const Place& place) {
  if (seen_ >= keep_) return false;
  Rule& rule = rules_[seen_++];
  rule.container = place.container;
  rule.scope = place.scope;
  return true;
}

void RuleSet::Read(const std::vector<css::CssStyleSheet*>& sheets, const css::MediaEnvironment& media) {
  Layers layers;
  const auto walk = [&] {
    layers.anonymous = 0;
    for (const css::CssStyleSheet* sheet : sheets) {
      if (sheet->disabled || !css::MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), media)) continue;
      Walk(sheet->rules, Place{unlayered_}, layers);
    }
  };
  media_ = &media;
  walk();
  layered_ = !layers.ranks.empty();
  layers.Rank();
  groups_.clear();
  seen_ = 0;
  keyframes_.clear();
  keyframesSeen_ = 0;
  // (What the selectors that went looked at stays among the features: a change is taken for more than it is, now and then.)
  if (!keep_) {
    rules_.clear();
    selectors_.clear();
    contentSelectors_ = 0;
    bare_.clear();
    slotted_.clear();
    parts_.clear();
    features_ = Invalidation();
    signature_ = std::make_shared<std::vector<Entry>>();
    signedBy_.clear();
    index_[0] = Index();
    index_[1] = Index();
  }
  walk();
  media_ = nullptr;
  rules_.shrink_to_fit();
  selectors_.shrink_to_fit();
  signedBy_.shrink_to_fit();
  signature_->shrink_to_fit();
}

void RuleSet::Walk(const std::vector<css::CssRule*>& rules, const Place& place, Layers& layers) {
  for (const css::CssRule* rule : rules) {
    switch (rule->kind) {
      case css::RuleKind::Style: {
        if (!rule->selectors || !rule->style) break;
        if (!layers.naming) Add(*rule, *rule, place);
        if (rule->rules.empty()) break;
        Place inside = place;
        inside.style = rule;
        // (The layers named inside a style rule are not among those that are ordered before the rules are.)
        if (!layers.naming) Walk(rule->rules, inside, layers);
        break;
      }
      case css::RuleKind::NestedDeclarations:
        if (!rule->style || layers.naming) break;
        if (place.style) Add(*rule, *place.style, place);
        else if (place.scope >= 0) AddBare(*rule, place);
        break;
      case css::RuleKind::Media:
        if (!rule->media || css::MediaListMatches(rule->media->queries, *media_)) Walk(rule->rules, place, layers);
        break;
      case css::RuleKind::Supports:
        if (Supported(rule->supportsText().str())) Walk(rule->rules, place, layers);
        break;
      case css::RuleKind::Container:
      case css::RuleKind::Scope: {
        Place inside = place;
        const bool scope = rule->kind == css::RuleKind::Scope;
        int& group = scope ? inside.scope : inside.container;
        groups_.push_back({rule, group});
        group = static_cast<int>(groups_.size()) - 1;
        if (scope) inside.style = nullptr;
        if (scope && !layers.naming) {
          for (const auto* list : {&rule->scopeStart(), &rule->scopeEnd()}) {
            if (!*list) continue;
            for (const css::ComplexSelector& selector : **list) features_.AddReaching(selector);
          }
        }
        Walk(rule->rules, inside, layers);
        break;
      }
      case css::RuleKind::Import: {
        const css::CssStyleSheet* imported = rule->importedSheet();
        if (imported && imported->disabled) break;
        if (rule->media && !css::MediaListMatches(rule->media->queries, *media_)) break;
        if (!rule->supportsText().empty() && !Supported(rule->supportsText().str())) break;
        Place inside = place;
        if (!rule->layerName().empty()) {
          inside.layerName = Layers::Child(place.layerName, rule->layerName() == "\x01" ? layers.Anonymous() : rule->layerName().str());
          layers.Name(inside.layerName);
          inside.layer = layerBase_ + layers.RankOf(inside.layerName);
        }
        if (imported) Walk(imported->rules, inside, layers);
        break;
      }
      case css::RuleKind::LayerBlock: {
        Place inside = place;
        inside.layerName = Layers::Child(place.layerName, rule->name().empty() ? layers.Anonymous() : rule->name().str());
        layers.Name(inside.layerName);
        inside.layer = layerBase_ + layers.RankOf(inside.layerName);
        Walk(rule->rules, inside, layers);
        break;
      }
      case css::RuleKind::Keyframes: {
        if (layers.naming) break;
        KeyframesWinner& winner = keyframes_[std::string(rule->name())];
        const uint32_t order = ++keyframesSeen_;
        // (A later layer wins, an unlayered rule over a layered one, and a later rule over an earlier.)
        if (!winner.rule || place.layer > winner.layer || (place.layer == winner.layer && order > winner.order)) winner = {rule, place.layer, order};
        break;
      }
      case css::RuleKind::LayerStatement: {
        const std::string& names = rule->layerName();
        for (size_t start = 0; start < names.size();) {
          const size_t comma = names.find(", ", start);
          layers.Name(Layers::Child(place.layerName, names.substr(start, comma == std::string::npos ? std::string::npos : comma - start)));
          if (comma == std::string::npos) break;
          start = comma + 2;
        }
        break;
      }
      case css::RuleKind::StartingStyle: {
        g_anyStarting.store(true, std::memory_order_relaxed);
        Place inside = place;
        inside.starting = true;
        Walk(rule->rules, inside, layers);
        break;
      }
      default: break;
    }
  }
}

void RuleSet::AddBare(const css::CssRule& rule, const Place& place) {
  if (Kept(place)) return;
  bare_.push_back(static_cast<uint32_t>(rules_.size()));
  rules_.push_back({&rule, place.container, place.scope, place.layer, place.starting});
  Sign(rules_.back(), rule, 0);
}

void RuleSet::Sign(const Rule& rule, const css::CssRule& selectors, uint32_t key) {
  uint64_t id = 14695981039346656037ull;
  const auto mix = [&](uint64_t value) { id = (id ^ value) * 1099511628211ull; };
  mix(rule.rule->serial);
  mix(reinterpret_cast<uintptr_t>(selectors.selectors.get()));
  // (Its own, or those of a rule its & stands for.)
  for (const css::CssRule* up = rule.rule; up; up = up->parentRule) mix(up->selectorsChanged);
  mix(rule.rule->style ? rule.rule->style->items.Generation() : 0);
  mix(static_cast<uint64_t>(rule.layer));
  mix(rule.starting);
  for (const int first : {rule.container, rule.scope}) {
    for (int group = first; group >= 0; group = groups_[static_cast<size_t>(group)].outer) mix(groups_[static_cast<size_t>(group)].rule->serial);
    mix(1);
  }
  signature_->push_back({id, key});
  signedBy_.push_back(static_cast<uint32_t>(rules_.size() - 1));
}

void RuleSet::Add(const css::CssRule& rule, const css::CssRule& selectors, const Place& place) {
  // (One with nothing to match is not among the rules: each of those has an entry in the signature.)
  if (std::all_of(selectors.selectors->begin(), selectors.selectors->end(), [](const css::ComplexSelector& s) { return s.compounds.empty(); })) return;
  if (Kept(place)) return;
  const auto number = static_cast<uint32_t>(rules_.size());
  rules_.push_back({&rule, place.container, place.scope, place.layer, place.starting});
  for (const css::ComplexSelector& selector : *selectors.selectors) {
    if (selector.compounds.empty()) continue;
    if (signingOnly_) {
      Sign(rules_.back(), selectors, 0);
      continue;
    }
    const std::vector<SimpleSelector>& last = selector.compounds.back().simples;
    if (!last.empty() && last.back().kind == SimpleSelector::Kind::PseudoElement && (last.back().name == "slotted" || last.back().name == "part")) {
      Reaching reaching{number, selector, last.back().value, css::SpecificityOf(selector)};
      reaching.head.compounds.back().simples.pop_back();
      if (reaching.head.compounds.back().simples.empty()) {
        SimpleSelector universal;
        universal.kind = SimpleSelector::Kind::Universal;
        reaching.head.compounds.back().simples.push_back(universal);
      }
      features_.AddReaching(reaching.head);
      Sign(rules_.back(), selectors, 0);
      (last.back().name == "slotted" ? slotted_ : parts_).push_back(std::move(reaching));
      continue;
    }
    features_.Add(selector);
    Sign(rules_.back(), selectors, Invalidation::KeyOf(selector.compounds.back()));
    const auto at = static_cast<uint32_t>(selectors_.size());
    if (!selectors.compiled) {
      auto all = std::make_shared<std::vector<CompiledSelector>>();
      all->reserve(selectors.selectors->size());
      for (const css::ComplexSelector& each : *selectors.selectors) all->emplace_back(each);
      selectors.compiled = std::move(all);
    }
    const size_t which = static_cast<size_t>(&selector - selectors.selectors->data());
    selectors_.push_back({number, std::shared_ptr<const CompiledSelector>(selectors.compiled, &(*selectors.compiled)[which]), css::SpecificityOf(selector)});
    bool pseudo = false;
    for (const SimpleSelector& simple : selector.compounds.back().simples) pseudo = pseudo || simple.kind == SimpleSelector::Kind::PseudoElement;
    Index& index = index_[pseudo];
    if (pseudo && rule.style) {
      // (Looked at without the declarations being made: a rule left as text says whether it has a content declaration. A var() in it gives no content: no shorthand
      // but all, which is never left as text, has content in it.)
      if (rule.style->items.Pending()) selectors_.back().content = rule.style->items.PendingFlags() & css::DeclarationItems::kContent;
      else selectors_.back().content = std::any_of(rule.style->items.begin(), rule.style->items.end(), [](const css::DeclarationEntry& e) { return e.name == "content" || e.name == "all"; });
      if (selectors_.back().content) ++contentSelectors_;
    }
    if (!PutByKey(index, selector.compounds.back(), at)) index.any.push_back(at);
  }
}

// (By the rightmost compound: an id before a class before a name, as the rarer it is the fewer elements look at the selector. False where nothing in it is asked of
// every element the selector can be for.)
bool RuleSet::PutByKey(Index& index, const css::CompoundSelector& compound, uint32_t at) {
  const SimpleSelector* id = nullptr;
  const SimpleSelector* klass = nullptr;
  const SimpleSelector* name = nullptr;
  const SimpleSelector* attribute = nullptr;
  const SimpleSelector* choice = nullptr;
  bool root = false;
  for (const SimpleSelector& simple : compound.simples) {
    if (simple.kind == SimpleSelector::Kind::Id) id = &simple;
    else if (simple.kind == SimpleSelector::Kind::Class) klass = &simple;
    else if (simple.kind == SimpleSelector::Kind::Type) name = &simple;
    else if (simple.kind == SimpleSelector::Kind::Attribute) attribute = &simple;
    else if (simple.kind == SimpleSelector::Kind::Pseudo && simple.pseudo == css::PseudoClass::Root) root = true;
    else if ((simple.kind == SimpleSelector::Kind::Is || simple.kind == SimpleSelector::Kind::Where) && simple.list && !simple.list->empty()) choice = &simple;
  }
  // (An HTML element has its name and its attributes' names in lower case, another as it was written.)
  const auto both = [&](std::unordered_map<std::string_view, std::vector<uint32_t>>& map, const dom::Name& written) {
    std::string lowered = written.str();
    for (char& c : lowered) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    map[dom::Name(lowered).str()].push_back(at);
    if (lowered != written.str()) map[written.str()].push_back(at);
  };
  if (id) index.byId[id->name.str()].push_back(at);
  else if (klass) index.byClass[klass->name.str()].push_back(at);
  else if (root) index.root.push_back(at);
  else if (name) both(index.byName, name->name);
  else if (attribute) both(index.byAttribute, attribute->name);
  else if (choice) {
    // (One of these: the selector is looked at by whatever any of them asks for, if each asks for something.)
    Index tried;
    for (const css::ComplexSelector& each : *choice->list) {
      if (each.compounds.empty() || !PutByKey(tried, each.compounds.back(), at)) return false;
    }
    const auto take = [](std::unordered_map<std::string_view, std::vector<uint32_t>>& into, const std::unordered_map<std::string_view, std::vector<uint32_t>>& from) {
      for (const auto& [key, list] : from) into[key].push_back(list.front());
    };
    take(index.byId, tried.byId);
    take(index.byClass, tried.byClass);
    take(index.byName, tried.byName);
    take(index.byAttribute, tried.byAttribute);
    if (!tried.root.empty()) index.root.push_back(at);
  } else {
    return false;
  }
  return true;
}

// Whether the element is the one :root is.
static bool IsRootElement(const dom::Element* element) {
  const dom::Node* up = dom::ParentOf(element);
  return up && up->IsDocument();
}

// The scoping roots of the element for the @scope: the elements it is inside of (or is) that <scope-start> matches, or the implicit one; those with no <scope-end>
// element between them and the element, and, in a scope inside another, those inside a root of the outer one.
RuleSet::Roots RuleSet::ScopeRoots(int group, const dom::Element* element, const css::MatchContext& context) const {
  const css::CssRule& scope = *groups_[static_cast<size_t>(group)].rule;
  const int outer = groups_[static_cast<size_t>(group)].outer;
  const Roots outerRoots = outer >= 0 ? ScopeRoots(outer, element, context) : Roots{{context.scope, UINT32_MAX}};
  const dom::Element* implicit = scope.scopeStart() ? nullptr : ImplicitRoot(scope);
  Roots roots;
  for (const auto& [outerRoot, unused] : outerRoots) {
    css::MatchContext inner = context;
    inner.scope = outerRoot;
    uint32_t distance = 0;
    for (const dom::Element* up = element; up; up = ParentElement(up), ++distance) {
      if (scope.scopeStart() ? !css::MatchesAny(*scope.scopeStart(), up, inner) : up != implicit) continue;
      if (outer >= 0 && outerRoot) {
        bool within = false;
        for (const dom::Element* x = up; x && !within; x = ParentElement(x)) within = x == outerRoot;
        if (!within) continue;
      }
      bool limited = false;
      if (scope.scopeEnd()) {
        css::MatchContext end = inner;
        end.scope = up;
        for (const dom::Element* x = element; x && !limited; x = x == up ? nullptr : ParentElement(x)) limited = css::MatchesAny(*scope.scopeEnd(), x, end);
      }
      if (!limited) roots.push_back({up, distance});
    }
  }
  return roots;
}

bool RuleSet::MayGiveContent(const dom::Element* element) const {
  if (contentSelectors_ == 0) return false;  // (no rule gives a pseudo-element content: most sheets)
  const Index& index = index_[1];
  const auto any = [&](const std::vector<uint32_t>& list) { return std::any_of(list.begin(), list.end(), [&](uint32_t at) { return selectors_[at].content; }); };
  const auto at = [&](const std::unordered_map<std::string_view, std::vector<uint32_t>>& map, std::string_view key) {
    const auto found = map.find(key);
    return found != map.end() && any(found->second);
  };
  const ElementAtoms& atoms = AtomsOf(element);
  if (any(index.any) || (IsRootElement(element) && any(index.root)) || (atoms.hasId && at(index.byId, atoms.Id())) || at(index.byName, element->localName.str())) return true;
  if (!index.byAttribute.empty()) {
    for (const dom::Attr* attr : element->AttributesInView()) {
      if (at(index.byAttribute, attr->localName.str())) return true;
    }
  }
  return std::any_of(atoms.List().begin(), atoms.List().end(), [&](const ElementAtoms::Class& c) { return at(index.byClass, atoms.Classes().substr(c.start, c.length)); });
}

void RuleSet::Match(const dom::Element* element, const css::MatchContext& context, const std::function<bool(const css::CssRule&)>& container, std::vector<MatchedRule>& out,
                    const AncestorFilter* above, bool starting, Notes* notes) const {
  const Matching matching(*this);
  const Index& index = index_[context.pseudoElement != nullptr];
  // The lists of the selectors the element may match, by what it is.
  const std::vector<uint32_t>* lists[16];
  size_t listCount = 0;
  std::vector<const std::vector<uint32_t>*> moreLists;
  const auto add = [&](const std::vector<uint32_t>& list) {
    if (list.empty()) return;
    if (listCount < std::size(lists)) lists[listCount++] = &list;
    else moreLists.push_back(&list);
  };
  add(index.any);
  if (!index.root.empty() && IsRootElement(element)) add(index.root);
  const auto take = [&](const std::unordered_map<std::string_view, std::vector<uint32_t>>& map, std::string_view key) {
    if (map.empty()) return;
    const auto found = map.find(key);
    if (found != map.end()) add(found->second);
  };
  const ElementAtoms& atoms = AtomsOf(element);
  if (atoms.hasId) take(index.byId, atoms.Id());
  for (const ElementAtoms::Class& c : atoms.List()) take(index.byClass, atoms.Classes().substr(c.start, c.length));
  take(index.byName, element->localName.str());
  if (!index.byAttribute.empty()) {
    for (const dom::Attr* attr : element->AttributesInView()) take(index.byAttribute, attr->localName.str());
  }
  // (The selectors are numbered in the order of the rules: in order, they are in cascade order, and a class twice on the element is one.) Each list is in
  // order already, as the selectors were added: they are merged, which was a sort of all of them for each element (the most of the time of a restyle of a page
  // with thousands of rules).
  std::vector<uint32_t> candidates;
  {
    size_t total = 0;
    bool ordered = true;
    const auto each = [&](auto&& f) {
      for (size_t i = 0; i < listCount; ++i) f(*lists[i]);
      for (const std::vector<uint32_t>* list : moreLists) f(*list);
    };
    each([&](const std::vector<uint32_t>& list) {
      total += list.size();
      if (ordered && !std::is_sorted(list.begin(), list.end())) ordered = false;
    });
    candidates.reserve(total);
    if (!ordered) {
      each([&](const std::vector<uint32_t>& list) { candidates.insert(candidates.end(), list.begin(), list.end()); });
      std::sort(candidates.begin(), candidates.end());
    } else if (listCount > 0) {
      candidates.assign(lists[0]->begin(), lists[0]->end());
      std::vector<uint32_t> merged;
      bool firstList = true;
      each([&](const std::vector<uint32_t>& list) {
        if (firstList) { firstList = false; return; }
        merged.clear();
        merged.reserve(candidates.size() + list.size());
        std::merge(candidates.begin(), candidates.end(), list.begin(), list.end(), std::back_inserter(merged));
        candidates.swap(merged);
      });
    }
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
  }

  std::unordered_map<int, bool> held;
  const std::function<bool(int)> holds = [&](int group) {
    if (group < 0) return true;
    const auto found = held.find(group);
    if (found != held.end()) return found->second;
    const Group& g = groups_[static_cast<size_t>(group)];
    const bool result = holds(g.outer) && container(*g.rule);
    held.emplace(group, result);
    return result;
  };
  std::unordered_map<int, Roots> scopes;
  const auto rootsOf = [&](int group) -> const Roots& {
    const auto found = scopes.find(group);
    if (found != scopes.end()) return found->second;
    return scopes.emplace(group, ScopeRoots(group, element, context)).first->second;
  };

  const size_t first = out.size();
  std::vector<uint32_t> numbers;  // of what is in `out`, in rules_
  const auto matched = [&](uint32_t number, css::Specificity specificity, uint32_t proximity) {
    for (size_t i = numbers.size(); i-- > 0 && numbers[i] == number;) {
      MatchedRule& same = out[first + i];
      if (same.proximity != proximity) continue;
      if (same.specificity < specificity) same.specificity = specificity;
      return;
    }
    const Rule& rule = rules_[number];
    numbers.push_back(number);
    out.push_back({rule.rule, specificity, rule.layer, proximity});
  };
  if (notes && !bare_.empty()) notes->other = true;
  for (const uint32_t at : candidates) {
    const Selector& selector = selectors_[at];
    const Rule& rule = rules_[selector.rule];
    if (notes) {
      if (rule.starting && !starting) continue;
      if (rule.scope >= 0) notes->other = true;
      else {
        // (What the elements above lack is a matter of their names and attributes: it is so for all that are alike, and nothing to note. A page with a rule
        // .cN:hover > b for each of a thousand N had a thousand notes of each b, sixteen kilobytes of each kind of element kept.)
        if (above && !selector.compiled->CanMatch(*above)) continue;
        const bool yes = selector.compiled->Matches(element, context);
        if (!selector.compiled->Pure()) notes->impure.push_back({at, yes});
        if (yes && holds(rule.container)) matched(selector.rule, selector.specificity, UINT32_MAX);
        continue;
      }
    }
    if (above && !selector.compiled->CanMatch(*above)) continue;
    if (rule.starting && !starting) continue;
    if (rule.scope < 0) {
      if (selector.compiled->Matches(element, context) && holds(rule.container)) matched(selector.rule, selector.specificity, UINT32_MAX);
      continue;
    }
    for (const auto& [root, distance] : rootsOf(rule.scope)) {
      css::MatchContext scoped = context;
      scoped.scope = root;
      if (selector.compiled->Matches(element, scoped) && holds(rule.container)) matched(selector.rule, selector.specificity, distance);
    }
  }
  if (bare_.empty()) return;
  bool added = false;
  for (const uint32_t number : bare_) {
    const Rule& rule = rules_[number];
    if (rule.starting && !starting) continue;
    for (const auto& [root, distance] : rootsOf(rule.scope)) {
      if (root != element || context.pseudoElement || !holds(rule.container)) continue;
      matched(number, css::Specificity(), distance);
      added = true;
    }
  }
  if (!added) return;
  std::vector<std::pair<uint32_t, MatchedRule>> ordered;
  for (size_t i = 0; i < numbers.size(); ++i) ordered.push_back({numbers[i], out[first + i]});
  std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  for (size_t i = 0; i < ordered.size(); ++i) out[first + i] = ordered[i].second;
}

void RuleSet::MatchSlotted(const dom::Element* element, const dom::Element* slot, const css::MatchContext& context, const std::function<bool(const css::CssRule&)>& container,
                           std::vector<MatchedRule>& out) const {
  const Matching matching(*this);
  // (The arguments of ::slotted() are the same few texts: each is parsed once.)
  static std::unordered_map<std::string, std::optional<css::SelectorList>> arguments;
  uint32_t last = UINT32_MAX;
  for (const Reaching& reaching : slotted_) {
    auto parsed = arguments.find(reaching.argument);
    if (parsed == arguments.end()) parsed = arguments.emplace(reaching.argument, css::ParseSelectorList(reaching.argument)).first;
    if (!parsed->second) continue;
    // (The slot is what the rest of the selector is about; the argument is about the slotted element.)
    if (!css::MatchesComplex(reaching.head, slot, context)) continue;
    const css::ComplexSelector* argument = nullptr;
    for (const css::ComplexSelector& selector : *parsed->second) {
      if (selector.compounds.size() == 1 && css::MatchesComplex(selector, element, css::MatchContext())) {
        argument = &selector;
        break;
      }
    }
    if (!argument) continue;
    css::Specificity specificity = reaching.specificity;
    const css::Specificity extra = css::SpecificityOf(*argument);
    specificity.ids += extra.ids;
    specificity.classes += extra.classes;
    specificity.types += extra.types;
    Take(reaching.rule, specificity, -1, container, last, out);
  }
}

void RuleSet::MatchPart(const dom::Element* host, const std::vector<std::string>& names, const css::MatchContext& context, int distance, const std::function<bool(const css::CssRule&)>& container,
                        std::vector<MatchedRule>& out) const {
  const Matching matching(*this);
  uint32_t last = UINT32_MAX;
  for (const Reaching& reaching : parts_) {
    bool named = true;
    const std::string& words = reaching.argument;
    for (size_t start = words.find_first_not_of(" \t\n\r\f"); named && start != std::string::npos;) {
      const size_t end = words.find_first_of(" \t\n\r\f", start);
      named = std::find(names.begin(), names.end(), words.substr(start, end == std::string::npos ? end : end - start)) != names.end();
      start = end == std::string::npos ? end : words.find_first_not_of(" \t\n\r\f", end);
    }
    if (named && css::MatchesComplex(reaching.head, host, context)) Take(reaching.rule, reaching.specificity, distance, container, last, out);
  }
}

// (A rule of several selectors that matched is taken once, with the highest of them.)
void RuleSet::Take(uint32_t number, css::Specificity specificity, int context, const std::function<bool(const css::CssRule&)>& container, uint32_t& last, std::vector<MatchedRule>& out) const {
  const Rule& rule = rules_[number];
  if (rule.starting) return;  // (::slotted() and ::part() in @starting-style: not yet)
  for (int group = rule.container; group >= 0; group = groups_[static_cast<size_t>(group)].outer) {
    if (!container(*groups_[static_cast<size_t>(group)].rule)) return;
  }
  if (number == last) {
    if (out.back().specificity < specificity) out.back().specificity = specificity;
    return;
  }
  last = number;
  out.push_back({rule.rule, specificity, rule.layer, UINT32_MAX, context});
}

}  // namespace solar::style
