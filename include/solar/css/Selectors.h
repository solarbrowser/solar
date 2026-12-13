/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "solar/css/RareString.h"
#include "solar/css/Tokenizer.h"
#include "solar/dom/Node.h"

// Selectors (https://drafts.csswg.org/selectors-4/): parsing a selector, matching an element against it, and
// its specificity. What querySelector, matches and closest are made of, and what a style rule is selected by.
namespace solar::css {

struct ComplexSelector;

// "a b", "a > b", "a + b", "a ~ b": how a compound selector is related to the one before it.
enum class Combinator : uint8_t { Descendant, Child, NextSibling, SubsequentSibling };

enum class AttributeOperator : uint8_t { Exists, Equals, Includes, DashMatch, Prefix, Suffix, Substring };
enum class CaseMode : uint8_t { Default, Insensitive, Sensitive };

// The pseudo-classes that need no arguments.
enum class PseudoClass : uint8_t {
  Root, Empty, FirstChild, LastChild, OnlyChild, FirstOfType, LastOfType, OnlyOfType,
  Scope, Link, AnyLink, Visited, Hover, Active, Focus, FocusVisible, FocusWithin, Target, TargetWithin,
  Checked, Disabled, Enabled, Required, Optional, ReadOnly, ReadWrite, PlaceholderShown, Default,
  Indeterminate, Valid, Invalid, InRange, OutOfRange, Defined, Fullscreen, Modal, PopoverOpen, UserInvalid, UserValid,
  Playing, Paused, Muted, Autofill, Past, Current, Future, LocalLink, Host, Open, Closed,
};

// A name that may be absent, in the room of one name (std::optional took two): absent is a name no style sheet can write.
class OptionalName {
 public:
  OptionalName() = default;
  OptionalName(const std::optional<dom::Name>& other) : name_(other ? *other : Absent()) {}
  OptionalName& operator=(const std::optional<dom::Name>& other) {
    name_ = other ? *other : Absent();
    return *this;
  }
  OptionalName& operator=(const std::optional<std::string>& other) {
    if (other) name_ = *other;
    else name_ = Absent();
    return *this;
  }
  OptionalName& operator=(const dom::Name& name) {
    name_ = name;
    return *this;
  }
  OptionalName& operator=(std::string_view text) {
    name_ = text;
    return *this;
  }
  OptionalName& operator=(const std::string& text) { return *this = std::string_view(text); }
  OptionalName& operator=(const char* text) { return *this = std::string_view(text); }
  explicit operator bool() const { return has_value(); }
  bool has_value() const { return !(name_ == Absent()); }
  const dom::Name& operator*() const { return name_; }
  const dom::Name* operator->() const { return &name_; }
  void reset() { name_ = Absent(); }

