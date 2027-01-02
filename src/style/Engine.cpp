/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Engine.h"

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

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

bool SameOutside(const Environment& a, const Environment& b) {
  return a.containerWidth == b.containerWidth && a.containerHeight == b.containerHeight && a.containerVertical == b.containerVertical && a.viewportWidth == b.viewportWidth &&
         a.viewportHeight == b.viewportHeight && a.registered == b.registered && a.prefersDark == b.prefersDark && a.metaScheme == b.metaScheme &&
         a.legend == b.legend;
}

// ... as it bears on the two styles: the size of the viewport only where one of them can tell it (a viewport unit, or what animations give).
bool SameOutsideFor(const ComputedStyle& a, const Environment& now, bool viewported) {
  const Environment& was = a.MadeIn();
  if (viewported && (was.viewportWidth != now.viewportWidth || was.viewportHeight != now.viewportHeight)) return false;
  return was.containerWidth == now.containerWidth && was.containerHeight == now.containerHeight && was.containerVertical == now.containerVertical &&
         was.registered == now.registered && was.prefersDark == now.prefersDark && was.metaScheme == now.metaScheme && was.legend == now.legend;
}

bool SameOutside(const ComputedStyle& a, const ComputedStyle& b) { return SameOutsideFor(a, b.MadeIn(), a.Viewported() || b.Viewported()); }

bool SameValue(const Value& a, const Value& b) {
  return a.kind == b.kind && a.unit == b.unit && a.keyword == b.keyword && a.rgba == b.rgba && a.number == b.number && a.tokens == b.tokens;
}

// Whether a child can tell that the property is another here: it inherits it, or its own computing looks at it.
bool ChildrenRead(PropertyId property) {
  static const PropertyId looked[] = {PropertyIdOf("display"), PropertyIdOf("grid-lanes-direction"), PropertyIdOf("grid-template-columns"), PropertyIdOf("grid-template-rows")};
  return Definition(property).inherited || std::find(std::begin(looked), std::end(looked), property) != std::end(looked);
}

// Whether two lists sorted by property differ only in what children do not read.
template <class T, class Alike>
bool AlikeForChildren(const std::vector<T>& a, const std::vector<T>& b, Alike&& alike) {
  size_t i = 0, j = 0;
  while (i < a.size() || j < b.size()) {
    if (j == b.size() || (i < a.size() && a[i].property < b[j].property)) {
      if (ChildrenRead(a[i++].property)) return false;
    } else if (i == a.size() || b[j].property < a[i].property) {
      if (ChildrenRead(b[j++].property)) return false;
    } else {
      if (!alike(a[i], b[j]) && ChildrenRead(a[i].property)) return false;
      ++i;
      ++j;
    }
  }
  return true;
}

bool SameCustoms(const ComputedStyle& a, const ComputedStyle& b) {
  return std::equal(a.CustomWinners().begin(), a.CustomWinners().end(), b.CustomWinners().begin(), b.CustomWinners().end(),
                    [](const CustomDeclared& x, const CustomDeclared& y) { return x.name == y.name && x.important == y.important && x.tokens == y.tokens; });
}

// Whether what inherits from the one would be the same on the other (their own parents being alike).
bool SameForChildren(const ComputedStyle& a, const ComputedStyle& b) {
  return SameOutside(a, b) && SameCustoms(a, b) &&
         (a.From() == b.From() || AlikeForChildren(a.Winners(), b.Winners(), [](const Won& x, const Won& y) { return SameDeclaration(*x.declared, *y.declared); })) &&
         AlikeForChildren(a.FromAnimations(), b.FromAnimations(), [](const Animated& x, const Animated& y) { return SameValue(x.value, y.value); });
}

// ... and for the style without what animations give.
bool SameStillForChildren(const ComputedStyle& a, const ComputedStyle& b) {
  return SameOutside(a, b) && SameCustoms(a, b) &&
         (a.From() == b.From() || AlikeForChildren(a.Winners(), b.Winners(), [](const Won& x, const Won& y) { return SameDeclaration(*x.declared, *y.declared); }));
}

// Whether the two are made of the same, but for the parent.
bool SameMaking(const ComputedStyle& a, const ComputedStyle& b) {
  return SameOutside(a, b) &&
         (a.From() == b.From() ||
          (std::equal(a.Winners().begin(), a.Winners().end(), b.Winners().begin(), b.Winners().end(),
                      [](const Won& x, const Won& y) { return x.property == y.property && x.rank == y.rank && SameDeclaration(*x.declared, *y.declared); }) &&
           SameCustoms(a, b)));
}

// Whether a style made of these is the one there is.
bool Same(const ComputedStyle& a, const ComputedStyle& b) { return a.Parent() == b.Parent() && SameMaking(a, b); }

// Whether the element has one of the keys (those AncestorFilter::HashOf makes of its id, classes and name).
template <class F>
void ForEachKey(const dom::Element* element, F&& f) {
  const ElementAtoms& atoms = AtomsOf(element);
  if (atoms.hasId) f(AncestorFilter::HashOf(AncestorFilter::Key::Id, atoms.Id()));
  for (const ElementAtoms::Class& c : atoms.List()) f(AncestorFilter::HashOf(AncestorFilter::Key::Class, atoms.Classes().substr(c.start, c.length)));
  f(AncestorFilter::HashOf(AncestorFilter::Key::Name, element->localName.str()));
  for (const dom::Attr* attribute : element->AttributesInView()) f(AncestorFilter::HashOf(AncestorFilter::Key::Attribute, attribute->localName.str()));
}

// The attributes a pseudo-class is answered from.
bool SaysAState(std::string_view name) {
  static const std::string_view names[] = {"autocomplete", "checked", "contenteditable", "dir", "disabled", "form", "href", "inert", "lang", "list", "max", "maxlength", "min", "minlength",
                                           "multiple", "name", "open", "pattern", "placeholder", "popover", "readonly", "required", "selected", "step", "type", "value"};
  // (:fullscreen, :popover-open and the like are kept in attributes of the browser's own.)
  return name.starts_with("data-solar-") || std::find(std::begin(names), std::end(names), name) != std::end(names);
}

// In a document: what is not has no group yet.
bool Connected(const dom::Element* element) {
  const dom::Element* top = element;
  while (dom::Element* up = Above(top)) top = up;
  return dom::ParentOf(top) && dom::ParentOf(top)->IsDocument();
}

// The attributes that say of one control what is so of others too.
bool SaysAGroup(std::string_view name) {
  static const std::string_view names[] = {"checked", "disabled", "form", "max", "min", "multiple", "name", "pattern", "required", "selected", "step", "type", "value"};
  return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

bool OfAGroup(const dom::Element* element) {
  static const std::string_view names[] = {"input", "option", "optgroup", "select", "button", "textarea", "form", "fieldset"};
  return element->IsHtml() && std::find(std::begin(names), std::end(names), std::string_view(element->localName.str())) != std::end(names);
}

// Whether a change of one child of the element can make it :empty or not where it was the other: not when another child than that one keeps it from being empty.
// The engine is told of a child put in or taken out before it is (see dom::Link, dom::Unlink): two children that count are one at least after; of a text that
// changed, after it did (`changed`): one other child that counts is enough. A list that is added to was not empty before and is not after, and what :empty says
// of it and of what is under it is as it was: every comment added to a list of them had all the comments, and what is in them, looked at again.
// SOLAR_EMPTY_ALWAYS=1: every change, as it was.
bool EmptinessMayChange(const dom::Element* element, const dom::Node* changed) {
  static const bool always = std::getenv("SOLAR_EMPTY_ALWAYS") != nullptr;
  if (always) return true;
  int counting = 0;
  for (const dom::Node* child = element->firstChild; child; child = child->nextSibling) {
    if (child == changed) continue;
    if (child->IsElement() || (child->IsText() && !static_cast<const dom::CharacterData*>(child)->data.empty())) {
      if (++counting >= (changed ? 1 : 2)) return false;
    }
  }
  return true;
}

// The element and all that is under it.
const Invalidation::Effect& Subtree() {
  static const Invalidation::Effect effect{Invalidation::kSelf | Invalidation::kBelow, std::make_shared<Invalidation::Keys>(Invalidation::Keys{true, {}}), {}, {}, {}};
  return effect;
}

// What animations give the element, or the pseudo-element of it.
void ReadAnimated(const dom::Element* element, const std::string& pseudo, std::vector<Animated>& out, std::vector<CustomDeclared>& custom) {
  const auto& all = element->AnimatedValuesInView();
  const auto own = all.find(pseudo);
  if (own == all.end()) return;
  for (const auto& [name, text] : own->second) {
    auto tokens = std::make_shared<const css::ComponentValues>(css::ParseComponentValues(text));
    if (name.starts_with("--")) {
      const auto at = std::lower_bound(custom.begin(), custom.end(), name, [](const CustomDeclared& c, const std::string& n) { return c.name < n; });
      if (at != custom.end() && at->name == name) {
        if (!at->important) at->tokens = std::move(tokens);
      } else {
        custom.insert(at, {name, std::move(tokens), false});
      }
      continue;
    }
    const PropertyId property = PropertyIdOf(name);
    if (property == kNoProperty) continue;
    Value value = ParseValue(property, *tokens);
    if (!value.Valid()) {
      value.kind = Value::Kind::Other;
      value.tokens = std::move(tokens);
    }
    out.push_back({property, std::move(value)});
  }
  std::sort(out.begin(), out.end(), [](const Animated& a, const Animated& b) { return a.property < b.property; });
}

// 1 for revert (the declarations of the same origin are left out), 2 for revert-layer (those of the same layer of it), 0 for another word.
// (revert-rule is not yet taken: it stays what won.)
int Reverts(std::string_view word) {
  std::string lowered(word);
  for (char& c : lowered) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
  }
  return lowered == "revert" ? 1 : lowered == "revert-layer" ? 2 : 0;
}

