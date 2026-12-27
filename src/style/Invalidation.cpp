/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Invalidation.h"

#include <algorithm>

#include "solar/style/Selector.h"

namespace solar::style {

namespace {

std::string Lowered(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
  }
  return out;
}

std::shared_ptr<Invalidation::Keys>& Made(std::shared_ptr<Invalidation::Keys>& keys) {
  if (!keys) keys = std::make_shared<Invalidation::Keys>();
  return keys;
}

void AddKey(std::shared_ptr<Invalidation::Keys>& keys, uint32_t key) {
  if (key) Made(keys)->set.insert(key);
  else Made(keys)->any = true;
}

void AddKeys(std::shared_ptr<Invalidation::Keys>& keys, const std::shared_ptr<Invalidation::Keys>& other) {
  if (!other) return;
  Made(keys);
  keys->any = keys->any || other->any;
  keys->set.insert(other->set.begin(), other->set.end());
}

}  // namespace

void Invalidation::Effect::Add(uint8_t bits, uint32_t subject, uint32_t sibling) {
  reach |= bits;
  if (bits & kBelow) AddKey(below, subject);
  if (bits & kSiblings) AddKey(beside, sibling);
  if (bits & kUnder) AddKey(under, sibling);
  if (bits & kChildren) AddKey(child, subject);
}

void Invalidation::Effect::Merge(const Effect& other) {
  reach |= other.reach;
  AddKeys(below, other.below);
  AddKeys(beside, other.beside);
  AddKeys(under, other.under);
  AddKeys(child, other.child);
}

const Invalidation::Effect* Invalidation::Of(const Names& names, std::string_view name) {
  if (names.empty()) return nullptr;
  const auto found = names.find(Lowered(name));
  return found == names.end() ? nullptr : &found->second;
}

// A key the elements the compound is for must have: an id before a class before a name before an attribute; 0 where it names none.
uint32_t Invalidation::KeyOf(const css::CompoundSelector& compound) {
  uint32_t key = 0;
  int rank = 0;
  for (const css::SimpleSelector& simple : compound.simples) {
    using Kind = css::SimpleSelector::Kind;
    const int mine = simple.kind == Kind::Id ? 4 : simple.kind == Kind::Class ? 3 : simple.kind == Kind::Type ? 2 : simple.kind == Kind::Attribute ? 1 : 0;
    if (mine <= rank) continue;
    rank = mine;
    key = AncestorFilter::HashOf(mine == 4 ? AncestorFilter::Key::Id : mine == 3 ? AncestorFilter::Key::Class : mine == 2 ? AncestorFilter::Key::Name : AncestorFilter::Key::Attribute, simple.name.str());
  }
  return key;
}

// (Where the sibling the way goes through has no key, what is under the parent is told by the subject's.)
void Invalidation::AddChildren(uint32_t parent, uint8_t reach, uint32_t subject, uint32_t sibling) {
  Effect& effect = children_[parent];
  if ((reach & kUnder) && !sibling && subject) {
    effect.Add(kBelow, subject, 0);
    return;
  }
  effect.Add(reach, subject, sibling);
}

void Invalidation::Add(const css::ComplexSelector& selector) {
  if (selector.compounds.empty()) return;
  const uint32_t key = KeyOf(selector.compounds.back());
  Walk(selector, At{kSelf, key, key, key, false});
}

void Invalidation::AddReaching(const css::ComplexSelector& head) { Walk(head, At{kAll, 0}); }

// `at.reach` is how far the subject can be from the element the last compound is matched against.
void Invalidation::Walk(const css::ComplexSelector& selector, At at) {
  for (size_t i = 0; i < selector.compounds.size(); ++i) {
    At here = at;
    here.compound = KeyOf(selector.compounds[i]);
    {
      size_t first = i;
      while (first > 0 && (selector.combinators[first - 1] == css::Combinator::NextSibling || selector.combinators[first - 1] == css::Combinator::SubsequentSibling)) --first;
      if (first > 0) here.parent = selector.combinators[first - 1] == css::Combinator::Child ? KeyOf(selector.compounds[first - 1]) : 0;
    }
    if (i + 1 < selector.compounds.size()) {
      const auto sibling = [&](size_t j) { return selector.combinators[j] == css::Combinator::NextSibling || selector.combinators[j] == css::Combinator::SubsequentSibling; };
      // (A last step to a child, from the element itself, reaches its children and no further.)
      uint8_t reach = at.reach == kSelf && i + 2 == selector.compounds.size() && selector.combinators[i] == css::Combinator::Child ? kChildren : kBelow;
      if (sibling(i)) {
        // (The way goes on from the last of the run of siblings: the subject is it, or is under it.)
        size_t last = i + 1;
        while (last + 1 < selector.compounds.size() && sibling(last)) ++last;
        const bool down = last + 1 < selector.compounds.size() || (at.reach & (kBelow | kUnder | kChildren)) != 0;
        reach = down ? kUnder : kSiblings;
        here.sibling = KeyOf(selector.compounds[last]);
        AddChildren(here.parent, reach, at.subject, here.sibling);
      }
      here.reach = static_cast<uint8_t>(reach | (at.reach & kAll));
    }
    for (const css::SimpleSelector& simple : selector.compounds[i].simples) Simple(simple, here);
  }
}