 private:
  static const dom::Name& Absent() {
    static const dom::Name absent("\x01(none)");
    return absent;
  }
  dom::Name name_ = Absent();
};

struct SimpleSelector {
  enum class Kind : uint8_t {
    Type,
    Universal,
    Class,
    Id,
    Attribute,
    Pseudo,        // a pseudo-class with no arguments
    Not,           // :not(), :is(), :where(): `list`
    Is,
    Where,
    Has,           // :has(): relative selectors in `list`
    Nth,           // :nth-child() and the like
    Lang,          // :lang(): `languages`
    Dir,           // :dir(): `name` is ltr or rtl
    State,         // :state(): `value` is the custom state, which a custom element's internals list in the attribute data-solar-state
    PseudoElement, // never matches an element
    Nesting,       // &: `list` is the selector list of the rule it is nested in (none: the scoping root)
    Host,          // :host, :host(), :host-context(): `name` says which, `list` is the argument
    Heading,       // :heading and :heading(): `languages` holds the levels asked for
    Unknown,       // a pseudo-class this engine does not know: it matches nothing
  };
  Kind kind = Kind::Type;
  AttributeOperator op = AttributeOperator::Exists;  // an attribute selector
  CaseMode caseMode = CaseMode::Default;
  PseudoClass pseudo = PseudoClass::Root;
  bool fromEnd = false;
  bool ofType = false;
  // :nth-*: matches positions a*n + b (n >= 0).
  int a = 0;
  int b = 0;
  // The name of a type, class, id or attribute (case as written), or of a pseudo-element.
  // (Kept once for the whole process, as the names of elements and attributes are: a selector was 224 bytes, and a page has a hundred thousand of them.)
  dom::Name name;
  // A type's or an attribute's namespace: "*" any, "" none, or absent for "any, as no default is declared".
  OptionalName namespaceName;
  // The namespace the prefix (or the default namespace) stands for, once a style sheet has said which: what is matched against.
  OptionalName namespaceUri;
  RareString value;  // an attribute selector's
  RareStrings languages;
  std::shared_ptr<std::vector<ComplexSelector>> list;  // the arguments of :not(), :is(), :where(), :has(), :nth-child(... of S)
};

struct CompoundSelector {
  std::vector<SimpleSelector> simples;
};

struct ComplexSelector {
  // Left to right; `combinators[i]` relates compounds[i] and compounds[i + 1]. For a relative selector (inside
  // :has()) `leading` is the combinator before the first compound.
  std::vector<CompoundSelector> compounds;
  std::vector<Combinator> combinators;
  Combinator leading = Combinator::Descendant;
  bool relative = false;
  // The first compound is the & that a nested selector gets without writing it: it is not written back.
  bool implicitNesting = false;
  // A selector scoped by @scope: the implicit & is not written back, nor is a leading combinator's absence.
  bool hideNesting = false;
};

using SelectorList = std::vector<ComplexSelector>;

// Parses a selector list as querySelector does: nullopt if it is not valid (a SyntaxError). `forgiving`
// is for the lists of :is() and :where(), where what is invalid is dropped.
// Whether a selector with the pseudo-element has been read: a document with none has no first lines and letters to look for.
extern bool g_firstLetterSeen, g_firstLineSeen;
std::optional<SelectorList> ParseSelectorList(std::string_view text);
// The same for the selector of a style rule, which may use the prefixes of @namespace rules (checked by the sheet).
std::optional<SelectorList> ParseSelectorListForRule(std::string_view text);
std::optional<SelectorList> ParseSelectorListForRule(std::vector<Token> tokens);
// The selector of a style rule nested in another: relative selectors are allowed, and a selector without & is taken to have
// one in front of it. `parent` is what & stands for (the parent rule's list).
std::optional<SelectorList> ParseNestedSelectorList(std::string_view text, const std::shared_ptr<SelectorList>& parent, bool hideNesting = false);
std::optional<SelectorList> ParseNestedSelectorList(std::vector<Token> tokens, const std::shared_ptr<SelectorList>& parent, bool hideNesting = false);
bool ContainsPseudoElement(const SelectorList& list);
// The <scope-start> of an @scope rule: a selector list in which & is the parent rule's selector (or the outer scope's root).
// Pseudo-elements are not allowed in it.
std::optional<SelectorList> ParseScopeStart(std::string_view text, const std::shared_ptr<SelectorList>& parent);

// "serialize a group of selectors" (CSSOM): the text selectorText answers with.
std::string SerializeSelectorList(const SelectorList& list);
std::string SerializeComplexSelector(const ComplexSelector& selector);

// (a, b, c): the ids, the classes and attributes and pseudo-classes, and the types and pseudo-elements.
struct Specificity {
  uint32_t ids = 0;
  uint32_t classes = 0;
  uint32_t types = 0;
  bool operator<(const Specificity& o) const {
    if (ids != o.ids) return ids < o.ids;
    if (classes != o.classes) return classes < o.classes;
    return types < o.types;
  }
};
Specificity SpecificityOf(const ComplexSelector& selector);

// What a match needs to know that is not in the element.
struct MatchContext {
  const dom::Element* scope = nullptr;  // :scope
  bool quirks = false;                   // class and id names compare without regard to case
  // Matching for a pseudo-element ("before", "first-line"): only selectors that end in it match, and then its element.
  const std::string* pseudoElement = nullptr;
  // The shadow host whose tree the rule is of, for :host.
  const dom::Element* host = nullptr;
};

bool MatchesComplex(const ComplexSelector& selector, const dom::Element* element, const MatchContext& context);
// One simple selector of a compound: for the style engine's matcher, which does the common ones itself.
bool MatchesSimpleSelector(const SimpleSelector& simple, const dom::Element* element, const MatchContext& context);
// What the :has() evaluated since the last call looked at (see Take): the style of the element they were evaluated for is made from more than the element.
// One :has() that was asked of an element that is the subject or above it, with the answer it had.
struct HasQuery {
  const dom::Element* anchor;
  const SimpleSelector* selector;
  bool quirks;
  bool result;
};
struct HasUse {
  bool any = false;      // a :has() was evaluated
  bool other = false;    // for an element other than the subject (an element above it, or beside it, in the selector)
  bool sibling = false;  // with a relative selector that starts with + or ~: the elements after the element
  bool opaque = false;   // one that is not kept in queries was evaluated: only the versions of the tree say whether the style is still good
  std::vector<HasQuery> queries;
};
// The answer of a kept question for the tree as it is now (treeVersion names the tree and its states).
bool EvaluateHasQuery(const HasQuery& query, uint64_t treeVersion);
// The element the selectors that are being matched are for, until the next call: it returns the one before.
const dom::Element* SetHasSubject(const dom::Element* subject);
HasUse TakeHasUse();
void MergeHasUse(const HasUse& use);
bool MatchesAny(const SelectorList& list, const dom::Element* element, const MatchContext& context);

}  // namespace solar::css