bool OfAuthor(const Precedence& p) { return p.origin == 1 || p.origin == 2; }

// What applies when what the winner says to leave out is left out, as often as what is then found says so again; null where nothing is left.
template <class D, class Mine, class Says>
const D* RollBack(const std::vector<std::pair<const D*, Precedence>>& offered, const D* winner, Precedence& precedence, Mine mine, Says says) {
  int how = says(*winner);
  if (!how) return winner;
  std::vector<std::pair<const D*, Precedence>> left;
  for (const auto& entry : offered) {
    if (mine(*entry.first) && entry.first != winner) left.push_back(entry);
  }
  while (how) {
    std::erase_if(left, [&](const auto& entry) {
      if (how == 1) return OfAuthor(entry.second) == OfAuthor(precedence);
      return OfAuthor(entry.second) == OfAuthor(precedence) && entry.second.layer == precedence.layer && entry.second.origin == precedence.origin;
    });
    if (left.empty()) return nullptr;
    size_t top = 0;
    for (size_t i = 1; i < left.size(); ++i) {
      if (left[i].second.Beats(left[top].second)) top = i;
    }
    winner = left[top].first;
    precedence = left[top].second;
    left.erase(left.begin() + static_cast<std::ptrdiff_t>(top));
    how = says(*winner);
  }
  return winner;
}

}  // namespace

const RuleSet* Engine::Rules(dom::Node* tree, bool host) {
  // (The document's own are asked for by every match: found once for a version. A shadow tree's are asked each time, as another may come to its address.)
  const bool document = !host && tree->IsDocument();
  const bool view = dom::InCommittedView();
  if (document && documentRulesAt_ == version_ && documentRulesTree_ == tree && documentRulesView_ == view) return documentRules_;
  const RuleSet* set = sources_.rules(tree, host);
  if (document) {
    documentRules_ = set;
    documentRulesTree_ = tree;
    documentRulesView_ = view;
    documentRulesAt_ = version_;
  }
  if (set && std::find(merged_.begin(), merged_.end(), set->Serial()) == merged_.end()) {
    merged_.push_back(set->Serial());
    features_.Merge(set->Features());
  }
  return set;
}

const AncestorFilter& Engine::FilterAbove(const dom::Element* element) {
  static const AncestorFilter nothing;
  if (filtersAt_ != clock_ || filtersView_ != dom::InCommittedView()) {
    filters_.clear();
    filtersAt_ = clock_;
    filtersView_ = dom::InCommittedView();
  }
  std::vector<const dom::Element*> missing;
  size_t known = 0;
  for (const dom::Element* up = Above(const_cast<dom::Element*>(element)); up; up = Above(const_cast<dom::Element*>(up))) {
    size_t at = filters_.size();
    while (at > 0 && filters_[at - 1].first != up) --at;
    if (at > 0) {
      known = at;
      break;
    }
    missing.push_back(up);
  }
  filters_.erase(filters_.begin() + static_cast<std::ptrdiff_t>(known), filters_.end());
  for (size_t i = missing.size(); i-- > 0;) {
    AncestorFilter filter = filters_.empty() ? nothing : filters_.back().second;
    filter.AddElement(missing[i]);
    filters_.emplace_back(missing[i], filter);
  }
  return filters_.empty() ? nothing : filters_.back().second;
}

namespace {

// What makes two elements alike is what the selectors look at, and the attributes whose values are style of their own (presentational hints, the style
// attribute, the language and the direction). Of the other attributes of an HTML element, where no selector of the page's rules or of the user agent's looks at
// one, only that it is there counts, not its value: an id, a link, a picture, what script keeps on an element, the attributes of a custom element. (The values of
// every attribute of the element and of each one above it made the elements of a feed of posts, each with its own id and links, alike to none: 2 in 100 shared a
// style.) A selector that asks only whether an attribute is there, as [thingid] does, does not make its value count. Only of HTML elements: the attributes of SVG
// and MathML are much of their style.
bool ValueIsStyle(std::string_view name) {
  static const std::unordered_set<std::string_view> names = {
      "style", "class", "lang", "dir", "type", "hidden", "align", "background", "bgcolor", "border", "bordercolor", "cellpadding", "cellspacing", "clear",
      "color", "face", "height", "hspace", "noshade", "nowrap", "size", "text", "valign", "vspace", "width", "marginheight", "marginwidth", "leftmargin",
      "rightmargin", "topmargin", "bottommargin", "link", "vlink", "alink", "frameborder", "rules", "frame", "span", "char", "charoff", "start", "reversed",
      "open", "multiple", "disabled", "readonly", "required", "checked", "selected", "popover", "inert", "is", "contenteditable", "translate", "xmlns"};
  return names.count(name) != 0;
}

}  // namespace

const Engine::Identity* Engine::IdentityOf(const dom::Element* element) {
  const bool view = dom::InCommittedView();
  // (What the values of the attributes count for goes by what the rules of the document look at: made again with them.)
  static const bool allValues = std::getenv("SOLAR_IDENTITY_ALL_VALUES") != nullptr;
  const RuleSet* rules = !allValues && element->nodeDocument ? Rules(element->nodeDocument, false) : nullptr;
  // (An identity is made of the element's name and attributes, its parent's identity and the document's rules: it is kept with the element, good until its
  // attributes change or the rules do. Kept for a clock, it was made again for every element after each change anywhere: three and more times for each element of a
  // page as it loaded.)
  static const bool byClock = std::getenv("SOLAR_IDENTITY_BY_CLOCK") != nullptr;
  if ((byClock && identityClock_ != clock_) || identityView_ != view || identityRules_ != rules || identityVersion_ != version_ || identityEpoch_ == 0) {
    identityOf_.clear();
    identityClock_ = clock_;
    identityView_ = view;
    identityRules_ = rules;
    identityVersion_ = version_;
    // (Of all the engines: an element that moves to another document keeps what this one gave it.)
    static uint32_t epochs = 0;
    epochs = (epochs + 1) & 0x7FFFFFFF;
    if (epochs == 0) epochs = 1;
    identityEpoch_ = epochs;
  }
  return IdentityIn(element, rules, byClock);
}

