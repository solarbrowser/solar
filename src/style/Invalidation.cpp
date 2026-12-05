/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Invalidation.h"

namespace solar::style {

namespace {

std::string Lowered(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
  }
  return out;
}

}  // namespace

uint8_t Invalidation::Of(const Names& names, std::string_view name) {
  if (names.empty()) return 0;
  const auto found = names.find(Lowered(name));
  return found == names.end() ? 0 : found->second;
}

void Invalidation::Note(Names& names, std::string_view name, uint8_t reach) { names[Lowered(name)] |= reach; }

void Invalidation::Add(const css::ComplexSelector& selector) { Walk(selector, kSelf); }

void Invalidation::AddReaching(const css::ComplexSelector& head) { Walk(head, kAll); }

// `outer` is how far the subject can be from the element the last compound is matched against.
void Invalidation::Walk(const css::ComplexSelector& selector, uint8_t outer) {
  for (size_t i = 0; i < selector.compounds.size(); ++i) {
    uint8_t reach = outer;
    if (i + 1 < selector.compounds.size()) {
      const css::Combinator after = selector.combinators[i];
      const bool sibling = after == css::Combinator::NextSibling || after == css::Combinator::SubsequentSibling;
      reach = static_cast<uint8_t>((sibling ? kSiblings : kBelow) | (outer & kAll));
      if (sibling) children_ |= kSiblings;
    }
    for (const css::SimpleSelector& simple : selector.compounds[i].simples) Simple(simple, reach);
  }
}

void Invalidation::Simple(const css::SimpleSelector& simple, uint8_t reach) {
  using Kind = css::SimpleSelector::Kind;
  using Pseudo = css::PseudoClass;
  const auto inside = [&](uint8_t outer) {
    if (!simple.list) return;
    for (const css::ComplexSelector& selector : *simple.list) Walk(selector, outer);
  };
  switch (simple.kind) {
    case Kind::Class: Note(classes_, simple.name.str(), reach); break;
    case Kind::Id: Note(ids_, simple.name.str(), reach); break;
    case Kind::Attribute: Note(attributes_, simple.name.str(), reach); break;
    case Kind::Not: case Kind::Is: case Kind::Where: case Kind::Nesting: inside(reach); break;
    // (What is under an element, or after it, is asked of it: from there a change can be anywhere.)
    case Kind::Has:
      children_ |= kAll;
      inside(kAll);
      break;
    case Kind::Nth:
      children_ |= static_cast<uint8_t>(reach | kSiblings);
      inside(static_cast<uint8_t>(reach | kSiblings));
      break;
    case Kind::Host: inside(static_cast<uint8_t>(reach | kSelf | kBelow)); break;
    case Kind::Lang: case Kind::Dir:
      state_ |= static_cast<uint8_t>(reach | kBelow);
      Note(attributes_, "lang", static_cast<uint8_t>(reach | kBelow));
      Note(attributes_, "dir", static_cast<uint8_t>(reach | kBelow));
      break;
    case Kind::Pseudo:
      switch (simple.pseudo) {
        case Pseudo::Empty: empty_ |= reach; break;
        case Pseudo::FirstChild: case Pseudo::LastChild: case Pseudo::OnlyChild: case Pseudo::FirstOfType: case Pseudo::LastOfType: case Pseudo::OnlyOfType:
          children_ |= static_cast<uint8_t>(reach | kSiblings);
          break;
        case Pseudo::Root: case Pseudo::Scope: break;
        // (What is above says these of what is under it: a disabled fieldset, an editing host.)
        case Pseudo::Disabled: case Pseudo::Enabled: case Pseudo::ReadOnly: case Pseudo::ReadWrite: state_ |= static_cast<uint8_t>(reach | kBelow); break;
        // (One of a group of radio buttons, or a form, is another's.)
        case Pseudo::Checked: case Pseudo::Indeterminate: case Pseudo::Default: case Pseudo::Valid: case Pseudo::Invalid: case Pseudo::UserValid: case Pseudo::UserInvalid:
        case Pseudo::Target: case Pseudo::TargetWithin:
          state_ |= kAll;
          break;
        default: state_ |= reach; break;
      }
      break;
    default: break;
  }
}

void Invalidation::Merge(const Invalidation& other) {
  for (const auto& [name, reach] : other.classes_) classes_[name] |= reach;
  for (const auto& [name, reach] : other.ids_) ids_[name] |= reach;
  for (const auto& [name, reach] : other.attributes_) attributes_[name] |= reach;
  state_ |= other.state_;
  children_ |= other.children_;
  empty_ |= other.empty_;
}

}  // namespace solar::style
