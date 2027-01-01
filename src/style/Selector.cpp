/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Selector.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>

namespace solar::style {

namespace {

using css::SimpleSelector;

uint32_t HashOf(std::string_view text) {
  uint32_t h = 2166136261u;
  for (const char c : text) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
  return h;
}

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

const dom::Element* ParentElement(const dom::Element* element) {
  const dom::Node* parent = dom::ParentOf(element);
  return parent && parent->IsElement() ? static_cast<const dom::Element*>(parent) : nullptr;
}

const dom::Element* PreviousElement(const dom::Element* element) {
  for (const dom::Node* node = dom::PreviousSiblingOf(element); node; node = dom::PreviousSiblingOf(node)) {
    if (node->IsElement()) return static_cast<const dom::Element*>(node);
  }
  return nullptr;
}

}  // namespace

uint32_t AncestorFilter::HashOf(Key kind, std::string_view text) {
  uint32_t h = 2166136261u + static_cast<uint32_t>(kind) * 16777619u;
  for (char c : text) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
  }
  return h ? h : 1;
}

void AncestorFilter::AddElement(const dom::Element* element) {
  const ElementAtoms& atoms = AtomsOf(element);
  if (atoms.hasId) Add(HashOf(Key::Id, atoms.Id()));
  for (const ElementAtoms::Class& c : atoms.List()) Add(HashOf(Key::Class, atoms.Classes().substr(c.start, c.length)));
  Add(HashOf(Key::Name, element->localName.str()));
}

void AncestorFilter::AddAbove(const dom::Element* element) {
  const dom::Node* node = element;
  while (node) {
    const dom::Node* up = dom::ParentOf(node);
    if (!up && node->IsFragment() && static_cast<const dom::DocumentFragment*>(node)->isShadowRoot) up = static_cast<const dom::DocumentFragment*>(node)->host;
    if (up && up->IsElement()) AddElement(static_cast<const dom::Element*>(up));
    node = up;
  }
}

const ElementAtoms& AtomsOf(const dom::Element* element) {
  dom::Element* owner = const_cast<dom::Element*>(element);
  const uint32_t version = element->VersionsInView().attr;
  if (owner->styleAtoms && owner->styleAtoms->version == version) return *owner->styleAtoms;
  if (!owner->styleAtoms) owner->styleAtoms = std::make_shared<ElementAtoms>();
  ElementAtoms& atoms = *owner->styleAtoms;
  atoms.version = version;
  atoms.identity = nullptr;  // (made of the attributes)
  const dom::Attr* id = element->FindAttribute("", "id");
  atoms.hasId = id != nullptr;
  const dom::Attr* classes = element->FindAttribute("", "class");
  const std::string_view idText = id ? std::string_view(id->Value()) : std::string_view();
  const std::string_view classText = classes ? std::string_view(classes->Value()) : std::string_view();
  thread_local std::unordered_map<std::string, std::shared_ptr<const ElementAtoms::Words>> shared;
  thread_local size_t purgeAt = 4096;
  std::string key;
  key.reserve(idText.size() + classText.size() + 12);
  key.append(std::to_string(idText.size())).push_back(':');
  key.append(idText).append(classText);
  if (const auto found = shared.find(key); found != shared.end()) {
    atoms.words = found->second;
    return atoms;
  }
  if (shared.size() >= purgeAt) {
    std::erase_if(shared, [](const auto& each) { return each.second.use_count() == 1; });
    purgeAt = std::max<size_t>(4096, shared.size() * 2);
  }
  auto words = std::make_shared<ElementAtoms::Words>();
  words->text.reserve(idText.size() + classText.size());
  words->text.append(idText).append(classText);
  words->idLength = static_cast<uint32_t>(idText.size());
  for (size_t i = 0; i < classText.size();) {
    while (i < classText.size() && IsSpace(classText[i])) ++i;
    const size_t start = i;
    while (i < classText.size() && !IsSpace(classText[i])) ++i;
    if (i > start) words->list.push_back({HashOf(classText.substr(start, i - start)), static_cast<uint32_t>(start), static_cast<uint32_t>(i - start)});
  }
  words->list.shrink_to_fit();
  atoms.words = shared.emplace(std::move(key), std::move(words)).first->second;
  return atoms;
}

bool PureSelector(const css::ComplexSelector& selector, bool pointerAndFocus) {
  for (const css::Combinator combinator : selector.combinators) {
    if (combinator != css::Combinator::Descendant && combinator != css::Combinator::Child) return false;
  }
  const auto pureList = [pointerAndFocus](const std::shared_ptr<std::vector<css::ComplexSelector>>& list) {
    if (!list) return false;
    for (const css::ComplexSelector& each : *list) {
      if (each.relative || !PureSelector(each, pointerAndFocus)) return false;
    }
    return true;
  };
  for (const css::CompoundSelector& compound : selector.compounds) {
    for (const SimpleSelector& simple : compound.simples) {
      switch (simple.kind) {
        case SimpleSelector::Kind::Type:
        case SimpleSelector::Kind::Universal:
        case SimpleSelector::Kind::Class:
        case SimpleSelector::Kind::Id:
        case SimpleSelector::Kind::Attribute:
        case SimpleSelector::Kind::Heading:
          break;
        case SimpleSelector::Kind::Not:
        case SimpleSelector::Kind::Is:
        case SimpleSelector::Kind::Where:
        case SimpleSelector::Kind::Nesting:
          if (!pureList(simple.list)) return false;
          break;
        case SimpleSelector::Kind::Pseudo:
          if (pointerAndFocus && (simple.pseudo == css::PseudoClass::Hover || simple.pseudo == css::PseudoClass::Active || simple.pseudo == css::PseudoClass::Focus ||
                                  simple.pseudo == css::PseudoClass::FocusVisible || simple.pseudo == css::PseudoClass::FocusWithin))
            break;
          return false;
        default:
          return false;
      }
    }
  }
  return true;
}