// (Of the element and the ones above it, with what was worked out above for the first of them: the rules, the epoch. Worked out again for each of the ones above, it was
// most of the cost of an identity kept.)
const Engine::Identity* Engine::IdentityIn(const dom::Element* element, const RuleSet* rules, bool byClock) {
  static const bool noClassFilter = std::getenv("SOLAR_IDENTITY_ALL_CLASSES") != nullptr;
  constexpr uint32_t kNamedClassBits = 1u << 16;
  // (As AtomsOf hashes a class: ElementAtoms::Class::hash.)
  const auto ClassHash = [](std::string_view word) {
    uint32_t h = 2166136261u;
    for (const char c : word) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
    return h;
  };
  const auto IsClassSpace = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; };
  ElementAtoms* atoms = nullptr;
  if (byClock) {
    if (const auto found = identityOf_.find(element); found != identityOf_.end()) return found->second;
  } else {
    atoms = const_cast<ElementAtoms*>(&AtomsOf(element));
  }
  const dom::Node* up = dom::ParentOf(element);
  const Identity* parent = nullptr;
  bool inDocument = false;
  if (up && up->IsDocument()) inDocument = true;
  else if (up && up->IsElement()) {
    parent = IdentityIn(static_cast<const dom::Element*>(up), rules, byClock);
    inDocument = parent->inDocument;
  }
  if (atoms && atoms->identity && atoms->identityEpoch == identityEpoch_) {
    const Identity* kept = static_cast<const Identity*>(atoms->identity);
    if (kept->parent == parent && kept->inDocument == inDocument) return kept;
  }
  static std::string text;
  text.clear();
  text.append(element->namespaceUri.str()).push_back('\x1f');
  text.append(element->localName.str()).push_back('\x1e');
  const bool html = rules && element->namespaceUri == dom::kHtmlNamespace;
  for (const dom::Attr* attribute : element->AttributesInView()) {
    text.append(attribute->namespaceUri.str()).push_back('\x1f');
    text.append(attribute->localName.str()).push_back('\x1f');
    const std::string_view name = attribute->localName.str();
    bool value = true;
    if (html && attribute->namespaceUri.str().empty() && !ValueIsStyle(name)) {
      const Invalidation& features = rules->Features();
      if (name == "id") value = features.OfId(attribute->Value()) || features.ReadsValueOf(name) || (sources_.agentLooksAt && sources_.agentLooksAt(name));
      else value = features.ReadsValueOf(name) || !sources_.agentLooksAt || sources_.agentLooksAt(name);
    }
    if (value && html && name == "class" && attribute->namespaceUri.str().empty() && !noClassFilter && !rules->Features().ReadsValueOf(name)) {
      // (Of the classes, only those a selector names: a class no rule looks at, as a script's hook or a number of its own, is nothing to the style. The comments
      // of a thread each had a class of their own, and nothing under them was alike to anything.)
      if (namedClassesRules_ != rules || namedClassesVersion_ != version_ || namedClasses_.empty()) {
        namedClasses_.assign(kNamedClassBits / 64, 0);
        rules->Features().ForEachClass([&](std::string_view named) {
          const uint32_t bit = ClassHash(named) & (kNamedClassBits - 1);
          namedClasses_[bit >> 6] |= uint64_t{1} << (bit & 63);
        });
        namedClassesRules_ = rules;
        namedClassesVersion_ = version_;
      }
      // (A class whose bit is set may be another than the one named: it is kept, which is never wrong. The names are kept with A to Z in lower case, and the bits are of
      // them: a class with a capital letter in it is kept too.)
      const auto keep = [&](std::string_view word, uint32_t hash) {
        if ((namedClasses_[(hash & (kNamedClassBits - 1)) >> 6] >> (hash & 63)) & 1) return true;
        return std::any_of(word.begin(), word.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
      };
      const std::string& all = attribute->Value();
      if (atoms && atoms->words && atoms->Classes() == std::string_view(all)) {
        // (The classes taken apart already, with their hashes: AtomsOf.)
        for (const ElementAtoms::Class& c : atoms->List()) {
          const std::string_view word = atoms->Classes().substr(c.start, c.length);
          if (keep(word, c.hash)) text.append(word).push_back(' ');
        }
      } else {
        for (size_t at = 0; at < all.size();) {
          while (at < all.size() && IsClassSpace(all[at])) ++at;
          size_t end = at;
          while (end < all.size() && !IsClassSpace(all[end])) ++end;
          const std::string_view word = std::string_view(all).substr(at, end - at);
          if (end > at && keep(word, ClassHash(word))) text.append(word).push_back(' ');
          at = end;
        }
      }
    } else if (value) {
      text.append(attribute->Value());
    }
    text.push_back(value ? '\x1e' : '\x1d');
  }
  const uint64_t first = std::hash<std::string_view>()(text);
  // (A second hash of another making, eight bytes at a step: the byte at a time of before was most of the cost of an identity.)
  uint64_t second = 0x9e3779b97f4a7c15ull ^ text.size();
  {
    const auto mix = [](uint64_t a, uint64_t b) {
      const unsigned __int128 product = static_cast<unsigned __int128>(a ^ 0xa0761d6478bd642full) * (b ^ 0xe7037ed1a0b428dbull);
      return static_cast<uint64_t>(product) ^ static_cast<uint64_t>(product >> 64);
    };
    size_t at = 0;
    for (; at + 8 <= text.size(); at += 8) {
      uint64_t word;
      std::memcpy(&word, text.data() + at, 8);
      second = ((second << 23) | (second >> 41)) ^ mix(second, word);
    }
    uint64_t tail = 0;
    std::memcpy(&tail, text.data() + at, text.size() - at);
    second = ((second << 23) | (second >> 41)) ^ mix(second, tail ^ (static_cast<uint64_t>(text.size() - at) << 56));
  }
  size_t hash = first ^ (std::hash<const void*>()(parent) * 1099511628211ull) ^ inDocument;
  const Identity*& head = identities_[hash];
  const Identity* found = nullptr;
  for (const Identity* each = head; each; each = each->next) {
    if (each->parent == parent && each->inDocument == inDocument && each->first == first && each->second == second) {
      found = each;
      break;
    }
  }
  if (!found) {
    found = head = &identityStore_.emplace_back(Identity{parent, hash, inDocument, first, second, head});
    ++identityCount_;
  }
  if (atoms) {
    atoms->identity = found;
    atoms->identityEpoch = identityEpoch_;
  } else {
    identityOf_.emplace(element, found);
  }
  return found;
}

const dom::Element* Engine::PointerAnchor(const dom::Element* element, bool& self) {
  const dom::Document* document = element->nodeDocument;
  PointerPaths& paths = pointerPaths_;
  const void* hover = document ? document->HoverInView() : nullptr;
  const void* pressed = document ? document->PressedInView() : nullptr;
  const void* focused = document ? document->FocusedInView() : nullptr;
  const uint64_t structure = dom::StructureVersion(), removals = dom::RemovalCount();
  const bool view = dom::InCommittedView();
  if (paths.serial == 0 || paths.hover != hover || paths.pressed != pressed || paths.focused != focused || paths.structure != structure || paths.removals != removals || paths.view != view) {
    paths.hover = hover;
    paths.pressed = pressed;
    paths.focused = focused;
    paths.structure = structure;
    paths.removals = removals;
    paths.view = view;
    ++paths.serial;
    paths.nodes.clear();
    // (As :hover and :active go up from what is pointed at, and :focus-within from what has the focus: out of a shadow tree to its host.)
    for (const void* start : {hover, pressed, focused}) {
      for (const dom::Node* node = static_cast<const dom::Node*>(start); node;) {
        paths.nodes.push_back(node);
        const dom::Node* up = dom::ParentOf(node);
        if (up && up->IsFragment() && static_cast<const dom::DocumentFragment*>(up)->isShadowRoot) up = static_cast<const dom::DocumentFragment*>(up)->host;
        node = up;
      }
    }
    std::sort(paths.nodes.begin(), paths.nodes.end());
  }
  self = false;
  if (paths.nodes.empty()) return nullptr;
  for (const dom::Node* node = element; node && node->IsElement(); node = dom::ParentOf(node)) {
    if (std::binary_search(paths.nodes.begin(), paths.nodes.end(), static_cast<const void*>(node))) {
      self = node == element;
      return static_cast<const dom::Element*>(node);
    }
  }
  return nullptr;
}

void Engine::SharingFresh() {
  Outside();
  const bool view = dom::InCommittedView();
  // (What was matched holds for the rules, the window and the view it was matched in; and no more of it is kept than a page's worth.)
  if (sharingVersion_ == version_ && sharingOutside_ == outsideNumber_ && sharingView_ == view && sharing_.size() < 16384 && identityCount_ < 65536) return;
  sharing_.clear();
  sharingImpure_ = 0;
  if (identityCount_ >= 65536 || sharingView_ != view) {
    identityOf_.clear();
    identityClock_ = 0;
    identityEpoch_ = 0;  // (the identities are gone: a new number at the next)
    identities_.clear();
    identityStore_.clear();
    identityCount_ = 0;
  }
  sharingVersion_ = version_;
  sharingOutside_ = outsideNumber_;
  sharingView_ = view;
}