void Invalidation::Simple(const css::SimpleSelector& simple, At at) {
  using Kind = css::SimpleSelector::Kind;
  using Pseudo = css::PseudoClass;
  const auto note = [&](Effect& effect, uint8_t reach) { effect.Add(at.has ? static_cast<uint8_t>(kHas) : reach, at.subject, at.sibling); };
  // A matter of the place among the siblings: it is the compound's element that is the sibling, the subject itself or what the subject is under.
  const auto placed = [&]() {
    const uint8_t reach = (at.reach & (kBelow | kUnder | kChildren)) ? kUnder : kSiblings;
    if (at.has) children_[0].Add(kHas, at.subject, at.compound);
    else AddChildren(at.parent, static_cast<uint8_t>(reach | (at.reach & kAll)), at.subject, at.compound);
  };
  const auto inside = [&](At in) {
    if (!simple.list) return;
    for (const css::ComplexSelector& selector : *simple.list) {
      // (In a :has() a selector of its own with a combinator can look above what the :has() is on: from there a change can be anywhere.)
      if (in.has && at.has && selector.compounds.size() > 1) {
        Walk(selector, At{kAll, 0});
        continue;
      }
      Walk(selector, in);
    }
  };
  switch (simple.kind) {
    case Kind::Class: note(classes_[Lowered(simple.name.str())], at.reach); break;
    case Kind::Id: note(ids_[Lowered(simple.name.str())], at.reach); break;
    case Kind::Attribute:
      note(attributes_[Lowered(simple.name.str())], at.reach);
      if (simple.op != css::AttributeOperator::Exists) valued_.insert(Lowered(simple.name.str()));
      break;
    case Kind::Not: case Kind::Is: case Kind::Where: case Kind::Nesting: inside(at); break;
    case Kind::Has: {
      Anchor& anchor = anchors_[at.compound];
      anchor.from.Add(at.reach, at.subject, at.sibling);
      children_[0].Add(kHas, at.subject, at.sibling);
      if (!simple.list) break;
      At in{at.reach, at.subject, 0, at.sibling, true};
      for (const css::ComplexSelector& selector : *simple.list) {
        const auto sibling = [](css::Combinator c) { return c == css::Combinator::NextSibling || c == css::Combinator::SubsequentSibling; };
        anchor.beside = anchor.beside || sibling(selector.leading) || std::any_of(selector.combinators.begin(), selector.combinators.end(), sibling);
        Walk(selector, in);
      }
      break;
    }
    case Kind::Nth:
      fromEnd_ = fromEnd_ || simple.fromEnd;
      placed();
      // ("of S": the siblings' own classes count.)
      inside(At{static_cast<uint8_t>((at.reach & (kBelow | kUnder | kChildren)) ? kUnder : (at.reach | kSiblings)), at.subject, at.compound, at.compound, at.has});
      break;
    case Kind::Host: inside(At{static_cast<uint8_t>(at.reach | kSelf | kBelow), at.subject, at.compound, at.sibling, at.has}); break;
    case Kind::State: note(state_, at.reach); break;
    case Kind::Lang: case Kind::Dir: {
      note(state_, static_cast<uint8_t>(at.reach | kBelow));
      note(attributes_["lang"], static_cast<uint8_t>(at.reach | kBelow));
      note(attributes_["dir"], static_cast<uint8_t>(at.reach | kBelow));
      break;
    }
    case Kind::Pseudo:
      switch (simple.pseudo) {
        case Pseudo::Empty: note(empty_, at.reach); break;
        case Pseudo::FirstChild: case Pseudo::LastChild: case Pseudo::OnlyChild: case Pseudo::FirstOfType: case Pseudo::LastOfType: case Pseudo::OnlyOfType:
          placed();
          break;
        case Pseudo::Root: case Pseudo::Scope: break;
        // (What is above says these of what is under it: a disabled fieldset, an editing host.)
        case Pseudo::Disabled: case Pseudo::Enabled: case Pseudo::ReadOnly: case Pseudo::ReadWrite: note(state_, static_cast<uint8_t>(at.reach | kBelow)); break;
        case Pseudo::Checked: case Pseudo::Indeterminate: case Pseudo::Default: case Pseudo::Valid: case Pseudo::Invalid: case Pseudo::UserValid: case Pseudo::UserInvalid:
          note(state_, static_cast<uint8_t>(at.reach | kGroup));
          break;
        default: note(state_, at.reach); break;
      }
      break;
    default: break;
  }
}

void Invalidation::Merge(const Invalidation& other) {
  for (const auto& [name, effect] : other.classes_) classes_[name].Merge(effect);
  for (const auto& [name, effect] : other.ids_) ids_[name].Merge(effect);
  for (const auto& [name, effect] : other.attributes_) attributes_[name].Merge(effect);
  valued_.insert(other.valued_.begin(), other.valued_.end());
  state_.Merge(other.state_);
  fromEnd_ = fromEnd_ || other.fromEnd_;
  for (const auto& [key, effect] : other.children_) children_[key].Merge(effect);
  empty_.Merge(other.empty_);
  for (const auto& [key, anchor] : other.anchors_) {
    Anchor& mine = anchors_[key];
    mine.from.Merge(anchor.from);
    mine.beside = mine.beside || anchor.beside;
  }
}

}  // namespace solar::style