CompiledSelector::CompiledSelector(const css::ComplexSelector& selector) : source_(&selector), pure_(PureSelector(selector)), pointerPure_(pure_ || PureSelector(selector, true)) {
  for (const css::CompoundSelector& compound : selector.compounds) {
    const auto begin = static_cast<uint16_t>(tests_.size());
    for (const SimpleSelector& simple : compound.simples) {
      Test test;
      test.simple = &simple;
      const bool anyNamespace = !simple.namespaceUri && !simple.namespaceName;
      if (simple.kind == SimpleSelector::Kind::Class) {
        test.code = Test::Code::Class;
        test.hash = HashOf(simple.name.str());
      } else if (simple.kind == SimpleSelector::Kind::Id) {
        test.code = Test::Code::Id;
      } else if (simple.kind == SimpleSelector::Kind::Universal && anyNamespace) {
        test.code = Test::Code::Universal;
      } else if (simple.kind == SimpleSelector::Kind::Type && anyNamespace) {
        test.code = Test::Code::Type;
        std::string lowered = simple.name.str();
        for (char& c : lowered) {
          if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        }
        test.lowered = dom::Name(lowered);
      }
      tests_.push_back(test);
    }
    compounds_.push_back({begin, static_cast<uint16_t>(tests_.size())});
  }
  // (A compound is of an element above the one the selector is for where a descendant or child combinator follows it: what is before a sibling is above both.)
  size_t needed = 0;
  for (size_t i = selector.compounds.size(); i-- > 1 && needed < std::size(needed_);) {
    const css::Combinator after = selector.combinators[i - 1];
    if (after != css::Combinator::Descendant && after != css::Combinator::Child) continue;
    for (const SimpleSelector& simple : selector.compounds[i - 1].simples) {
      if (needed == std::size(needed_)) break;
      if (simple.kind == SimpleSelector::Kind::Id) needed_[needed++] = AncestorFilter::HashOf(AncestorFilter::Key::Id, simple.name.str());
      else if (simple.kind == SimpleSelector::Kind::Class) needed_[needed++] = AncestorFilter::HashOf(AncestorFilter::Key::Class, simple.name.str());
      else if (simple.kind == SimpleSelector::Kind::Type) needed_[needed++] = AncestorFilter::HashOf(AncestorFilter::Key::Name, simple.name.str());
    }
  }
  if (!selector.compounds.empty()) {
    for (const SimpleSelector& simple : selector.compounds.back().simples) endsInPseudoElement_ = endsInPseudoElement_ || simple.kind == SimpleSelector::Kind::PseudoElement;
  }
}

bool CompiledSelector::Matches(const dom::Element* element, const css::MatchContext& context) const {
  // (The rules of a shadow tree see their host as no other rules do: not here yet.)
  if (context.host || compounds_.empty()) return css::MatchesComplex(*source_, element, context);
  if (endsInPseudoElement_ != (context.pseudoElement != nullptr)) return false;
  return MatchesFrom(compounds_.size() - 1, element, context);
}

bool CompiledSelector::MatchesFrom(size_t index, const dom::Element* element, const css::MatchContext& context) const {
  const Compound& compound = compounds_[index];
  for (size_t i = compound.begin; i < compound.end; ++i) {
    const Test& test = tests_[i];
    switch (test.code) {
      case Test::Code::Universal: continue;
      case Test::Code::Type: {
        const bool html = element->IsHtml() && element->nodeDocument && element->nodeDocument->isHtml;
        if (!(element->localName == (html ? test.lowered : test.simple->name))) return false;
        continue;
      }
      case Test::Code::Class: {
        if (context.quirks) break;
        const ElementAtoms& atoms = AtomsOf(element);
        const std::string& name = test.simple->name.str();
        bool found = false;
        for (const ElementAtoms::Class& c : atoms.List()) {
          if (c.hash == test.hash && c.length == name.size() && atoms.Classes().compare(c.start, c.length, name) == 0) {
            found = true;
            break;
          }
        }
        if (!found) return false;
        continue;
      }
      case Test::Code::Id: {
        if (context.quirks) break;
        const ElementAtoms& atoms = AtomsOf(element);
        if (!atoms.hasId || atoms.Id() != test.simple->name.str()) return false;
        continue;
      }
      case Test::Code::Other: break;
    }
    if (!css::MatchesSimpleSelector(*test.simple, element, context)) return false;
  }
  if (index == 0) return true;
  switch (source_->combinators[index - 1]) {
    case css::Combinator::Descendant:
      for (const dom::Element* up = ParentElement(element); up; up = ParentElement(up)) {
        if (MatchesFrom(index - 1, up, context)) return true;
      }
      return false;
    case css::Combinator::Child: {
      const dom::Element* parent = ParentElement(element);
      return parent && MatchesFrom(index - 1, parent, context);
    }
    case css::Combinator::NextSibling: {
      const dom::Element* before = PreviousElement(element);
      return before && MatchesFrom(index - 1, before, context);
    }
    case css::Combinator::SubsequentSibling:
      for (const dom::Element* before = PreviousElement(element); before; before = PreviousElement(before)) {
        if (MatchesFrom(index - 1, before, context)) return true;
      }
      return false;
  }
  return false;
}

}  // namespace solar::style