std::shared_ptr<const ComputedStyle> Engine::Match(dom::Element* element, const css::MatchContext& context, std::shared_ptr<const ComputedStyle> parent, bool* askedContainers, bool starting) {
  ++matches;
  static const bool stats = std::getenv("SOLAR_STYLE_STATS") != nullptr;
  if (stats && matches % 5000 == 0) std::fprintf(stderr, "style: matches %llu shared %llu missed %llu\n", (unsigned long long)matches, (unsigned long long)sharedHits, (unsigned long long)sharedMisses);
  css::MatchContext matching = context;
  matchedInView_ = matchedInView_ || dom::InCommittedView();
  matching.quirks = sources_.quirks;
  // Whether it can be one of the elements that are alike (see Identity): matched for itself, in the document's tree, with nothing from a shadow tree.
  static const bool noSharing = std::getenv("SOLAR_NO_STYLE_SHARING") != nullptr;
  const Identity* identity = nullptr;
  const RuleSet* documentSet = nullptr;
  size_t sharingKey = 0;
  if (!noSharing && !context.pseudoElement && !context.scope && !context.host && !starting && sources_.agentState && element->nodeDocument && !element->ShadowRootInView() &&
      !dom::AssignedSlotOf(element) && element->AnimatedValuesInView().empty()) {
    SharingFresh();
    identity = IdentityOf(element);
    if (!identity->inDocument) identity = nullptr;
  }
  static std::vector<uint8_t> agentNow;
  if (identity) {
    documentSet = Rules(element->nodeDocument, false);
    sharingKey = identity->hash ^ (std::hash<const void*>()(parent.get()) * 31);
    const auto range = sharing_.equal_range(sharingKey);
    bool agentAsked = false;
    for (auto it = range.first; it != range.second; ++it) {
      const SharedMatch& kept = it->second;
      if (kept.identity != identity || kept.parent != parent || kept.rules != documentSet) continue;
      bool same = true;
      // (Those pure but for the pointer and the focus answer as they did when the same of the elements above is the first on their paths: on a code view of
      // 4000 lines, a dozen :hover and :focus-within selectors asked again of each of 30,000 elements alike were half of the time of its style.)
      static const bool askAll = std::getenv("SOLAR_SHARE_ASK_POINTER") != nullptr;
      int anchored = -1;  // (not worked out yet)
      for (const auto& [selector, yes] : kept.impure) {
        if (!askAll && !kept.anchorSelf && documentSet->SelectorPointerPure(selector)) {
          if (anchored < 0) {
            bool self = false;
            const dom::Element* anchor = PointerAnchor(element, self);
            anchored = !self && anchor == kept.anchor && pointerPaths_.serial == kept.anchorSerial;
          }
          if (anchored) continue;
        }
        if (documentSet->SelectorMatches(selector, element, matching) != yes) {
          same = false;
          break;
        }
      }
      if (!same) continue;
      if (!agentAsked) {
        agentNow.clear();
        sources_.agentState(element, agentNow);
        agentAsked = true;
      }
      if (agentNow != kept.agent) continue;
      ++sharedHits;
      return kept.style;
    }
    ++sharedMisses;
  }
  std::vector<MatchedRule> rules;
  RuleSet::Notes notes;
  // (A copy: a container's question can come back here while the rules are gone through.)
  const AncestorFilter above = FilterAbove(element);
  bool askedHere = false;
  MatchTrees(
      element, matching, [&](dom::Node* tree, bool host) { return Rules(tree, host); },
      [&](const css::CssRule& rule) {
        if (askedContainers) *askedContainers = true;
        askedHere = true;
        return sources_.container(element, rule, context.pseudoElement != nullptr);
      },
      rules, &above, starting, identity ? &notes : nullptr);

  // (The cascade is one for all: it is as large as the list of properties.)
  static Cascade cascade;
  cascade.Clear();
  uint32_t order = 0;
  // What was offered, for revert to find what applies when what says it is left out.
  static std::vector<std::pair<const Declared*, Precedence>> offered;
  static std::vector<std::pair<const CustomDeclared*, Precedence>> offeredCustom;
  offered.clear();
  offeredCustom.clear();
  std::vector<std::shared_ptr<const Block>> blocks;
  const auto add = [&](const Block& block, bool author, bool attached, int layer, css::Specificity specificity, uint32_t proximity = UINT32_MAX, int treeContext = 0) {
    const auto precedence = [&](bool important) {
      Precedence p = PrecedenceOf(author, important, attached, layer, specificity, ++order, proximity);
      p.context = treeContext;
      return p;
    };
    // (The winners point into the blocks: each that may have one is held by them.)
    if (std::shared_ptr<const Block> held = block.weak_from_this().lock()) blocks.push_back(std::move(held));
    for (const Declared& declared : block.longhands) {
      offered.push_back({&declared, precedence(declared.important)});
      cascade.Add(declared.property, &declared, offered.back().second);
    }
    for (const CustomDeclared& custom : block.custom) {
      offeredCustom.push_back({&custom, precedence(custom.important)});
      cascade.AddCustom(custom.name, &custom, offeredCustom.back().second);
    }
  };
  sources_.agent(element, matching, [&](const Block& block, css::Specificity specificity) { add(block, false, false, kUnlayered, specificity); });
  // (The blocks of the element itself are held until the winners are taken out of them.)
  const std::shared_ptr<const Block> attribute = context.pseudoElement ? nullptr : StyleAttribute(element);
  const std::shared_ptr<const Block> hints = context.pseudoElement || !(element->IsHtml() || element->namespaceUri == dom::kSvgNamespace) ? nullptr : Hints(element);
  if (hints) add(*hints, true, false, -1000000, css::Specificity{});
  for (const MatchedRule& matched : rules) add(matched.rule->style->items.Compiled(), true, false, matched.layer, matched.specificity, matched.proximity, matched.context);
  if (attribute) add(*attribute, true, true, kUnlayered, css::Specificity{});

  static std::vector<PropertyId> touched;
  touched = cascade.Touched();
  std::sort(touched.begin(), touched.end());
  Winners winners;
  winners.list.reserve(touched.size());
  static std::vector<Precedence> precedences;
  precedences.clear();
  static const std::vector<char> logicals = [] {
    std::vector<char> out(css::kPropertyDefinitionCount);
    for (size_t i = 0; i < out.size(); ++i) out[i] = css::IsLogicalProperty(css::kPropertyDefinitions[i].name);
    return out;
  }();
  bool logical = false;
  for (const PropertyId property : touched) {
    const Declared* declared = static_cast<const Declared*>(cascade.Winner(property));
    Precedence precedence = cascade.PrecedenceOfWinner(property);
    declared = RollBack(
        offered, declared, precedence, [property](const Declared& d) { return d.property == property; },
        [](const Declared& d) { return d.value.kind == Value::Kind::Wide ? Reverts(KeywordText(d.value.keyword)) : 0; });
    if (!declared) continue;
    winners.list.push_back({declared, property, 0});
    precedences.push_back(precedence);
    logical = logical || logicals[property];
  }
  if (logical) {
    std::vector<uint16_t> order(winners.list.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<uint16_t>(i);
    std::sort(order.begin(), order.end(), [&](uint16_t a, uint16_t b) { return precedences[b].Beats(precedences[a]); });
    for (size_t i = 0; i < order.size(); ++i) winners.list[order[i]].rank = static_cast<uint16_t>(i);
  }
  std::vector<CustomDeclared>& custom = winners.custom;
  cascade.ForEachCustom([&](const void* winner, const Precedence& of) {
    const CustomDeclared* declared = static_cast<const CustomDeclared*>(winner);
    Precedence precedence = of;
    declared = RollBack(
        offeredCustom, declared, precedence, [&](const CustomDeclared& d) { return d.name == static_cast<const CustomDeclared*>(winner)->name; },
        [](const CustomDeclared& d) { return css::IsCssWideKeyword(*d.tokens) ? Reverts(css::Serialize(css::Trimmed(*d.tokens))) : 0; });
    if (declared) custom.push_back(*declared);
  });
  std::sort(custom.begin(), custom.end(), [](const CustomDeclared& a, const CustomDeclared& b) { return a.name < b.name; });
  winners.blocks = std::move(blocks);
  std::shared_ptr<const Winners> won = Interned(std::move(winners));
  if (!identity) return Make(element, std::move(won), std::move(parent), context.pseudoElement ? *context.pseudoElement : std::string(), askedContainers);
  bool askedMaking = false;
  std::shared_ptr<const ComputedStyle> made = Make(element, std::move(won), parent, std::string(), &askedMaking);
  if (askedMaking && askedContainers) *askedContainers = true;
  // (What asked a container, or an @scope, or moves, is the element's own.)
  // (Nor is one with a long list of what is to be asked again: asking it is near to matching, and the list is the memory of a good many elements.)
  // (Up to 256 of them: asking a selector again is a few hundred instructions, and matching and making the style of an element of a page with thousands of rules is
  // a hundred thousand. The lines of a page of code each had over 64, and none shared: on a code view, a tenth of the time of the page. What is held of them all
  // is kept to a quarter of a million, two megabytes.)
  static const size_t impureMax = [] { const char* e = std::getenv("SOLAR_SHARE_IMPURE_MAX"); return e ? static_cast<size_t>(std::atoi(e)) : size_t(256); }();
  constexpr size_t kImpureHeld = 262144;
  if (!askedHere && !askedMaking && !notes.other && notes.impure.size() <= impureMax && sharingImpure_ + notes.impure.size() <= kImpureHeld && !made->Moving() &&
      documentSet == Rules(element->nodeDocument, false)) {
    notes.impure.shrink_to_fit();
    SharedMatch kept{identity, std::move(parent), made, documentSet, std::move(notes.impure), {}};
    kept.anchor = PointerAnchor(element, kept.anchorSelf);
    kept.anchorSerial = pointerPaths_.serial;
    sources_.agentState(element, kept.agent);
    size_t same = 0;
    const auto range = sharing_.equal_range(sharingKey);
    for (auto it = range.first; it != range.second; ++it) same += it->second.identity == identity;
    if (same < 4) {
      sharingImpure_ += kept.impure.size();
      sharing_.emplace(sharingKey, std::move(kept));
    }
  }
  return made;
}

std::shared_ptr<const Winners> Engine::Interned(Winners&& winners) {
  // (Nothing that has a winner from a block no one holds is shared: there is none but the one that is always there.)
  size_t hash = winners.list.size() * 31 + winners.custom.size();
  const auto mix = [&](size_t value) { hash = (hash ^ value) * 1099511628211ull; };
  for (const Won& won : winners.list) mix(reinterpret_cast<uintptr_t>(won.declared) * 2654435761u + won.rank);
  for (const CustomDeclared& each : winners.custom) mix(reinterpret_cast<uintptr_t>(each.tokens.get()));
  const auto range = winners_.equal_range(hash);
  for (auto it = range.first; it != range.second; ++it) {
    std::shared_ptr<const Winners> other = it->second.lock();
    // (The same declarations are the same blocks, which the other holds.)
    if (other && std::equal(other->list.begin(), other->list.end(), winners.list.begin(), winners.list.end(),
                            [](const Won& a, const Won& b) { return a.declared == b.declared && a.rank == b.rank; }) &&
        std::equal(other->custom.begin(), other->custom.end(), winners.custom.begin(), winners.custom.end(),
                   [](const CustomDeclared& a, const CustomDeclared& b) { return a.tokens == b.tokens && a.important == b.important && a.name == b.name; })) {
      return other;
    }
  }
  winners.Find();
  // (Only the blocks with a winner in them need be held.)
  std::erase_if(winners.blocks, [&](const std::shared_ptr<const Block>& block) {
    const Declared* from = block->longhands.data();
    const Declared* to = from + block->longhands.size();
    return std::none_of(winners.list.begin(), winners.list.end(), [&](const Won& won) { return std::greater_equal<const Declared*>()(won.declared, from) && std::less<const Declared*>()(won.declared, to); });
  });
  winners.blocks.shrink_to_fit();
  winners.list.shrink_to_fit();
  winners.custom.shrink_to_fit();
  auto made = std::make_shared<const Winners>(std::move(winners));
  if (winners_.size() >= sweepWinnersAt_) {
    std::erase_if(winners_, [](const auto& entry) { return entry.second.expired(); });
    sweepWinnersAt_ = std::max<size_t>(1024, winners_.size() * 2);
  }
  winners_.emplace(hash, made);
  return made;
}

std::shared_ptr<const Environment> Engine::Kept(Environment&& environment) {
  for (const std::shared_ptr<const Environment>& each : kept_) {
    if (each && SameOutside(*each, environment)) return each;
  }
  return kept_[keptNext_++ % 4] = std::make_shared<const Environment>(std::move(environment));
}

std::shared_ptr<const ComputedStyle> Engine::Make(const dom::Element* element, std::shared_ptr<const Winners> winners, std::shared_ptr<const ComputedStyle> parent, const std::string& pseudo, bool* asked) {
  std::shared_ptr<const Environment> environment = Kept(OutsideOf(const_cast<dom::Element*>(element), *winners, parent.get(), !pseudo.empty(), asked));
  std::vector<Animated> animated;
  // (Custom properties that animations give go among the declared ones: they are kept as those, for another making to find them.)
  if (const auto& all = element->AnimatedValuesInView(); all.find(pseudo) != all.end()) {
    std::vector<CustomDeclared> custom = winners->custom;
    ReadAnimated(element, pseudo, animated, custom);
    const bool other = !std::equal(custom.begin(), custom.end(), winners->custom.begin(), winners->custom.end(),
                                   [](const CustomDeclared& a, const CustomDeclared& b) { return a.tokens == b.tokens && a.name == b.name; });
    if (other) {
      Winners with = *winners;
      with.custom = std::move(custom);
      with.containerUnits = with.viewportUnits = with.pending = with.asksParent = with.logical = with.customContainer = with.customViewport = false;
      with.Find();
      winners = std::make_shared<const Winners>(std::move(with));
    }
  }
  const bool moving = !animated.empty();
  const size_t hash = (std::hash<const void*>()(parent.get()) * 1099511628211ull) ^ std::hash<const void*>()(winners.get());
  auto made = std::make_shared<const ComputedStyle>(std::move(winners), std::move(parent), std::move(environment), std::move(animated));
  if (moving) return made;
  const auto range = shared_.equal_range(hash);
  for (auto it = range.first; it != range.second; ++it) {
    if (std::shared_ptr<const ComputedStyle> other = it->second.lock(); other && !other->Moving() && Same(*other, *made)) return other;
  }
  if (shared_.size() >= sweepAt_) {
    std::erase_if(shared_, [](const auto& entry) { return entry.second.expired(); });
    sweepAt_ = std::max<size_t>(4096, shared_.size() * 2);
  }
  shared_.emplace(hash, made);
  return made;
}

// The element's keys: kept for the pass while it is made (for the elements above the one being made, asked again for each under them), otherwise found into `into`.
const std::vector<uint32_t>& Engine::KeysOf(const dom::Element* element, std::vector<uint32_t>& into) {
  static const bool off = std::getenv("SOLAR_NO_KEY_MEMO") != nullptr;
  if (!recalcing_ || off) {
    ForEachKey(element, [&](uint32_t k) { into.push_back(k); });
    return into;
  }
  KeyMemo& memo = keyMemo_[(reinterpret_cast<uintptr_t>(element) >> 6) & 7];
  const uint32_t version = element->VersionsInView().attr;
  if (memo.of != element || memo.version != version || memo.pass != keyPass_) {
    memo.of = element;
    memo.version = version;
    memo.pass = keyPass_;
    memo.keys.clear();
    ForEachKey(element, [&](uint32_t k) { memo.keys.push_back(k); });
  }
  return memo.keys;
}

// Brings the element's slot up to date, those above it first; the latest of the stamps that reach what is under it.
uint64_t Engine::Ensure(dom::Element* element) {
  // (What was found good since the last change of anything is good, and so are those above it. Most calls end here: the rest is a function of its own, whose
  // large frame they then do not set up.)
  if (const ElementStyleSlot* known = SlotOf(element); known && known->checked == clock_) return known->reaches;
  return EnsureAgain(element);
}

uint64_t Engine::EnsureAgain(dom::Element* element) {
  dom::Element* up = Above(element);
  const uint64_t reached = std::max(all_, up ? Ensure(up) : 0);
  AtomsOf(element);
  std::shared_ptr<ElementStyleSlot>& slot = element->styleAtoms->style;
  if (!slot) slot = std::make_shared<ElementStyleSlot>();

  // (The rules of the document are looked at by the root, those of a shadow tree by its host: both are above all they are for.)
  if (slot->Few().rulesAt != version_) {
    if (dom::Node* shadow = element->ShadowRootInView()) CheckRules(element, *slot, shadow);
    else if (!up && element->nodeDocument) CheckRules(element, *slot, element->nodeDocument);
  }

  dom::Element* from = sources_.styleParent(element);
  std::shared_ptr<const ComputedStyle> parent;
  if (from) {
    Ensure(from);
    parent = SlotOf(from)->computed;
  }
  uint64_t keyed = 0;
  std::vector<uint32_t> keys, others;
  const auto has = [&](const dom::Element* of, std::vector<uint32_t>& known, const Invalidation::Keys& wanted) {
    const std::vector<uint32_t>& ks = known.empty() ? KeysOf(of, known) : known;
    return std::any_of(ks.begin(), ks.end(), [&](uint32_t k) { return wanted.set.count(k) != 0; });
  };
  const auto ask = [&](const dom::Element* of, std::vector<uint32_t>& known, const std::vector<ElementStyleSlot::Stamped>& stamps) {
    for (const ElementStyleSlot::Stamped& stamp : stamps) {
      if (stamp.at > slot->matched && stamp.at > keyed && has(of, known, *stamp.keys)) keyed = stamp.at;
    }
  };
  if (const ElementStyleSlot* parentSlot = up ? SlotOf(up) : nullptr) {
    keyed = parentSlot->children;
    ask(element, keys, parentSlot->Few().childrenOf);
  }
  // (The stamps of those above are asked only when one of them is later than the matching: each element carries the latest of those above it down, so that the
  // elements of a deep tree do not each walk up to the root after every change.)
  uint64_t upBound = 0;
  if (const ElementStyleSlot* upSlot = up ? SlotOf(up) : nullptr) {
    upBound = std::max(upSlot->upBound, upSlot->childTrees);
    for (const ElementStyleSlot::Stamped& stamp : upSlot->Few().belowOf) upBound = std::max(upBound, stamp.at);
    for (const ElementStyleSlot::Stamped& stamp : upSlot->Few().childTreesOf) upBound = std::max(upBound, stamp.at);
  }
  slot->upBound = upBound;
  static const bool noUpStop = std::getenv("SOLAR_NO_UP_STOP") != nullptr;
  if (upBound > slot->matched) for (const dom::Element* child = element; const dom::Element* parentElement = Above(child); child = parentElement) {
    const ElementStyleSlot* parentSlot = SlotOf(parentElement);
    if (!parentSlot) continue;
    ask(element, keys, parentSlot->Few().belowOf);
    // (What a parent says of the trees of its children is asked of the child the element is, or is under.)
    keyed = std::max(keyed, parentSlot->childTrees);
    others.clear();
    ask(child, others, parentSlot->Few().childTreesOf);
    // (Nothing above this one is later than the matching: its upBound is the latest of them. Walked to the root, for each element under a class that changed, it was
    // most of restyling a long list.)
    if (!noUpStop && parentSlot->upBound <= slot->matched) break;
  }
  const uint32_t animations = element->VersionsInView().anim;
  // (Another style above is nothing to this one while what it takes from there is as it was.)
  const uint64_t above = from ? SlotOf(from)->forChildren : 0;
  const bool parentCounts = !slot->computed || slot->taken != above || (slot->computed->Parent() != parent && (slot->computed->AsksParent() || !parent || !slot->computed->Parent()));
  bool forChildren = !slot->computed || parentCounts;
  // The style without what animations give is what the animation engine goes by (an animated element has another style at every frame). It is another when none was made before, what is
  // declared or comes from outside is another, or what it inherits is; who asked to be told is told then. Only kept while someone asks.
  const bool telling = static_cast<bool>(sink_);
  const std::shared_ptr<const ComputedStyle> was = telling ? slot->computed : nullptr;
  const uint64_t aboveStill = from ? SlotOf(from)->stillForChildren : 0;
  bool stillSettled = false, stillThis = false, stillKids = false;
  const auto settleStill = [&] {
    if (stillSettled || !telling) return;
    stillSettled = true;
    const bool parentOther = slot->stillTaken != aboveStill;
    stillThis = !was || parentOther || (slot->computed != was && !SameMaking(*was, *slot->computed));
    stillKids = !was || parentOther || (slot->computed != was && !SameStillForChildren(*was, *slot->computed));
    slot->stillTaken = aboveStill;
    if (stillThis) slot->stillEpoch = ++epochs_;
    if (stillKids) slot->stillForChildren = epochs_;
    if (stillThis) sink_(element, std::string());
  };
  // (An animation that gave a custom property and no longer does leaves it in the style: the cascade is asked again.)
  if (!slot->computed || slot->always || slot->matched < std::max({reached, keyed, slot->self}) || (slot->animations != animations && !slot->computed->CustomWinners().empty())) {
    bool asked = false;
    std::shared_ptr<const ComputedStyle> made = Match(element, css::MatchContext(), parent, &asked);
    const bool differs = !slot->computed || slot->animations != animations || !SameMaking(*slot->computed, *made);
    bool changed = differs || parentCounts;
    forChildren = forChildren || (differs && !SameForChildren(*slot->computed, *made));
    if (changed || slot->computed->Parent() != parent) slot->computed = std::move(made);
    settleStill();
    slot->always = asked;
    slot->matched = clock_;
    // (A class can change what is made for a pseudo-element and nothing of the element: those that were made are made again, to be told.)
    static const PropertyId content = PropertyIdOf("content");
    static std::vector<ElementStyleSlot::Pseudo> noPseudos;
    std::vector<ElementStyleSlot::Pseudo>& pseudos = slot->seldom ? slot->seldom->pseudos : noPseudos;
    std::erase_if(pseudos, [&](const ElementStyleSlot::Pseudo& kept) {
      if (kept.name != "before" && kept.name != "after") return false;
      const auto& winners = kept.computed->Winners();
      if (std::any_of(winners.begin(), winners.end(), [](const Won& w) { return w.property == content; })) return false;
      return !AnyContentRule(element);
    });
    for (ElementStyleSlot::Pseudo& kept : pseudos) {
      css::MatchContext context;
      context.pseudoElement = &kept.name;
      std::shared_ptr<const ComputedStyle> now = Match(element, context, slot->computed);
      const bool other = forChildren || !SameMaking(*kept.computed, *now);
      if (telling && (stillKids || !SameMaking(*kept.computed, *now))) sink_(element, kept.name);
      if (other || kept.computed->Parent() != slot->computed) kept.computed = std::move(now);
      changed = changed || other;
    }
    if (changed) Changed(element, *slot);
    for (ElementStyleSlot::Pseudo& kept : pseudos) kept.epoch = slot->epoch;
  } else {
    // (What it matches is as it was: only what it inherits, what animations give, or what comes from outside, may be another.)
    Outside();
    bool again = slot->animations != animations || parentCounts;
    bool asked = false;
    // (A window of another size makes again only the styles that can tell it: most have no viewport unit, and are kept as they are.)
    if (!again && (slot->outside != outsideNumber_ || slot->computed->Contained())) {
      const Environment now = OutsideOf(element, *slot->computed->From(), parent.get(), false, &asked);
      again = !SameOutsideFor(*slot->computed, now, slot->computed->Viewported());
    }
    if (again) {
      std::shared_ptr<const ComputedStyle> made = Make(element, slot->computed->From(), parent, std::string(), &asked);
      forChildren = forChildren || !SameForChildren(*slot->computed, *made);
      slot->computed = std::move(made);
      settleStill();
      slot->always = slot->always || asked;
      Changed(element, *slot);
    }
  }
  settleStill();
  slot->animations = animations;
  slot->outside = outsideNumber_;
  slot->taken = above;
  if (forChildren) slot->forChildren = ++epochs_;
  static const PropertyId containerType = PropertyIdOf("container-type");
  slot->inSizeContainer = from && SlotOf(from)->inSizeContainer;
  if (!slot->inSizeContainer) {
    const auto& winners = slot->computed->Winners();
    const auto at = std::lower_bound(winners.begin(), winners.end(), containerType, [](const Won& w, PropertyId p) { return w.property < p; });
    if (at != winners.end() && at->property == containerType) {
      const std::optional<Value> type = slot->computed->Get(containerType);
      slot->inSizeContainer = type && type->Text() != "normal";
    }
  }
  slot->checked = clock_;
  slot->reaches = std::max(reached, slot->below);
  return slot->reaches;
}

Environment Engine::OutsideOf(dom::Element* element, const Winners& winners, const ComputedStyle* parent, bool pseudoElement, bool* asked) {
  Environment environment = Outside();
  environment.legend = !pseudoElement && element->IsHtml("legend");
  bool units = winners.containerUnits || winners.customContainer;
  // (A var() may bring one in from above.)
  if (!units && parent && parent->CustomsAskContainer()) units = winners.pending;
  if (!units) return environment;
  if (asked) *asked = true;
  double width = -1, height = -1;
  bool vertical = false;
  if (sources_.containerSize(element, pseudoElement, width, height, vertical)) {
    environment.containerWidth = width;
    environment.containerHeight = height;
    environment.containerVertical = vertical;
  }
  return environment;
}

bool Engine::AsksContainers(const dom::Element* element) const {
  const ElementStyleSlot* slot = SlotOf(element);
  return slot && slot->always;
}

bool Engine::InSizeContainer(dom::Element* element) {
  StyleOf(element);
  return SlotOf(element)->inSizeContainer;
}

const Environment& Engine::Outside() {
  // (It is a matter of the rules, the window and the containers, which the version tells of, and of the document's <meta>.)
  if (outsideAt_ != version_ || outsideStale_ || outsideAt_ == 0) {
    outsideAt_ = version_;
    outsideStale_ = false;
    const Environment before = outside_;
    sources_.environment(outside_);
    if (!SameOutside(before, outside_)) ++outsideNumber_;
  }
  return outside_;
}

const std::shared_ptr<const ComputedStyle>& Engine::StyleOf(dom::Element* element) {
  if (!batchChecked_) {
    const std::string& page = sources_.page();
    if (page != page_) {
      page_ = page;
      Everything();
    }
    const uint64_t version = sources_.version();
    if (version != version_) {
      // (What the rules changed is found at the root and the hosts, on the way down to the elements asked for.)
      version_ = version;
      ++clock_;
      // (What the rules, or the sizes of containers, changed is found on the way down: all of the way.)
      everything_ = ++stamps_;
    }
    batchChecked_ = batch_ > 0;
  }
  Ensure(element);
  return SlotOf(element)->computed;
}

void Engine::Changed(dom::Element* element, ElementStyleSlot& slot) {
  slot.epoch = ++epochs_;
  if (slot.watched && !slot.watchQueued && element->nodeDocument) {
    slot.watchQueued = true;
    element->nodeDocument->styleWatchedChanged.push_back(element);
    element->nodeDocument->NoteWrite();
  }
  // (What the root and the body say of their scrollbars is part of what comes from outside: the room they take is not for lengths in viewport units.)
  if (!Above(element) || element->IsHtml("body")) outsideStale_ = true;
  // (As a change of the tree under them tells those above: layout goes down to it without making them again. It may be asking from a committed view, which is told too.)
  for (dom::Element* up = Above(element); up; up = Above(up)) {
    ++up->subtreeVersion;
    ++up->committedVersions.subtree;
    dom::MarkPending(up, dom::kPendingVersions);
  }
}

void Engine::Recalc(dom::Element* root) {
  if (recalced_ == stamps_ || recalcing_) return;
  recalcing_ = true;  // (a container's question can come back here)
  ++keyPass_;
  StyleOf(root);       // (the version and the address are looked at for the pass)
  const uint64_t since = recalced_;
  // (`reached`: something above says its children, or all under it, are to be looked at.)
  std::vector<std::pair<dom::Element*, bool>> next{{root, false}};
  const auto children = [&](dom::Node* of, bool reached) {
    for (dom::Node* child = dom::FirstChildOf(of); child; child = dom::NextSiblingOf(child)) {
      if (child->IsElement()) next.push_back({static_cast<dom::Element*>(child), reached});
    }
  };
  while (!next.empty()) {
    const auto [element, reached] = next.back();
    next.pop_back();
    // (What has no style has none under it either: there is nothing to be stale.)
    ElementStyleSlot* slot = SlotOf(element);
    if (!slot || !slot->computed) continue;
    if (!reached && element != root && slot->dirty <= since && everything_ <= since) continue;
    const uint64_t before = slot->epoch;
    Ensure(element);
    slot = SlotOf(element);
    const bool below = reached || slot->epoch != before || slot->stamped > since;
    children(element, below);
    if (dom::Node* shadow = element->ShadowRootInView()) children(shadow, below);
  }
  recalced_ = stamps_;  // (what the pass itself stamped is done with)
  recalcing_ = false;
  // (Which identity each element has is of use while styles are being made, one for each element of the page: not to be held until they are made again.)
  if (identityOf_.size() > 1024) std::unordered_map<const dom::Element*, const Identity*>().swap(identityOf_);
}

uint64_t Engine::StillEpochOf(dom::Element* element) {
  if (element->nodeDocument) {
    if (dom::Element* root = element->nodeDocument->DocumentElement()) Recalc(root);
  }
  StyleOf(element);
  return SlotOf(element)->stillEpoch;
}

// The number layout keeps what it made of the element by: another when its style is.
void Engine::Watch(dom::Element* element) {
  StyleOf(element);
  if (ElementStyleSlot* slot = SlotOf(element)) slot->watched = true;
}

void Engine::NoteEngineKept(dom::Element* element) {
  ElementStyleSlot* slot = SlotOf(element);
  if (!slot || slot->engineKept || !element->nodeDocument) return;
  slot->engineKept = true;
  element->nodeDocument->animationKept.push_back(element);
  element->nodeDocument->NoteWrite();
}

bool Engine::EngineKept(const dom::Element* element) {
  const ElementStyleSlot* slot = SlotOf(element);
  return slot && slot->engineKept;
}

void Engine::ClearEngineKept(dom::Element* element) {
  if (ElementStyleSlot* slot = SlotOf(element)) slot->engineKept = false;
}

void Engine::TakeWatched(dom::Document* document, std::vector<dom::Element*>& out) {
  if (!document) return;
  out.swap(document->styleWatchedChanged);
  document->styleWatchedChanged.clear();
  for (dom::Element* element : out) {
    if (element->styleAtoms && element->styleAtoms->style) element->styleAtoms->style->watchQueued = false;
  }
}

uint64_t Engine::KnownEpochOf(const dom::Element* element) const {
  if (recalced_ != stamps_ || recalcing_) return 0;
  const ElementStyleSlot* slot = SlotOf(element);
  if (!slot || !slot->computed || slot->always) return 0;
  return slot->epoch;
}

uint64_t Engine::EpochOf(dom::Element* element) {
  if (element->nodeDocument) {
    if (dom::Element* root = element->nodeDocument->DocumentElement()) Recalc(root);
  }
  StyleOf(element);
  return SlotOf(element)->epoch;
}

bool Engine::MayGiveContent(dom::Element* element, bool inDocument) {
  StyleOf(element);
  return AnyContentRule(element, inDocument);
}

bool Engine::AnyContentRule(dom::Element* element, bool inDocument) {
  if (sources_.agentGivesContent(element)) return true;
  // (An element in the document's tree, where there are no shadow trees, is in the document's: the walk up to the root was made for each element at each restyle.)
  static const bool walk = std::getenv("SOLAR_CONTENT_WALK") != nullptr;
  dom::Node* tree = element;
  if (inDocument && !walk && !dom::HasShadowTrees() && element->nodeDocument) tree = element->nodeDocument;
  else while (dom::ParentOf(tree)) tree = dom::ParentOf(tree);
  if (const RuleSet* set = Rules(tree, false); set && set->MayGiveContent(element)) return true;
  // (A host and a slotted element take rules from other trees: not looked into.)
  return element->ShadowRootInView() || dom::AssignedSlotOf(element) || (tree->IsFragment() && element->FindAttribute("part"));
}

std::shared_ptr<const ComputedStyle> Engine::PseudoStyleOf(dom::Element* element, const std::string& pseudo) {
  const std::shared_ptr<const ComputedStyle> own = StyleOf(element);
  ElementStyleSlot& slot = *SlotOf(element);
  for (const ElementStyleSlot::Pseudo& kept : slot.Few().pseudos) {
    if (kept.name == pseudo && kept.epoch == slot.epoch && !kept.always) return kept.computed;
  }
  css::MatchContext context;
  context.pseudoElement = &pseudo;
  bool asked = false;
  std::shared_ptr<const ComputedStyle> made = Match(element, context, own, &asked);
  std::erase_if(slot.MakeFew().pseudos, [&](const ElementStyleSlot::Pseudo& kept) { return kept.name == pseudo; });
  slot.MakeFew().pseudos.push_back({pseudo, slot.epoch, asked, made});
  return made;
}

void Engine::CheckRules(dom::Element* of, ElementStyleSlot& slot, dom::Node* tree) {
  slot.MakeFew().rulesAt = version_;
  const RuleSet* set = Rules(tree, false);
  static const auto none = std::make_shared<const std::vector<RuleSet::Entry>>();
  const std::shared_ptr<const std::vector<RuleSet::Entry>> now = set ? set->Signature() : none;
  std::shared_ptr<const std::vector<RuleSet::Entry>> before = std::exchange(slot.MakeFew().rules, now);
  // (A style made before there were any rules to ask for, a shadow tree's that came after, was made with none; one not made yet is made with these.)
  if (!before) before = slot.computed ? none : now;
  if (before == now) return;
  // Those that are in one and not in the other; and whether those in both are in the same order. What the two begin and end with alike is left out first: a sheet
  // that came or went in a page of tens of thousands of rules is a few hundred entries in the middle or at the end, and the rest was counted in a hash table for each.
  size_t head = 0, tail = 0;
  const size_t shortest = std::min(before->size(), now->size());
  while (head < shortest && (*before)[head].id == (*now)[head].id) ++head;
  while (tail < shortest - head && (*before)[before->size() - 1 - tail].id == (*now)[now->size() - 1 - tail].id) ++tail;
  const std::span<const RuleSet::Entry> old = std::span(*before).subspan(head, before->size() - head - tail);
  const std::span<const RuleSet::Entry> fresh = std::span(*now).subspan(head, now->size() - head - tail);
  std::unordered_map<uint64_t, int> count;
  for (const RuleSet::Entry& entry : old) ++count[entry.id];
  std::vector<uint32_t> changed;
  std::vector<uint64_t> kept;
  for (const RuleSet::Entry& entry : fresh) {
    const auto found = count.find(entry.id);
    if (found != count.end() && found->second > 0) {
      --found->second;
      kept.push_back(entry.id);
    } else {
      changed.push_back(entry.key);
    }
  }
  size_t at = 0;
  bool reordered = false;
  for (const RuleSet::Entry& entry : old) {
    const auto found = count.find(entry.id);
    if (found != count.end() && found->second > 0) {
      --found->second;
      changed.push_back(entry.key);
    } else if (!reordered) {
      reordered = at >= kept.size() || kept[at++] != entry.id;
    }
  }
  if (changed.empty() && !reordered) return;
  const uint64_t stamp = ++clock_;
  const bool shadow = tree != static_cast<dom::Node*>(of->nodeDocument);
  // (A shadow tree's rules are for its host and what is under it: the whole of that.)
  if (shadow || reordered || std::find(changed.begin(), changed.end(), 0u) != changed.end()) {
    Stamp(of, Which::Self, nullptr, stamp);
    Stamp(of, Which::Below, Subtree().below, stamp);
    return;
  }
  auto keys = std::make_shared<Invalidation::Keys>();
  keys->set.insert(changed.begin(), changed.end());
  bool own = false;
  ForEachKey(of, [&](uint32_t key) { own = own || keys->set.count(key); });
  if (own) Stamp(of, Which::Self, nullptr, stamp);
  Stamp(of, Which::Below, keys, stamp);
}

void Engine::Put(ElementStyleSlot& slot, Which which, const std::shared_ptr<const Invalidation::Keys>& keys, uint64_t now) {
  if (which == Which::Self) {
    slot.self = now;
    return;
  }
  if (keys->any) {
    (which == Which::Below ? slot.below : which == Which::Children ? slot.children : slot.childTrees) = now;
    return;
  }
  auto& stamps = which == Which::Below ? slot.MakeFew().belowOf : which == Which::Children ? slot.MakeFew().childrenOf : slot.MakeFew().childTreesOf;
  for (ElementStyleSlot::Stamped& stamp : stamps) {
    if (stamp.keys == keys) {
      stamp.at = now;
      return;
    }
  }
  stamps.push_back({keys, now});
}

void Engine::Stamp(const dom::Element* element, Which which, const std::shared_ptr<const Invalidation::Keys>& keys, uint64_t now) {
  if (which != Which::Self && !keys) return;
  // (One with no style yet gets its place too: what is made for it from a committed view has to be known to be stale.)
  AtomsOf(element);
  std::shared_ptr<ElementStyleSlot>& slot = element->styleAtoms->style;
  if (!slot) slot = std::make_shared<ElementStyleSlot>();
  Put(*slot, which, keys, now);
  ++stamps_;
  MarkDirty(element, which != Which::Self);
  if (!slot->uncommitted) {
    slot->uncommitted = true;
    uncommitted_.push_back({slot, element});
  }
}

void Engine::MarkDirty(const dom::Element* element, bool underneath) {
  ElementStyleSlot* slot = SlotOf(element);
  if (!slot) return;
  if (underneath) slot->stamped = stamps_;
  for (const dom::Element* at = element; at; at = Above(at)) {
    ElementStyleSlot* of = SlotOf(at);
    if (!of) continue;
    if (of->dirty == stamps_) break;
    of->dirty = stamps_;
  }
}

void Engine::Everything() {
  all_ = ++clock_;
  allUncommitted_ = true;
  everything_ = ++stamps_;
  ++everything;
}

void Engine::Apply(dom::Element* element, const Invalidation::Effect& effect) {
  if (!effect.reach) return;
  const uint64_t now = ++clock_;
  dom::Element* up = Above(element);
  if ((effect.reach & Invalidation::kAll) || ((effect.reach & Invalidation::kGroup) && OfAGroup(element) && Connected(element))) {
    Everything();
    return;
  }
  if (effect.reach & Invalidation::kSelf) Stamp(element, Which::Self, nullptr, now);
  if (effect.reach & Invalidation::kBelow) Stamp(element, Which::Below, effect.below, now);
  if (effect.reach & Invalidation::kChildren) Stamp(element, Which::Children, effect.child, now);
  // (One with nothing above it has no siblings. Those after an element are among the children of its parent.)
  if ((effect.reach & Invalidation::kSiblings) && up) Stamp(up, Which::Children, effect.beside, now);
  if ((effect.reach & Invalidation::kUnder) && up) Stamp(up, Which::ChildTrees, effect.under, now);
}

void Engine::ApplyHas(dom::Element* element, bool inside) {
  const auto& anchors = features_.Anchors();
  if (anchors.empty()) return;
  const auto at = [&](dom::Element* candidate, bool before) {
    const auto look = [&](uint32_t key) {
      const auto found = anchors.find(key);
      if (found != anchors.end() && (!before || found->second.beside)) Apply(candidate, found->second.from);
    };
    look(0);
    ForEachKey(candidate, look);
  };
  const bool beside = std::any_of(anchors.begin(), anchors.end(), [](const auto& entry) { return entry.second.beside; });
  const auto elements = [&](dom::Node* from, auto next) {
    for (dom::Node* node = from; node; node = next(node)) {
      if (node->IsElement()) at(static_cast<dom::Element*>(node), true);
    }
  };
  if (inside) {
    at(element, false);
    if (beside) elements(dom::FirstChildOf(element), [](dom::Node* n) { return dom::NextSiblingOf(n); });
  }
  for (dom::Element* here = element; here; here = Above(here)) {
    if (here != element) at(here, false);
    if (beside) elements(dom::PreviousSiblingOf(here), [](dom::Node* n) { return dom::PreviousSiblingOf(n); });
  }
}

void Engine::Committed(bool viewChanged) {
  // (In a walk that only reads styles (QuietCommits), where nothing the view shows changed and nothing was matched from it that waits, what was found good is good:
  // the commit is only of what the styles made before marked. See dom::CommitPending.)
  if (!viewChanged && quietCommits_ > 0 && uncommitted_.empty() && !allUncommitted_) return;
  documentRulesAt_ = 0;
  // (What animations give is read from the view too.)
  const uint64_t now = ++clock_;
  if (uncommitted_.empty() && !allUncommitted_) return;
  // (Only what was matched from the older copy since a stamp is stale by it: where nothing was, the stamps stand as they are.)
  if (!matchedInView_) {
    for (const Uncommitted& entry : uncommitted_) {
      if (const std::shared_ptr<ElementStyleSlot> slot = entry.slot.lock()) slot->uncommitted = false;
    }
    uncommitted_.clear();
    allUncommitted_ = false;
    committed_ = now;
    return;
  }
  matchedInView_ = false;
  ++stamps_;
  if (allUncommitted_) everything_ = stamps_;
  // (Every stamp made since the last commit is made again: what was matched from the view meanwhile saw the tree as it was before.)
  for (const Uncommitted& entry : uncommitted_) {
    const std::shared_ptr<ElementStyleSlot> slot = entry.slot.lock();
    if (!slot) continue;
    slot->uncommitted = false;
    bool underneath = false;
    const auto again = [&](uint64_t& at, bool under) {
      if (at <= committed_) return;
      at = now;
      underneath = underneath || under;
    };
    again(slot->self, false);
    again(slot->below, true);
    again(slot->children, true);
    again(slot->childTrees, true);
    if (slot->seldom) for (auto* stamps : {&slot->seldom->belowOf, &slot->seldom->childrenOf, &slot->seldom->childTreesOf}) {
      for (ElementStyleSlot::Stamped& stamp : *stamps) again(stamp.at, true);
    }
    MarkDirty(entry.element, underneath);
  }
  if (allUncommitted_) all_ = now;
  uncommitted_.clear();
  allUncommitted_ = false;
  committed_ = now;
}

void Engine::Changed(dom::Node* node, uint8_t flags) {
  // (Something asked for a style may have changed since: what was found good is looked at again.)
  ++clock_;
  if (node->IsElement() && static_cast<dom::Element*>(node)->IsHtml("meta")) outsideStale_ = true;
  if (flags & dom::kDamageStyleSheets) {
    documentRulesAt_ = 0;
    Everything();
  }
  const Invalidation::Effect self{Invalidation::kSelf, {}, {}, {}, {}};
  const Invalidation::Effect subtree = Subtree();
  if (flags & dom::kDamageText) {
    if (dom::Element* up = Above(node); up && features_.OfEmpty().reach && (node->parentNode != up || EmptinessMayChange(up, node))) Apply(up, features_.OfEmpty());
  }
  if (!node->IsElement()) {
    // (A shadow root's children are its host's as far as :host and the slots go.)
    if (flags & dom::kDamageChildren) {
      if (dom::Element* host = node->IsFragment() && static_cast<dom::DocumentFragment*>(node)->isShadowRoot ? static_cast<dom::DocumentFragment*>(node)->host : nullptr) {
        if (!features_.OfChildren().empty()) Apply(host, subtree);
      }
    }
    return;
  }
  dom::Element* element = static_cast<dom::Element*>(node);
  if (flags & dom::kDamageChildren) {
    // (What its children are of each other: those of them, and those under them, that a selector can mean. Selectors that say what the parent is are asked of
    // the parents that are it.)
    const auto& byParent = features_.OfChildren();
    // (A child put at the end changes nothing for those before it, but that the last of them is the last no more: unless something counts from the end.)
    dom::Element* last = nullptr;
    const bool appended = dom::g_appending && !features_.CountsFromEnd();
    if (appended) {
      for (dom::Node* child = element->lastChild; child && !last; child = child->previousSibling) {
        if (child->IsElement()) last = static_cast<dom::Element*>(child);
      }
    }
    const auto apply = [&](uint32_t key) {
      const auto found = byParent.find(key);
      if (found == byParent.end()) return;
      const Invalidation::Effect& children = found->second;
      if (children.reach & Invalidation::kAll) Everything();
      const uint64_t now = ++clock_;
      if (appended) {
        if (!last || !SlotOf(last)) return;
        const auto has = [&](const std::shared_ptr<Invalidation::Keys>& keys) {
          if (!keys) return false;
          bool found = keys->any;
          ForEachKey(last, [&](uint32_t k) { found = found || keys->set.count(k) != 0; });
          return found;
        };
        if (has(children.beside)) Stamp(last, Which::Self, nullptr, now);
        if (has(children.under)) {
          Stamp(last, Which::Self, nullptr, now);
          Stamp(last, Which::Below, Subtree().below, now);
        }
        if (children.reach & Invalidation::kBelow) Stamp(element, Which::Below, children.below, now);
        return;
      }
      Stamp(element, Which::Children, children.beside, now);
      Stamp(element, Which::ChildTrees, children.under, now);
      if (children.reach & Invalidation::kBelow) Stamp(element, Which::Below, children.below, now);
    };
    if (!byParent.empty()) {
      apply(0);
      ForEachKey(element, apply);
    }
    if (features_.OfEmpty().reach && EmptinessMayChange(element, nullptr)) {
      Apply(element, features_.OfEmpty());
      Apply(element, self);
    }
    ApplyHas(element, true);
    // (Which slot a child is assigned to, and what a slot's name gives it, may be another.)
    if (element->Shadow() || element->IsHtml("slot")) Apply(element, subtree);
  }
  bool has = false;
  const auto apply = [&](const Invalidation::Effect* effect) {
    if (!effect) return;
    has = has || (effect->reach & Invalidation::kHas);
    Apply(element, *effect);
  };
  if (flags & dom::kDamageState) {
    Apply(element, self);
    apply(&features_.OfState());
  }
  if (flags & dom::kDamageAttributes) {
    const auto& log = element->AttrLog();
    if (log.empty() || log.back().version != element->attrVersion) {
      // (A state, or an attribute there is no record of.)
      Apply(element, subtree);
      apply(&features_.OfState());
      has = true;
    } else {
      const auto& change = log.back();
      const std::string_view name = change.name;
      Apply(element, self);
      if (name == "class") {
        const std::vector<std::string_view> before = Words(change.oldValue), after = Words(change.newValue);
        for (const auto* list : {&before, &after}) {
          const auto& other = list == &before ? after : before;
          for (const std::string_view word : *list) {
            if (std::find(other.begin(), other.end(), word) == other.end()) apply(features_.OfClass(word));
          }
        }
      } else if (name == "id") {
        apply(features_.OfId(change.oldValue));
        apply(features_.OfId(change.newValue));
      } else if (name == "slot" || name == "name" || name == "part" || name == "exportparts") {
        Apply(element, subtree);
      }
      apply(features_.OfAttribute(name));
      if (SaysAState(name)) {
        Invalidation::Effect state = features_.OfState();
        if (!SaysAGroup(name)) state.reach &= static_cast<uint8_t>(~Invalidation::kGroup);
        has = has || (state.reach & Invalidation::kHas);
        Apply(element, state);
      }
    }
  }
  if (has) ApplyHas(element, false);
}

void Engine::Inserted(dom::Node* node) {
  ++clock_;
  if (node->IsElement() && static_cast<dom::Element*>(node)->IsHtml("meta")) outsideStale_ = true;
  if (!node->IsElement()) return;
  // (One that never had a style has none to be stale: it is matched when it is asked for. What was moved into it was stamped as it was moved.)
  const ElementStyleSlot* slot = SlotOf(static_cast<dom::Element*>(node));
  if (!slot || !slot->computed) return;
  Apply(static_cast<dom::Element*>(node), Subtree());
}

}  // namespace solar::style
