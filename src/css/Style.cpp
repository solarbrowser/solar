/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <optional>
#include <chrono>
#include <unordered_set>
#include <functional>
#include "solar/css/Style.h"
#include "solar/dom/Damage.h"
#include "solar/style/Block.h"
#include "solar/style/Cascade.h"
#include "solar/style/Computed.h"
#include "solar/style/Collect.h"
#include "solar/style/Engine.h"
#include "solar/style/RuleSet.h"
#include "solar/style/Selector.h"
#include "solar/css/Presentational.h"
#include "solar/css/Animation.h"
#include "solar/css/Fonts.h"
#include "solar/css/Logical.h"

#include <algorithm>
#include <array>
#include <deque>
#include <climits>
#include <cstdio>
#include <cmath>
#include <deque>
#include <map>
#include <set>
#include <unordered_map>

#include "solar/css/Calc.h"
#include "solar/css/Color.h"
#include "solar/css/Container.h"
#include "solar/css/Cssom.h"
#include "solar/css/HideRules.h"
#include "solar/css/MediaQuery.h"
#include "solar/css/Registry.h"
#include "solar/css/Selectors.h"
#include "solar/css/Shorthands.h"
#include "solar/css/Values.h"

namespace solar::layout { void SetLayoutCause(const char* cause); }

namespace solar::css {

namespace {

using Cv = ComponentValue;
using T = Token::Type;

std::string Lower(std::string_view text) {
  std::string out(text);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

uint64_t g_styleVersion = 1;
uint64_t g_animationVersion = 1;
uint64_t g_layoutSheetsVersion = 1;  // the version of the sheets, but not for a sheet that was added and told which elements it is for (the styles of those are made again, and what is read of the others is as it was)
std::unordered_set<std::string> g_inheritKeywordProps;  // the properties that a declaration gives inherit, unset or revert
bool g_styleContainerQueries = false;  // a container query asks about style() (the custom properties of the containers around an element tell its rules)
bool g_loadThrottle = false;  // the program shows pages as they load (the window): see the bringing of layout in ComputedValue
uint64_t g_layoutAnimationVersion = 1;  // the same, but not for what animations give that only changes how things are drawn
uint64_t g_authorVersion = 1;  // changed when the rules do
uint64_t g_authorNonAdditive = 1;  // the last version of them that was not a sheet that came to the document as it was (see StyleReuseFor)
bool g_anyContainerQueries = false;  // a rule with a container query has been looked at
bool g_sharedStale = false;          // the styles that elements share were worked out with sizes of containers that are not what they are now (let go of when no computation holds the cache)
uint64_t g_containerEpoch = 1;       // a new number each time layout finds the size of a container to be another than the styles were made with
void NoteUsesContainer(const dom::Element* element, bool evaluated);  // (see StyleEntry::usesContainer)
bool g_overlayScrollbars = false;
int g_sheetParsing = 0;
std::unordered_set<const CssStyleSheet*> g_removedSheets;  // sheets that left the document and were seen to as they went (NoteSheetRemoved)
CssStyleSheet* g_additiveSheet = nullptr;  // the sheet of the outermost parse, when it had no rules before
bool g_styleChangedInParse = false;
bool g_wakeAfterParse = false;
int g_styleHolds = 0;           // computations of a style that are under way: the cache is not emptied while they hold references into it
bool g_clearDeferred = false;    // it was to be emptied while one was
struct StyleHold {
  StyleHold() { ++g_styleHolds; }
  ~StyleHold() { --g_styleHolds; }
};
uint64_t g_cacheGeneration = 1;  // changed whenever the entries of the style cache are dropped (a reference to one is no longer good)
bool g_sizingMatters = true;      // an animation of sizes is running and layout found a container to be of another size because of it, or has not looked (see StyleReuseFor)
uint64_t g_sizingAnimation = 1;  // changed when what animations give changes the size of something
uint64_t g_cacheVersion = 1;   // changed when what the kept styles were made from is (not for the values animations give: each element has its own number for those)
LayoutHook g_layoutHook = nullptr;
Quanta::Context* g_activeContext = nullptr;  // the realm a style is being worked out in, for what a rule's condition needs of other elements

// ---- The user agent style sheet ----

// The rendering section of the HTML standard, as far as this engine looks at it: what each element is by default.
const char* const kUserAgentSheet = R"CSS(
html, address, blockquote, body, center, dialog, div, figure, figcaption, footer, form, header, hr, legend, listing, main, p, plaintext, pre, search, xmp,
article, aside, h1, h2, h3, h4, h5, h6, hgroup, nav, section, dir, dd, dl, dt, menu, ol, ul, details, summary, fieldset, optgroup, option { display: block; }
[hidden], area, base, basefont, datalist, head, link, meta, noembed, noframes, noscript, param, rp, script, style, template, title { display: none; }
li { display: list-item; text-align: match-parent; }
center { text-align: center; }
legend { padding-inline-start: 2px; padding-inline-end: 2px; }
input, select, button, textarea, meter, progress { appearance: auto; }
input[type=hidden i], input[type=file i], input[type=image i] { appearance: none; }
input:not([type=image i], [type=range i], [type=checkbox i], [type=radio i]) { overflow: clip !important; overflow-clip-margin: 0 !important; }
table { display: table; } caption { display: table-caption; } colgroup, colgroup[hidden] { display: table-column-group; } col, col[hidden] { display: table-column; }
thead, thead[hidden] { display: table-header-group; } tbody, tbody[hidden] { display: table-row-group; } tfoot, tfoot[hidden] { display: table-footer-group; }
tr, tr[hidden] { display: table-row; } td, th, td[hidden], th[hidden] { display: table-cell; }
input, select, button, textarea, meter, progress { display: inline-block; }
ruby { display: ruby; } rb { display: ruby-base; } rt { display: ruby-text; font-size: 50%; white-space: nowrap; } rtc { display: ruby-text-container; } slot { display: contents; }
body { margin: 8px; }
p, dl, multicol { margin-block: 1em; }
blockquote, figure { margin-block: 1em; margin-inline: 40px; }
address, cite, dfn, em, i, var { font-style: italic; }
b, strong, th { font-weight: bold; }
h1 { font-size: 2em; margin-block: 0.67em; font-weight: bold; }
h2 { font-size: 1.5em; margin-block: 0.83em; font-weight: bold; }
h3 { font-size: 1.17em; margin-block: 1em; font-weight: bold; }
h4 { font-size: 1em; margin-block: 1.33em; font-weight: bold; }
h5 { font-size: 0.83em; margin-block: 1.67em; font-weight: bold; }
h6 { font-size: 0.67em; margin-block: 2.33em; font-weight: bold; }
dd { margin-inline-start: 40px; }
ol, ul, menu, dir { margin-block: 1em; padding-inline-start: 40px; }
ul, menu, dir { list-style-type: disc; } ol { list-style-type: decimal; }
ol, ul, menu, dir { counter-reset: list-item; }
:is(dir, dl, menu, ol, ul) :is(dir, menu, ol, ul) { margin-block: 0; }
:is(dir, menu, ol, ul) :is(dir, menu, ul) { list-style-type: circle; }
:is(dir, menu, ol, ul) :is(dir, menu, ol, ul) :is(dir, menu, ul) { list-style-type: square; }
u, ins { text-decoration: underline; } s, strike, del { text-decoration: line-through; }
pre, listing, plaintext, xmp, code, kbd, samp, tt, textarea { font-family: monospace; }
pre, listing, plaintext, xmp { white-space: pre; }
small { font-size: smaller; } big { font-size: larger; } sub { vertical-align: sub; font-size: smaller; } sup { vertical-align: super; font-size: smaller; }
mark { background-color: yellow; color: black; }
a:any-link { color: #0000ee; text-decoration: underline; cursor: pointer; }
hr { color: gray; border-style: inset; border-width: 1px; margin-block: 0.5em; margin-inline: auto; overflow: hidden; }
fieldset { margin-inline: 2px; border: 2px groove; padding-block: 0.35em 0.625em; padding-inline: 0.75em; }
table { box-sizing: border-box; border-spacing: 2px; border-collapse: separate; text-indent: initial; }
td, th { padding: 1px; } th { text-align: center; }
caption { text-align: center; }
img { }
button, input, select, textarea { text-indent: initial; }
input, select, button, textarea { margin: 0em; font-size: 13.3333px; letter-spacing: normal; word-spacing: normal; line-height: normal; text-transform: none; text-shadow: none; text-align: start; }
input { padding: 1px 2px; border: 2px inset; }
input[type=hidden i] { display: none; }
input[type=search i] { box-sizing: border-box; }
input[type=checkbox i], input[type=radio i] { margin: 3px 3px 3px 4px; padding: initial; border: initial; box-sizing: border-box; }
input[type=range i] { margin: 2px; padding: initial; border: initial; }
input[type=color i] { width: 50px; height: 27px; border: 1px solid; padding: 1px 2px; box-sizing: border-box; }
input[type=button i], input[type=submit i], input[type=reset i], input[type=file i], button { padding: 1px 6px; border: 2px outset; box-sizing: border-box; text-align: center; }
textarea { padding: 2px; border: 1px solid; overflow: auto; white-space: pre-wrap; word-wrap: break-word; }
select { border: 1px solid; box-sizing: border-box; }
progress, meter { box-sizing: border-box; vertical-align: -0.2em; }
[dir]:dir(ltr), bdi:dir(ltr), input[type=tel i]:dir(ltr) { direction: ltr; }
[dir]:dir(rtl), bdi:dir(rtl) { direction: rtl; }
address, blockquote, center, div, figure, figcaption, footer, form, header, hr, legend, listing, main, p, plaintext, pre, search, xmp, summary, article, aside, h1, h2, h3, h4, h5, h6, hgroup, nav, section, table, caption, colgroup, col, thead, tbody, tfoot, tr, td, th, dir, dd, dl, dt, menu, ol, ul, li, bdi, output, [dir=ltr i], [dir=rtl i], [dir=auto i] { unicode-bidi: isolate; }
bdo, bdo[dir] { unicode-bidi: isolate-override; }
textarea[dir=auto i], pre[dir=auto i], input[dir=auto i]:is([type=search i], [type=tel i], [type=url i], [type=email i]) { unicode-bidi: plaintext; }
[popover]:not(:popover-open):not(dialog[open]) { display: none; }
[popover] { position: fixed; inset: 0; width: fit-content; height: fit-content; margin: auto; border: solid; padding: 0.25em; overflow: auto; color: CanvasText; background-color: Canvas; }
dialog:not([open]):not(:popover-open) { display: none; }
dialog { position: absolute; inset-inline: 0; width: fit-content; height: fit-content; margin: auto; border: solid; padding: 1em; background-color: Canvas; color: CanvasText; }
dialog:modal { position: fixed; overflow: auto; inset-block: 0; max-width: calc(100% - 6px - 2em); max-height: calc(100% - 6px - 2em); }
[data-solar-layer="1"] { z-index: 2147483001; }
[data-solar-layer="2"] { z-index: 2147483002; }
[data-solar-layer="3"] { z-index: 2147483003; }
[data-solar-layer="4"] { z-index: 2147483004; }
[data-solar-layer="5"] { z-index: 2147483005; }
[data-solar-layer="6"] { z-index: 2147483006; }
[data-solar-layer="7"] { z-index: 2147483007; }
[data-solar-layer="8"] { z-index: 2147483008; }
[data-solar-layer="9"] { z-index: 2147483009; }
[data-solar-layer="10"] { z-index: 2147483010; }
[data-solar-layer="11"] { z-index: 2147483011; }
[data-solar-layer="12"] { z-index: 2147483012; }
[data-solar-layer="13"] { z-index: 2147483013; }
[data-solar-layer="14"] { z-index: 2147483014; }
[data-solar-layer="15"] { z-index: 2147483015; }
[data-solar-layer="16"] { z-index: 2147483016; }
[data-solar-layer="17"] { z-index: 2147483017; }
[data-solar-layer="18"] { z-index: 2147483018; }
[data-solar-layer="19"] { z-index: 2147483019; }
[data-solar-layer="20"] { z-index: 2147483020; }
[data-solar-layer="21"] { z-index: 2147483021; }
[data-solar-layer="22"] { z-index: 2147483022; }
[data-solar-layer="23"] { z-index: 2147483023; }
[data-solar-layer="24"] { z-index: 2147483024; }
[data-solar-layer="25"] { z-index: 2147483025; }
[data-solar-layer="26"] { z-index: 2147483026; }
[data-solar-layer="27"] { z-index: 2147483027; }
[data-solar-layer="28"] { z-index: 2147483028; }
[data-solar-layer="29"] { z-index: 2147483029; }
[data-solar-layer="30"] { z-index: 2147483030; }
[data-solar-layer="31"] { z-index: 2147483031; }
[data-solar-layer="32"] { z-index: 2147483032; }
[data-solar-layer="33"] { z-index: 2147483033; }
[data-solar-layer="34"] { z-index: 2147483034; }
[data-solar-layer="35"] { z-index: 2147483035; }
[data-solar-layer="36"] { z-index: 2147483036; }
[data-solar-layer="37"] { z-index: 2147483037; }
[data-solar-layer="38"] { z-index: 2147483038; }
[data-solar-layer="39"] { z-index: 2147483039; }
[data-solar-layer="40"] { z-index: 2147483040; }
[data-solar-layer="41"] { z-index: 2147483041; }
[data-solar-layer="42"] { z-index: 2147483042; }
[data-solar-layer="43"] { z-index: 2147483043; }
[data-solar-layer="44"] { z-index: 2147483044; }
[data-solar-layer="45"] { z-index: 2147483045; }
[data-solar-layer="46"] { z-index: 2147483046; }
[data-solar-layer="47"] { z-index: 2147483047; }
[data-solar-layer="48"] { z-index: 2147483048; }
[data-solar-layer="49"] { z-index: 2147483049; }
[data-solar-layer="50"] { z-index: 2147483050; }
[data-solar-layer="51"] { z-index: 2147483051; }
[data-solar-layer="52"] { z-index: 2147483052; }
[data-solar-layer="53"] { z-index: 2147483053; }
[data-solar-layer="54"] { z-index: 2147483054; }
[data-solar-layer="55"] { z-index: 2147483055; }
[data-solar-layer="56"] { z-index: 2147483056; }
[data-solar-layer="57"] { z-index: 2147483057; }
[data-solar-layer="58"] { z-index: 2147483058; }
[data-solar-layer="59"] { z-index: 2147483059; }
[data-solar-layer="60"] { z-index: 2147483060; }
:fullscreen { position: fixed !important; top: 0 !important; left: 0 !important; right: 0 !important; bottom: 0 !important; width: 100% !important; height: 100% !important;
  max-width: none !important; max-height: none !important; margin: 0 !important; z-index: 2147483647 !important; box-sizing: border-box !important; background-color: #000; }
video:fullscreen { object-fit: contain; }
/* (The parts of an svg are turned and scaled about the origin of its coordinates, not about their own middle as a box is.) */
svg * { transform-origin: 0px 0px; }
svg foreignObject * { transform-origin: 50% 50%; }
)CSS";

struct UserAgentRule {
  SelectorList selectors;
  std::vector<DeclarationEntry> declarations;
};

const std::vector<UserAgentRule>& UserAgentRules() {
  static const std::vector<UserAgentRule> rules = [] {
    std::vector<UserAgentRule> list;
    for (const Rule& syntax : ParseStylesheetContents(kUserAgentSheet)) {
      if (syntax.isAtRule) continue;
      UserAgentRule rule;
      std::optional<SelectorList> selectors = ParseSelectorList(SerializeTrimmed(syntax.prelude));
      if (!selectors) continue;
      rule.selectors = std::move(*selectors);
      for (const BlockItem& item : ParseBlockContents(syntax.block)) {
        if (!item.isDeclaration) continue;
        std::vector<Longhand> longhands;
        if (!ExpandDeclaration(Lower(item.declaration.name), SerializeTrimmed(item.declaration.value), longhands)) continue;
        for (Longhand& l : longhands) rule.declarations.push_back({l.name, l.value, item.declaration.important, l.pendingShorthand, l.pendingText});
      }
      list.push_back(std::move(rule));
    }
    return list;
  }();
  return rules;
}

// ---- Collecting what applies ----

struct Winner {
  const DeclarationEntry* entry = nullptr;
  int origin = -1;
  int layer = 0;
  Specificity specificity;
  uint32_t order = 0;
  bool author = false;
  uint32_t rule = 0;  // the rule it came from
  uint32_t proximity = UINT32_MAX;  // from the scoping root, when in an @scope
  int context = 0;  // 0 the element's own tree; more is further out (a ::part() rule), less further in (a ::slotted() rule)
  std::vector<Winner> rest;  // what lost to it, for revert and revert-layer
};

// The declarations that win for the properties of an element, in the order of the names. The names are those of the declarations (which the winners point at and so keep), not
// copies of them, and the winners lie in one block, where a map made a node of a hundred and thirty-six bytes for each (a page of two thousand elements held ten megabytes of
// them).
class Cascade {
 public:
  struct Item {
    std::string_view first;
    Winner second;
  };
  using iterator = Item*;
  using const_iterator = const Item*;
  size_t size() const { return items_.size(); }
  bool empty() const { return items_.empty(); }
  iterator begin() { return items_.data(); }
  iterator end() { return items_.data() + items_.size(); }
  const_iterator begin() const { return items_.data(); }
  const_iterator end() const { return items_.data() + items_.size(); }
  const_iterator find(std::string_view name) const {
    const const_iterator at = Lower(name);
    return at != end() && at->first == name ? at : end();
  }
  iterator find(std::string_view name) {
    const iterator at = Lower(name);
    return at != end() && at->first == name ? at : end();
  }
  size_t count(std::string_view name) const { return find(name) != end() ? 1 : 0; }
  // The winner of a property, made empty when there is none. `stable` has to outlive the cascade (the name of a declaration does).
  Winner& Slot(const std::string& stable) {
    const std::string_view name = stable;
    const size_t at = Lower(name) - items_.data();
    if (at < items_.size() && items_[at].first == name) return items_[at].second;
    return items_.insert(items_.begin() + at, Item{name, Winner()})->second;
  }
  iterator erase(iterator it) { return items_.data() + (items_.erase(items_.begin() + (it - items_.data())) - items_.begin()); }
  // Lets go of the room that was kept for more.
  void Compact() { items_.shrink_to_fit(); }

 private:
  const_iterator Lower(std::string_view name) const {
    size_t lo = 0, hi = items_.size();
    while (lo < hi) {
      const size_t mid = (lo + hi) / 2;
      if (items_[mid].first < name) lo = mid + 1;
      else hi = mid;
    }
    return items_.data() + lo;
  }
  iterator Lower(std::string_view name) { return const_cast<iterator>(static_cast<const Cascade*>(this)->Lower(name)); }
  std::vector<Item> items_;
};

constexpr int kUnlayered = INT_MAX / 2;

bool Beats(const Winner& a, const Winner& b) {
  if (!b.entry) return true;
  if (a.origin != b.origin) return a.origin > b.origin;
  // Outer contexts win for normal declarations, inner ones for important.
  if (a.context != b.context) return (a.origin >= 2) ? a.context < b.context : a.context > b.context;
  if (a.layer != b.layer) return a.layer > b.layer;
  if (b.specificity < a.specificity) return true;
  if (a.specificity < b.specificity) return false;
  if (a.proximity != b.proximity) return a.proximity < b.proximity;
  return a.order > b.order;
}

// ---- Rejecting a style rule at a glance ----

uint64_t KeyHash(uint8_t kind, std::string_view text, bool lower) {
  uint64_t h = 1469598103934665603ull ^ kind;
  for (char c : text) {
    if (lower && c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
  }
  return h;
}

// The key of an interned name (an element's or an attribute's, in lower case), found once for each: the names are never let go, so a name's text is where it
// always is. (Each element asked for the key of its name and of each attribute's name, letter by letter, for every rule lookup.)
uint64_t NameKeyHash(uint8_t kind, const std::string& name) {
  struct Slot {
    const std::string* text = nullptr;
    uint8_t kind = 0;
    uint64_t hash = 0;
  };
  thread_local Slot cache[256];
  const uintptr_t at = reinterpret_cast<uintptr_t>(&name);
  Slot& slot = cache[((at >> 4) ^ (at >> 12) ^ kind) & 255];
  if (slot.text == &name && slot.kind == kind) return slot.hash;
  slot.text = &name;
  slot.kind = kind;
  slot.hash = KeyHash(kind, name, true);
  return slot.hash;
}

// The keys of an element: its id, its classes and its name. A style rule whose selectors all need a key the element has not can not match it.
struct ElementKeys {
  // (A few in place: these are made for every element that is asked what rules may be for it, and each was a list on the heap.)
  struct List {
    uint64_t few[12];
    size_t count = 0;
    std::vector<uint64_t> more;
    void push_back(uint64_t key) {
      if (count < 12) few[count] = key;
      else {
        if (more.empty()) more.assign(few, few + 12);
        more.push_back(key);
      }
      ++count;
    }
    const uint64_t* begin() const { return count <= 12 ? few : more.data(); }
    const uint64_t* end() const { return begin() + count; }
    size_t size() const { return count; }
    uint64_t operator[](size_t i) const { return begin()[i]; }
  } keys;
  bool usable = false;
  explicit ElementKeys(const dom::Element* element) {
    // (Class names and ids are matched without regard to case in quirks mode: no key is used there.)
    if (!element->nodeDocument || element->nodeDocument->mode == dom::Document::Mode::Quirks) return;
    usable = true;
    keys.push_back(NameKeyHash(3, element->localName.str()));
    if (const dom::Attr* id = element->FindAttribute("id")) keys.push_back(KeyHash(1, id->Value(), false));
    if (const dom::Attr* cls = element->FindAttribute("class")) {
      const std::string& v = cls->Value();
      size_t i = 0;
      while (i < v.size()) {
        while (i < v.size() && (v[i] == ' ' || v[i] == '\t' || v[i] == '\n' || v[i] == '\r' || v[i] == '\f')) ++i;
        size_t j = i;
        while (j < v.size() && !(v[j] == ' ' || v[j] == '\t' || v[j] == '\n' || v[j] == '\r' || v[j] == '\f')) ++j;
        if (j > i) keys.push_back(KeyHash(2, std::string_view(v).substr(i, j - i), false));
        i = j;
      }
    }
    // (The names of the attributes: a rule whose selector asks for one of them ends in nothing else that is a key.)
    for (const dom::Attr* attribute : element->AttributesInView()) keys.push_back(NameKeyHash(5, attribute->localName.str()));
  }
  bool Has(uint64_t key) const {
    for (uint64_t k : keys) if (k == key) return true;
    return false;
  }
};

// A selector that ends in a pseudo-element is only for that one (and for the element it is of), one that does not is only for the elements themselves.
uint64_t PseudoMarker(const std::string* pseudoElement) { return pseudoElement ? KeyHash(9, *pseudoElement, false) | 1 : 0; }

// The keys that the elements around the subject of a selector must have: those of the compounds before a descendant or child combinator.
void AncestorKeysOf(const ComplexSelector& selector, std::vector<uint64_t>& out) {
  for (size_t i = 0; i + 1 < selector.compounds.size() && i < selector.combinators.size(); ++i) {
    if (selector.combinators[i] != Combinator::Descendant && selector.combinators[i] != Combinator::Child) continue;
    uint64_t key = 0;
    bool found = false;
    const CompoundSelector& compound = selector.compounds[i];
    for (const SimpleSelector& simple : compound.simples) {
      if (simple.kind == SimpleSelector::Kind::Host || simple.kind == SimpleSelector::Kind::Unknown) { found = false; break; }
    }
    for (const SimpleSelector& simple : compound.simples) {
      if (simple.kind == SimpleSelector::Kind::Id) { key = KeyHash(1, simple.name, false); found = true; break; }
    }
    if (!found) for (const SimpleSelector& simple : compound.simples) {
      if (simple.kind == SimpleSelector::Kind::Class) { key = KeyHash(2, simple.name, false); found = true; break; }
    }
    if (!found) for (const SimpleSelector& simple : compound.simples) {
      if (simple.kind == SimpleSelector::Kind::Type && !simple.name.empty() && simple.name != "*") { key = KeyHash(3, simple.name, true); found = true; break; }
    }
    if (found) out.push_back(key);
  }
}

// What the elements above an element have, as a Bloom filter: a selector with a key that is not in it can not match.
struct Bloom {
  uint64_t words[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  void Add(uint64_t key) { const uint64_t bit = (key >> 7) & 511; words[bit >> 6] |= 1ull << (bit & 63); }
  bool Has(uint64_t key) const { const uint64_t bit = (key >> 7) & 511; return words[bit >> 6] >> (bit & 63) & 1; }
  void Merge(const Bloom& other) { for (int i = 0; i < 8; ++i) words[i] |= other.words[i]; }
};

const dom::Element* UpperElement(const dom::Element* element) {
  const dom::Node* parent = dom::ParentOf(element);
  if (!parent) return nullptr;
  if (parent->IsElement()) return static_cast<const dom::Element*>(parent);
  if (parent->IsFragment() && static_cast<const dom::DocumentFragment*>(parent)->isShadowRoot) return static_cast<const dom::DocumentFragment*>(parent)->host;
  return nullptr;
}

// The keys of the element and the ones above it.
const Bloom& BloomWithSelf(const dom::Element* element) {
  static std::unordered_map<const dom::Element*, Bloom> memo;
  static uint64_t version = 0;
  const uint64_t now = dom::DocumentVersion();
  if (version != now) { memo.clear(); version = now; }
  const auto found = memo.find(element);
  if (found != memo.end()) return found->second;
  std::vector<const dom::Element*> chain;
  const dom::Element* up = element;
  while (up && memo.find(up) == memo.end()) { chain.push_back(up); up = UpperElement(up); }
  for (size_t i = chain.size(); i-- > 0;) {
    Bloom bloom;
    const dom::Element* above = UpperElement(chain[i]);
    if (above) bloom = memo[above];
    const ElementKeys own{chain[i]};
    for (uint64_t key : own.keys) bloom.Add(key);
    memo[chain[i]] = bloom;
  }
  return memo[element];
}

void WorkOutQuickKeys(CssRule& rule);

// A conditional group (@media, @supports) is for the elements that any of the style rules in it is for.
void WorkOutGroupKeys(CssRule& rule) {
  CssRule::Quick& q = rule.QuickMut();
  q.keys.clear();
  q.markers.clear();
  q.state = 1;
  for (CssRule* inner : rule.rules) {
    if (inner->kind != RuleKind::Style && inner->kind != RuleKind::Media && inner->kind != RuleKind::Supports) {
      // (Comments and the like are not rules; anything else the group holds is looked at every time.)
      q.state = 2; q.keys.clear(); q.markers.clear(); return;
    }
    if (inner->kind == RuleKind::Style && (!inner->rules.empty() || !inner->selectors || !inner->style)) { q.state = 2; q.keys.clear(); q.markers.clear(); return; }
    if (inner->quickState() == 0) WorkOutQuickKeys(*inner);
    if (inner->quickState() != 1) { q.state = 2; q.keys.clear(); q.markers.clear(); return; }
    q.keys.insert(q.keys.end(), inner->quickKeys().begin(), inner->quickKeys().end());
    q.markers.insert(q.markers.end(), inner->quickMarkers().begin(), inner->quickMarkers().end());
  }
}

// The key of each selector of a list (see above), or false when one of them has none.
// The key of a compound selector, if it has one: an id says most, then a class; a type, then the name of an attribute, are the last resorts.
bool CompoundKey(const CompoundSelector& compound, uint64_t& key, int depth = 0) {
  for (const SimpleSelector& simple : compound.simples) {
    if (simple.kind == SimpleSelector::Kind::Id) { key = KeyHash(1, simple.name, false); return true; }
  }
  for (const SimpleSelector& simple : compound.simples) {
    if (simple.kind == SimpleSelector::Kind::Class) { key = KeyHash(2, simple.name, false); return true; }
  }
  for (const SimpleSelector& simple : compound.simples) {
    if (simple.kind == SimpleSelector::Kind::Type && !simple.name.empty() && simple.name != "*") { key = KeyHash(3, simple.name, true); return true; }
  }
  for (const SimpleSelector& simple : compound.simples) {
    if (simple.kind == SimpleSelector::Kind::Attribute && !simple.namespaceName && !simple.namespaceUri && !simple.name.empty()) { key = KeyHash(5, simple.name, true); return true; }
  }
  (void)depth;
  return false;
}

bool KeysOf(const SelectorList& list, std::vector<uint64_t>& keys, std::vector<uint64_t>& markers) {
  keys.clear();
  markers.clear();
  for (const ComplexSelector& selector : list) {
    uint64_t marker = 0;
    std::vector<uint64_t> own;  // (more than one for a selector that ends in :is() or :where(): one for each of its alternatives)
    bool awkward = selector.compounds.empty();
    if (!awkward) {
      const CompoundSelector& last = selector.compounds.back();
      int pseudoElements = 0;
      for (const SimpleSelector& simple : last.simples) {
        if (simple.kind == SimpleSelector::Kind::PseudoElement) { ++pseudoElements; marker = PseudoMarker(&simple.name.str()); }
        if (simple.kind == SimpleSelector::Kind::Host || simple.kind == SimpleSelector::Kind::Unknown) awkward = true;
      }
      if (pseudoElements > 1) awkward = true;
      if (!awkward) {
        uint64_t key = 0;
        if (CompoundKey(last, key)) own.push_back(key);
        else {
          // :is() and :where(): an element has one of the keys of its alternatives, when each has one.
          for (const SimpleSelector& simple : last.simples) {
            if ((simple.kind == SimpleSelector::Kind::Is || simple.kind == SimpleSelector::Kind::Where) && simple.list && !simple.list->empty()) {
              std::vector<uint64_t> inner;
              bool all = true;
              for (const ComplexSelector& alternative : *simple.list) {
                uint64_t k = 0;
                if (alternative.compounds.empty() || !CompoundKey(alternative.compounds.back(), k)) { all = false; break; }
                inner.push_back(k);
              }
              if (all) { own = inner; break; }
            }
          }
        }
        if (own.empty() && marker) own.push_back(0);  // (a pseudo-element on its own: the pseudo-element is the key)
      }
    }
    if (awkward || own.empty()) { keys.clear(); markers.clear(); return false; }
    for (uint64_t key : own) {
      keys.push_back(key ^ marker);
      markers.push_back(marker);
    }
  }
  return true;
}


void WorkOutQuickKeys(CssRule& rule) {
  if (rule.kind == RuleKind::Media || rule.kind == RuleKind::Supports) { WorkOutGroupKeys(rule); return; }
  CssRule::Quick& q = rule.QuickMut();
  q.state = rule.selectors && KeysOf(*rule.selectors, q.keys, q.markers) ? 1 : 2;
  if (q.state == 2) { q.keys.clear(); q.markers.clear(); }
  q.ancestors.clear();
  if (rule.selectors) {
    for (const ComplexSelector& selector : *rule.selectors) {
      q.ancestors.emplace_back();
      AncestorKeysOf(selector, q.ancestors.back());
    }
  }
}

// The style rules of a long list of rules, sorted by the key they need of an element: an element only looks at the rules it could match.
struct RuleIndex {
  uint64_t version = 0;
  size_t size = 0;
  std::vector<uint32_t> always;  // the rules that can not be told by a key (not style rules, nested rules, selectors with no key)
  std::unordered_map<uint64_t, std::vector<uint32_t>> buckets;
};

void BuildRuleIndex(const std::vector<CssRule*>& rules, RuleIndex& index) {
  for (uint32_t i = 0; i < rules.size(); ++i) {
    CssRule* rule = rules[i];
    const bool group = rule->kind == RuleKind::Media || rule->kind == RuleKind::Supports;
    if (!group && (rule->kind != RuleKind::Style || !rule->selectors || !rule->style || !rule->rules.empty())) { index.always.push_back(i); continue; }
    if (rule->quickState() == 0) WorkOutQuickKeys(*rule);
    if (rule->quickState() != 1) { index.always.push_back(i); continue; }
    std::vector<uint64_t> done;
    for (uint64_t key : rule->quickKeys()) {
      if (std::find(done.begin(), done.end(), key) != done.end()) continue;
      done.push_back(key);
      index.buckets[key].push_back(i);
    }
  }
}

// The keys a selector can be told by (an id, a class, a type, then the name of an attribute; for :is() and :where() the keys of each of its selectors), when it has them:
// an element that has none of them can not be what the selector is for.
bool KeysOfComplex(const ComplexSelector& selector, std::vector<uint64_t>& out, int depth) {
  if (selector.compounds.empty() || depth > 3) return false;
  const CompoundSelector& last = selector.compounds.back();
  uint64_t marker = 0;
  int pseudoElements = 0;
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::PseudoElement) { ++pseudoElements; marker = PseudoMarker(&simple.name.str()); }
    if (simple.kind == SimpleSelector::Kind::Host || simple.kind == SimpleSelector::Kind::Unknown) return false;
  }
  if (pseudoElements > 1) return false;
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Id) { out.push_back(KeyHash(1, simple.name, false) ^ marker); return true; }
  }
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Class) { out.push_back(KeyHash(2, simple.name, false) ^ marker); return true; }
  }
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Type && !simple.name.empty() && simple.name != "*") { out.push_back(KeyHash(3, simple.name, true) ^ marker); return true; }
  }
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Attribute && !simple.namespaceName && !simple.namespaceUri && !simple.name.empty()) { out.push_back(KeyHash(5, simple.name, true) ^ marker); return true; }
  }
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Pseudo && simple.pseudo == PseudoClass::Root) { out.push_back(KeyHash(6, "root", false) ^ marker); return true; }
  }
  if (marker == 0) {
    for (const SimpleSelector& simple : last.simples) {
      if ((simple.kind == SimpleSelector::Kind::Is || simple.kind == SimpleSelector::Kind::Where) && simple.list && !simple.list->empty()) {
        const size_t before = out.size();
        bool all = true;
        for (const ComplexSelector& inner : *simple.list) {
          if (!KeysOfComplex(inner, out, depth + 1)) { all = false; break; }
        }
        if (all) return true;
        out.resize(before);
      }
    }
  }
  if (marker != 0) { out.push_back(marker); return true; }  // (a pseudo-element on its own: the pseudo-element is the key)
  return false;
}

// The same index as BuildRuleIndex makes, with the keys above: more of the rules can be told by a key.
void BuildFlatIndex(const std::vector<CssRule*>& rules, RuleIndex& index) {
  std::vector<uint64_t> keys;
  for (uint32_t i = 0; i < rules.size(); ++i) {
    CssRule* rule = rules[i];
    if (rule->kind == RuleKind::Container) {
      // A container query is for the elements that any of the plain style rules in it is for: one that has none of their keys is not asked of the containers (every element was, for each group of
      // a page that has a hundred of them, as a list that was looked at in full).
      keys.clear();
      bool all = !rule->rules.empty();
      for (CssRule* inner : rule->rules) {
        if (inner->kind != RuleKind::Style || !inner->selectors || !inner->style || !inner->rules.empty() || inner->selectors->empty()) { all = false; break; }
        for (const ComplexSelector& selector : *inner->selectors) {
          if (!KeysOfComplex(selector, keys, 0)) { all = false; break; }
        }
        if (!all) break;
      }
      if (!all) { index.always.push_back(i); continue; }
      std::sort(keys.begin(), keys.end());
      keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
      for (uint64_t key : keys) index.buckets[key].push_back(i);
      continue;
    }
    if (rule->kind != RuleKind::Style || !rule->selectors || !rule->style || !rule->rules.empty()) { index.always.push_back(i); continue; }
    keys.clear();
    bool all = !rule->selectors->empty();
    for (const ComplexSelector& selector : *rule->selectors) {
      if (!KeysOfComplex(selector, keys, 0)) { all = false; break; }
    }
    if (!all) { index.always.push_back(i); continue; }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    for (uint64_t key : keys) index.buckets[key].push_back(i);
  }
}

const RuleIndex& IndexOf(const std::vector<CssRule*>& rules) {
  static std::unordered_map<const void*, RuleIndex> indexes;
  const uint64_t version = g_authorVersion;
  RuleIndex& index = indexes[&rules];
  if (index.version == version && index.size == rules.size()) return index;
  index = RuleIndex();
  index.version = version;
  index.size = rules.size();
  BuildRuleIndex(rules, index);
  if (indexes.size() > 4096) { indexes.clear(); return IndexOf(rules); }
  return index;
}

// The rules of the author sheets of a tree with every @media, @supports, @layer and @import in them settled (what they hold is in the list, in order, with the
// cascade layer it is in), and an index of them: an element looks at the rules of its keys, not at each group of a page that has thousands of them.
struct FlatList {
  std::vector<CssRule*> rules;
  std::vector<int> layers;
  std::vector<uint32_t> pathIds;
  std::vector<std::string> paths;
  RuleIndex index;
  // What a rule needs of the elements above the subject, for the rules that can be told by it alone (one selector, nothing nested in it): the first two keys of the
  // selector's ancestors, 0 for none. An element looks at these before it looks at the rule.
  std::vector<uint64_t> ancestorKey1, ancestorKey2;
  // The same for a rule of several selectors (a list with commas): the first two keys of the ancestors of each, where every one of them has some: the rule is looked at only if the elements above
  // have the keys of one of them. altOf[position] is the number of its list in `alts` plus one, or 0.
  std::vector<uint32_t> altOf;
  std::vector<std::vector<std::pair<uint64_t, uint64_t>>> alts;
  uint32_t lastPath = 0;
  void Push(CssRule* rule, int layer, const std::string& path) {
    if (paths.empty()) paths.push_back(std::string());
    if (paths[lastPath] != path) {
      lastPath = static_cast<uint32_t>(paths.size());
      for (uint32_t i = 0; i < paths.size(); ++i) if (paths[i] == path) { lastPath = i; break; }
      if (lastPath == paths.size()) paths.push_back(path);
    }
    rules.push_back(rule);
    layers.push_back(layer);
    pathIds.push_back(lastPath);
  }
};

bool HoldsAnonymousLayer(const CssRule* rule) {
  if ((rule->kind == RuleKind::LayerBlock && rule->name().empty()) || (rule->kind == RuleKind::Import && rule->layerName() == "\x01")) return true;
  for (const CssRule* inner : rule->rules) if (HoldsAnonymousLayer(inner)) return true;
  return false;
}

// Whether an @supports condition holds: what is supported does not change, so the answer for a text is kept.
bool SupportsText(const std::string& text) {
  static std::unordered_map<std::string, bool> answers;
  const auto found = answers.find(text);
  if (found != answers.end()) return found->second;
  const bool result = SupportsCondition(ParseComponentValues(text));
  answers.emplace(text, result);
  return result;
}

// A number for which sheets there are and in what order.
uint64_t SheetsSignature(const std::vector<CssStyleSheet*>& sheets) {
  uint64_t h = sheets.size();
  for (const CssStyleSheet* sheet : sheets) h = h * 1000003 + reinterpret_cast<uintptr_t>(sheet);
  return h;
}
bool NoFlatRules() {
  static const bool off = std::getenv("SOLAR_NO_FLAT_RULES") != nullptr;
  return off;
}
struct Gatherer {
  dom::Element* element;
  MatchContext matchContext;
  Cascade& winners;
  uint32_t order = 0;
  uint32_t ruleSerial = 0;
  uint32_t proximity = UINT32_MAX;
  // The cascade layers of the tree, by path ("A.B"; an anonymous layer has a name no one can write). They are ordered by where they
  // are first named, a layer's sublayers below it: the rank of a path is its place in that order.
  std::map<std::string, std::vector<std::string>> layerChildren;
  std::map<std::string, int> layerRank;
  std::shared_ptr<const std::map<std::string, int>> sharedRank;  // the ranks that were worked out for the tree (not copied for each element)
  std::string layerPath;
  bool collecting = false;  // only finding the layers
  // A dry run of the rules of a container group, to see whether any of them is for the element at all: nothing is added to the cascade, and the condition of the group is not asked.
  bool probing = false;
  bool probeHit = false;
  bool startingMode = false;  // the starting style of the element is being made: @starting-style rules count
  int anonymousLayers = 0;  // the anonymous layers are numbered as they are met, the same in both passes
  MediaEnvironment media = EnvironmentFor(element->nodeDocument);
  bool hostScoped = false;  // the rules are of a shadow tree and the element is its host: author rules of the outer tree win
  int layerBase = 0;        // added to the rank of a layer: a shadow host's rules are below the rules around them
  // Rules that reach into another tree: ::slotted() rules of the slot's tree, ::part() rules of the trees around a shadow host.
  enum class Mode { Own, Slotted, Part } mode = Mode::Own;
  const dom::Element* slot = nullptr;       // Slotted: the slot the element is assigned to
  const dom::Element* partHost = nullptr;   // Part: the host whose shadow tree the element is in
  std::vector<std::string> partNames;       // Part: the names the element has in that tree
  int contextRank = 0;
  ElementKeys keys{element};
  const Bloom* aboveBloom = nullptr;
  bool aboveKnown = false;
  // What the elements above the element have (none if it has none above).
  const Bloom* AncestorBloom() {
    if (!aboveKnown) {
      aboveKnown = true;
      const dom::Element* upper = UpperElement(element);
      aboveBloom = upper ? &BloomWithSelf(upper) : nullptr;
    }
    return aboveBloom;
  }

  void RegisterLayer(const std::string& path) {
    if (path.empty() || layerRank.count(path)) return;
    layerRank[path] = -1;
    const size_t dot = path.rfind('.');
    const std::string parent = dot == std::string::npos ? "" : path.substr(0, dot);
    RegisterLayer(parent);
    layerChildren[parent].push_back(path);
  }
  void RankLayers() {
    int counter = 0;
    anonymousLayers = 0;
    std::function<void(const std::string&)> visit = [&](const std::string& path) {
      for (const std::string& child : layerChildren[path]) visit(child);
      if (!path.empty()) layerRank[path] = counter++;
    };
    visit("");
  }
  std::string Child(const std::string& name) const { return layerPath.empty() ? name : layerPath + "." + name; }
  int RankOf(const std::string& path) {
    const std::map<std::string, int>& ranks = sharedRank ? *sharedRank : layerRank;
    const auto found = ranks.find(path);
    return layerBase + (found == ranks.end() ? 0 : found->second);
  }

  // Whether the selector, as the rules of the current mode read it, is for the element.
  bool Matches(const ComplexSelector& selector, Specificity& extra);

  void Offer(const DeclarationEntry& entry, bool author, bool inlineStyle, int layer, Specificity spec) {
    if (probing) {
      probeHit = true;
      return;
    }
    Winner candidate;
    candidate.entry = &entry;
    candidate.author = author;
    candidate.specificity = spec;
    candidate.order = ++order;
    candidate.rule = ruleSerial;
    candidate.proximity = proximity;
    candidate.context = contextRank;
    if (inlineStyle) candidate.specificity = Specificity{1000000, 0, 0};
    // Normal: user agent, author; important: author, user agent. Layers reverse for important declarations.
    candidate.origin = entry.important ? (author ? 2 : 3) : (author ? 1 : 0);
    candidate.layer = entry.important ? (layer == kUnlayered ? -1 : 1000000 - layer) : layer;
    if (inlineStyle) candidate.layer = INT_MAX;  // element-attached styles come before the layers are looked at
    Winner& slot = winners.Slot(entry.name);
    if (Beats(candidate, slot)) {
      candidate.rest = std::move(slot.rest);
      if (slot.entry) {
        Winner lost = slot;
        lost.rest.clear();
        candidate.rest.push_back(std::move(lost));
      }
      slot = std::move(candidate);
    } else {
      slot.rest.push_back(std::move(candidate));
    }
  }

  // `outer` is the specificity of the style rule these rules are in, when it matched the element: its nested declarations
  // apply as it does.
  void Rules(const std::vector<CssRule*>& all, int layer, const Specificity* outer = nullptr, bool picked = false) {
    std::vector<CssRule*> candidates;
    const bool indexed = !picked && !collecting && mode == Mode::Own && keys.usable && all.size() >= 48;
    if (indexed) {
      const RuleIndex& index = IndexOf(all);
      const uint64_t marker = PseudoMarker(matchContext.pseudoElement);
      // The rules of the buckets of the element's keys and the rules that have no key, each list in the order of the rules: merged, without copying them first.
      struct Run {
        const uint32_t* at;
        const uint32_t* end;
      };
      std::vector<Run> runs;
      runs.reserve(keys.keys.size() + 3);
      if (!index.always.empty()) runs.push_back({index.always.data(), index.always.data() + index.always.size()});
      const auto take = [&](uint64_t key) {
        const auto found = index.buckets.find(key);
        if (found != index.buckets.end() && !found->second.empty()) runs.push_back({found->second.data(), found->second.data() + found->second.size()});
      };
      for (uint64_t key : keys.keys) take(key ^ marker);
      if (marker) take(marker);
      size_t total = 0;
      for (const Run& run : runs) total += static_cast<size_t>(run.end - run.at);
      candidates.reserve(total);
      uint32_t last = UINT32_MAX;
      for (;;) {
        Run* best = nullptr;
        for (Run& run : runs) {
          if (run.at != run.end && (!best || *run.at < *best->at)) best = &run;
        }
        if (!best) break;
        const uint32_t position = *best->at++;
        if (position != last) {
          candidates.push_back(all[position]);
          last = position;
        }
      }
    }
    const std::vector<CssRule*>& rules = indexed ? candidates : all;
    for (CssRule* rule : rules) Rule(rule, layer, outer);
  }

  // One rule of a list: what it holds, if it is for the element.
  void Rule(CssRule* rule, int layer, const Specificity* outer) {
    {
      if (collecting && rule->kind == RuleKind::Scope) {
        Rules(rule->rules, layer, outer);
        return;
      }
      if (collecting && (rule->kind == RuleKind::Style || rule->kind == RuleKind::NestedDeclarations)) return;
      switch (rule->kind) {
        case RuleKind::NestedDeclarations:
          if (outer && rule->style) {
            ++ruleSerial;
            for (const DeclarationEntry& entry : rule->style->items) Offer(entry, true, false, layer, *outer);
          }
          break;
        case RuleKind::Style: {
          // (The compare mode of the new style engine: what it takes of the rules that are looked at is read and checked against the CSSOM's: see style/Block.cpp.)
          static const bool verifyStyle = std::getenv("SOLAR_STYLE_VERIFY") != nullptr;
          if (verifyStyle && rule->style) rule->style->items.Compiled();
          if (!rule->selectors || !rule->style) break;
          if (!collecting && mode == Mode::Own && keys.usable) {
            if (rule->quickState() == 0) WorkOutQuickKeys(*rule);
            if (rule->quickState() == 1) {
              const uint64_t marker = PseudoMarker(matchContext.pseudoElement);
              bool possible = false;
              for (size_t j = 0; j < rule->quickKeys().size() && !possible; ++j) {
                if (rule->quickMarkers()[j] != marker) continue;
                const uint64_t base = rule->quickKeys()[j] ^ marker;
                possible = base == 0 || keys.Has(base);
              }
              if (!possible) {
                if (!rule->rules.empty()) Rules(rule->rules, layer, nullptr);
                break;
              }
            }
          }
          Specificity best;
          bool matched = false;
          const bool screening = !collecting && mode == Mode::Own && keys.usable && rule->quickAncestors().size() == rule->selectors->size();
          for (size_t selectorIndex = 0; selectorIndex < rule->selectors->size(); ++selectorIndex) {
            const ComplexSelector& selector = (*rule->selectors)[selectorIndex];
            if (screening && !rule->quickAncestors()[selectorIndex].empty()) {
              const Bloom* above = AncestorBloom();
              bool possible = above != nullptr;
              if (possible) for (uint64_t key : rule->quickAncestors()[selectorIndex]) if (!above->Has(key)) { possible = false; break; }
              if (!possible) continue;
            }
            Specificity extra;
            if (Matches(selector, extra)) {
              Specificity s = SpecificityOf(selector);
              s.ids += extra.ids;
              s.classes += extra.classes;
              s.types += extra.types;
              if (!matched || best < s) best = s;
              matched = true;
            }
          }
          if (matched) {
            ++ruleSerial;
                        for (const DeclarationEntry& entry : rule->style->items) Offer(entry, true, false, layer, best);
          }
          // Rules nested in a style rule apply on their own selectors; its trailing declarations as it does.
          Rules(rule->rules, layer, matched ? &best : nullptr);
          break;
        }
        case RuleKind::Scope: {
          // The scoping roots of the element: the elements it is inside of (or is) that <scope-start> matches, or the parent of
          // the sheet's owner; those with no <scope-end> element between them and the element.
          const auto parentElement = [](const dom::Element* e) -> const dom::Element* { return dom::ParentOf(e) ? dom::AsElement(dom::ParentOf(e)) : nullptr; };
          const dom::Element* implicitRoot = nullptr;
          if (!rule->scopeStart()) {
            const CssStyleSheet* sheet = rule->parentSheet;
            while (sheet && sheet->ownerRule && sheet->ownerRule->parentSheet) sheet = sheet->ownerRule->parentSheet;
            if (sheet && sheet->ownerNode && dom::ParentOf(sheet->ownerNode)) {
              const dom::Node* parent = dom::ParentOf(sheet->ownerNode);
              if (const dom::Element* e = dom::AsElement(parent)) implicitRoot = e;
              else if (parent->IsFragment() && static_cast<const dom::DocumentFragment*>(parent)->isShadowRoot) implicitRoot = static_cast<const dom::DocumentFragment*>(parent)->host;
            }
            if (!implicitRoot) break;
          }
          bool insideScope = false;
          for (const CssRule* up = rule->parentRule; up && !insideScope; up = up->parentRule) insideScope = up->kind == RuleKind::Scope;
          std::vector<std::pair<const dom::Element*, uint32_t>> roots;
          uint32_t distance = 0;
          for (const dom::Element* up = element; up; up = parentElement(up), ++distance) {
            bool isRoot;
            if (rule->scopeStart()) {
              MatchContext c = matchContext;
              isRoot = MatchesAny(*rule->scopeStart(), up, c);
            } else {
              isRoot = up == implicitRoot;
            }
            if (!isRoot) continue;
            if (insideScope && matchContext.scope) {
              // The root of a scope inside another is in the outer one.
              bool within = false;
              for (const dom::Element* x = up; x && !within; x = parentElement(x)) within = x == matchContext.scope;
              if (!within) continue;
            }
            bool limited = false;
            if (rule->scopeEnd()) {
              MatchContext c = matchContext;
              c.scope = up;
              for (const dom::Element* x = element; x && !limited; x = x == up ? nullptr : parentElement(x)) limited = MatchesAny(*rule->scopeEnd(), x, c);
            }
            if (!limited) roots.push_back({up, distance});
          }
          const dom::Element* savedScope = matchContext.scope;
          const uint32_t savedProximity = proximity;
          const Specificity none;
          for (const auto& [root, d] : roots) {
            matchContext.scope = root;
            proximity = d;
            Rules(rule->rules, layer, root == element ? &none : nullptr);
          }
          matchContext.scope = savedScope;
          proximity = savedProximity;
          break;
        }
        case RuleKind::StartingStyle:
          // (The layers it names are the document's, whether or not it is the starting style that is being made.)
          if (startingMode || collecting) Rules(rule->rules, layer, outer);
          break;
        case RuleKind::Media:
          if (!rule->media || MediaListMatches(rule->media->queries, media)) Rules(rule->rules, layer, outer);
          break;
        case RuleKind::Supports:
          if (SupportsText(rule->supportsText())) Rules(rule->rules, layer, outer);
          break;
        case RuleKind::Container:
          if (collecting) {
            Rules(rule->rules, layer, outer);
            break;
          }
          if (element->nodeDocument) element->nodeDocument->containerQueriesSeen = true;
          g_anyContainerQueries = true;
          if (!g_styleContainerQueries && rule->prelude().find("tyle(") != std::string::npos) g_styleContainerQueries = true;
          if (probing) {
            Rules(rule->rules, layer, outer);
            break;
          }
          {
            // A group none of whose rules is for the element is nothing to it, whatever the sizes of the containers are: it is not asked of them, and the style is not made from them.
            const bool wasHit = probeHit;
            probing = true;
            probeHit = false;
            Rules(rule->rules, layer, outer);
            probing = false;
            const bool anyFor = probeHit;
            probeHit = wasHit;
            if (!anyFor) break;
          }
          {
            // (The style of an element is made by whoever asks for it, layout among them, which has no computation of a style going on: the document's context asks the sizes then.)
            Quanta::Context* asking = g_activeContext ? g_activeContext : (element->nodeDocument ? element->nodeDocument->context : nullptr);
            NoteUsesContainer(element, asking != nullptr);
            if (asking && ContainerRuleMatches(*asking, const_cast<dom::Element*>(element), matchContext.pseudoElement != nullptr, rule->prelude())) Rules(rule->rules, layer, outer);
          }
          break;
        case RuleKind::Import: {
          CssStyleSheet* imported = rule->importedSheet();
          if (imported && imported->disabled) break;
          if (rule->media && !MediaListMatches(rule->media->queries, media)) break;
          if (!rule->supportsText().empty() && !SupportsText(rule->supportsText())) break;
          const std::string savedPath = layerPath;
          int id = layer;
          if (!rule->layerName().empty()) {
            layerPath = Child(rule->layerName() == "\x01" ? "\x01" + std::to_string(++anonymousLayers) : rule->layerName().str());
            if (collecting) RegisterLayer(layerPath);
            id = RankOf(layerPath);
          }
          if (imported) Rules(imported->rules, id);
          layerPath = savedPath;
          break;
        }
        case RuleKind::LayerBlock: {
          const std::string savedPath = layerPath;
          layerPath = Child(rule->name().empty() ? "\x01" + std::to_string(++anonymousLayers) : rule->name().str());
          if (collecting) RegisterLayer(layerPath);
          Rules(rule->rules, RankOf(layerPath), outer);
          layerPath = savedPath;
          break;
        }
        case RuleKind::LayerStatement: {
          size_t start = 0;
          const std::string& names = rule->layerName();
          while (start < names.size()) {
            size_t comma = names.find(", ", start);
            if (collecting) RegisterLayer(Child(names.substr(start, comma == std::string::npos ? std::string::npos : comma - start)));
            if (comma == std::string::npos) break;
            start = comma + 2;
          }
          break;
        }
        default: break;
      }
    }
  }

  // The rules of a list put into a FlatList the way Rules would walk them for an element of no particular kind: a group whose condition does not hold is
  // left out, what a group holds comes in place of it. Anything that has to be asked of the element (a style rule, a container query, a scope) is kept as it is.
  void Flatten(const std::vector<CssRule*>& rules, int layer, FlatList& out, bool& unsafe, bool onlyTails = false) {
    for (CssRule* rule : rules) {
      switch (rule->kind) {
        case RuleKind::Media:
          if (!rule->media || MediaListMatches(rule->media->queries, media)) Flatten(rule->rules, layer, out, unsafe, onlyTails);
          break;
        case RuleKind::Supports:
          if (SupportsText(rule->supportsText())) Flatten(rule->rules, layer, out, unsafe, onlyTails);
          break;
        case RuleKind::StartingStyle: case RuleKind::LayerStatement: break;
        case RuleKind::Import: {
          CssStyleSheet* imported = rule->importedSheet();
          if (imported && imported->disabled) break;
          if (rule->media && !MediaListMatches(rule->media->queries, media)) break;
          if (!rule->supportsText().empty() && !SupportsText(rule->supportsText())) break;
          const std::string savedPath = layerPath;
          int id = layer;
          if (!rule->layerName().empty()) {
            layerPath = Child(rule->layerName() == "\x01" ? "\x01" + std::to_string(++anonymousLayers) : rule->layerName().str());
            id = RankOf(layerPath);
          }
          if (imported) Flatten(imported->rules, id, out, unsafe, onlyTails);
          layerPath = savedPath;
          break;
        }
        case RuleKind::LayerBlock: {
          const std::string savedPath = layerPath;
          layerPath = Child(rule->name().empty() ? "\x01" + std::to_string(++anonymousLayers) : rule->name().str());
          Flatten(rule->rules, RankOf(layerPath), out, unsafe, onlyTails);
          layerPath = savedPath;
          break;
        }
        case RuleKind::Keyframes: case RuleKind::Keyframe: case RuleKind::FontFace: case RuleKind::Page: case RuleKind::Namespace: case RuleKind::CounterStyle:
        case RuleKind::Property: case RuleKind::FontPaletteValues: case RuleKind::PositionTry: case RuleKind::NestedDeclarations:
          break;  // (nothing in them is for an element: what is at the top of a list of rules does nothing)
        default:
          // (The rules for ::slotted() and ::part() are the only ones that are for an element from another tree: the rest are left out of that list.)
          if (onlyTails && rule->kind == RuleKind::Style && rule->rules.empty() && rule->selectors) {
            bool tail = false;
            for (const ComplexSelector& selector : *rule->selectors) {
              if (selector.compounds.empty() || selector.compounds.back().simples.empty()) continue;
              const SimpleSelector& last = selector.compounds.back().simples.back();
              if (last.kind == SimpleSelector::Kind::PseudoElement && (last.name == "slotted" || last.name == "part")) tail = true;
            }
            if (!tail) break;
          }
          // (A layer with no name met inside what is asked of the element would be numbered by how many of those the element meets.)
          if (HoldsAnonymousLayer(rule)) unsafe = true;
          out.Push(rule, layer, layerPath);
          break;
      }
    }
  }

  // The rules of a FlatList for the element: those of its keys, in the order of the list.
  void FlatRules(const FlatList& flat) {
    std::vector<uint32_t> positions;
    if (keys.usable && mode == Mode::Own) {
      const uint64_t marker = PseudoMarker(matchContext.pseudoElement);
      struct Run { const uint32_t* at; const uint32_t* end; };
      std::vector<Run> runs;
      runs.reserve(keys.keys.size() + 3);
      if (!flat.index.always.empty()) runs.push_back({flat.index.always.data(), flat.index.always.data() + flat.index.always.size()});
      const auto take = [&](uint64_t key) {
        const auto found = flat.index.buckets.find(key);
        if (found != flat.index.buckets.end() && !found->second.empty()) runs.push_back({found->second.data(), found->second.data() + found->second.size()});
      };
      for (uint64_t key : keys.keys) take(key ^ marker);
      if (marker) take(marker);
      for (const dom::Attr* attribute : element->AttributesInView()) take(NameKeyHash(5, attribute->localName.str()) ^ marker);
      if (dom::ParentOf(element) && dom::ParentOf(element)->IsDocument()) take(KeyHash(6, "root", false) ^ marker);  // (the rules for :root)
      size_t total = 0;
      for (const Run& run : runs) total += static_cast<size_t>(run.end - run.at);
      positions.reserve(total);
      uint32_t last = UINT32_MAX;
      for (;;) {
        Run* best = nullptr;
        for (Run& run : runs) if (run.at != run.end && (!best || *run.at < *best->at)) best = &run;
        if (!best) break;
        const uint32_t position = *best->at++;
        if (position != last) { positions.push_back(position); last = position; }
      }
    } else {
      positions.resize(flat.rules.size());
      for (uint32_t i = 0; i < positions.size(); ++i) positions[i] = i;
    }
    const bool screening = keys.usable && mode == Mode::Own && !flat.ancestorKey1.empty();
    for (const uint32_t position : positions) {
      if (screening && flat.ancestorKey1[position]) {
        // (What the rule needs of the elements above, looked at without the rule: the same answer its own screening gives.)
        const Bloom* above = AncestorBloom();
        if (!above || !above->Has(flat.ancestorKey1[position]) || (flat.ancestorKey2[position] && !above->Has(flat.ancestorKey2[position]))) continue;
      } else if (screening && !flat.altOf.empty() && flat.altOf[position]) {
        const Bloom* above = AncestorBloom();
        bool possible = false;
        if (above) for (const auto& [first, second] : flat.alts[flat.altOf[position] - 1]) if (above->Has(first) && (!second || above->Has(second))) { possible = true; break; }
        if (!possible) continue;
      }
      const std::string& path = flat.paths[flat.pathIds[position]];
      if (layerPath != path) layerPath = path;
      Rule(flat.rules[position], flat.layers[position], nullptr);
    }
    layerPath.clear();
  }

  // Every rule of a list (a short one: the rules for ::slotted() or ::part() of a tree).
  void EveryRule(const FlatList& flat) {
    for (size_t position = 0; position < flat.rules.size(); ++position) {
      const std::string& path = flat.paths[flat.pathIds[position]];
      if (layerPath != path) layerPath = path;
      Rule(flat.rules[position], flat.layers[position], nullptr);
    }
    layerPath.clear();
  }
};

std::vector<CssStyleSheet*> SheetsOfTreeUncached(dom::Node* root, Quanta::Context* ctx);

// The style sheets of a tree, kept until something changes: every element asks for them (what is kept is shared, not copied for each).
std::shared_ptr<const std::vector<CssStyleSheet*>> SheetsOfTreeShared(dom::Node* root, Quanta::Context* ctx = nullptr) {
  struct Kept {
    uint64_t version = 0, owners = 0, structure = 0;
    std::shared_ptr<const std::vector<CssStyleSheet*>> sheets;
  };
  static std::unordered_map<dom::Node*, Kept> cache;
  const uint64_t owners = dom::SheetOwnersVersion();
  const uint64_t version = owners * 1000003 + g_styleVersion;  // (the elements that have a sheet, and the rules and the adopted ones: not any change of the tree)
  auto found = cache.find(root);
  if (found != cache.end() && found->second.version == version) return found->second.sheets;
  // Which elements have a sheet, and in what order, is a matter of the tree and of who has one: rules that came do not change it, and the tree is not walked again for them. (A page
  // that styles itself in pieces walked its whole document twice for each piece.) The adopted sheets are an array that can be another at any change of the styles.
  const uint64_t structure = dom::StructureVersion();
  const bool adopted = root->IsDocument() ? static_cast<dom::Document*>(root)->adoptedStyleSheets != nullptr : root->IsFragment() && static_cast<dom::DocumentFragment*>(root)->adoptedStyleSheets != nullptr;
  if (!adopted && found != cache.end() && found->second.owners == owners && found->second.structure == structure) {
    found->second.version = version;
    return found->second.sheets;
  }
  auto sheets = std::make_shared<const std::vector<CssStyleSheet*>>(SheetsOfTreeUncached(root, ctx));
  if (cache.size() > 4096) cache.clear();  // (a list of pointers for each tree: a page of components has hundreds)
  cache[root] = {version, owners, structure, sheets};
  return sheets;
}

std::vector<CssStyleSheet*> SheetsOfTree(dom::Node* root, Quanta::Context* ctx = nullptr) { return *SheetsOfTreeShared(root, ctx); }

std::vector<CssStyleSheet*> SheetsOfTreeUncached(dom::Node* root, Quanta::Context* ctx) {
  std::vector<CssStyleSheet*> sheets;
  for (dom::Node* node = root; node; node = node->NextInTree(root)) {
    dom::Element* element = dom::AsElement(node);
    if (element && element->X().styleSheet) sheets.push_back(static_cast<CssStyleSheet*>(element->X().styleSheet));
  }
  // Then the ones adopted, in the order they are in the array.
  Quanta::Object* adopted = root->IsDocument() ? static_cast<dom::Document*>(root)->adoptedStyleSheets : root->IsFragment() ? static_cast<dom::DocumentFragment*>(root)->adoptedStyleSheets : nullptr;
  if (adopted && ctx) {
    const uint32_t length = Quanta::Embed::ToUint32(*ctx, Quanta::Embed::Get(*ctx, Quanta::Embed::FromObject(adopted), "length"));
    for (uint32_t i = 0; i < length; ++i) {
      if (CssStyleSheet* sheet = Quanta::DOMObject::Cast<CssStyleSheet>(Quanta::Embed::Get(*ctx, Quanta::Embed::FromObject(adopted), std::to_string(i)))) sheets.push_back(sheet);
    }
  }
  return sheets;
}

dom::Element* FlatParent(dom::Element* element) {
  if (dom::AssignedSlotOf(element)) return dom::AssignedSlotOf(element);
  dom::Node* parent = dom::ParentOf(element);
  if (!parent) return nullptr;
  if (dom::Element* e = dom::AsElement(parent)) return e;
  if (parent->IsFragment() && static_cast<dom::DocumentFragment*>(parent)->isShadowRoot) return static_cast<dom::DocumentFragment*>(parent)->host;
  return nullptr;
}


namespace {

// The selector split at a ::part() or ::slotted() that ends it: the part before, as a selector, and the pseudo-element's argument.
bool SplitPseudoTail(const ComplexSelector& selector, const char* which, ComplexSelector& head, std::string& argument) {
  if (selector.compounds.empty()) return false;
  const CompoundSelector& last = selector.compounds.back();
  if (last.simples.empty()) return false;
  const SimpleSelector& tail = last.simples.back();
  if (tail.kind != SimpleSelector::Kind::PseudoElement || tail.name != which) return false;
  head = selector;
  head.compounds.back().simples.pop_back();
  if (head.compounds.back().simples.empty()) {
    SimpleSelector universal;
    universal.kind = SimpleSelector::Kind::Universal;
    head.compounds.back().simples.push_back(universal);
  }
  argument = tail.value;
  return true;
}

const SelectorList* ParsedArgument(const std::string& text) {
  static std::map<std::string, std::optional<SelectorList>> cache;
  auto found = cache.find(text);
  if (found == cache.end()) found = cache.emplace(text, ParseSelectorList(text)).first;
  return found->second ? &*found->second : nullptr;
}

std::vector<std::string> SplitWords(const std::string& text) {
  std::vector<std::string> out;
  std::string word;
  for (char c : text) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
      if (!word.empty()) out.push_back(word);
      word.clear();
    } else {
      word += c;
    }
  }
  if (!word.empty()) out.push_back(word);
  return out;
}

void VerifyMatch(const ComplexSelector& selector, const dom::Element* element, const MatchContext& context, bool expected) {
  // (Compiled each time: a selector kept by its address would be another's once it is gone.)
  static long checked = 0, differ = 0;
  ++checked;
  if (style::CompiledSelector(selector).Matches(element, context) != expected && ++differ <= 40) std::fprintf(stderr, "STYLEVERIFY match <%s> \"%s\": the old engine says %d\n", element->localName.c_str(), SerializeComplexSelector(selector).c_str(), expected);
  if (checked % 100000 == 0) std::fprintf(stderr, "STYLEVERIFY matches checked %ld, differ %ld\n", checked, differ);
}

}  // namespace

bool Gatherer::Matches(const ComplexSelector& selector, Specificity& extra) {
  if (mode == Mode::Own) {
    const bool matched = MatchesComplex(selector, element, matchContext);
    // (The compare mode of the new style engine: its matcher is asked the same, and told of when it answers otherwise.)
    static const bool verify = std::getenv("SOLAR_STYLE_VERIFY") != nullptr;
    if (verify) VerifyMatch(selector, element, matchContext, matched);
    return matched;
  }
  ComplexSelector head;
  std::string argument;
  if (mode == Mode::Slotted) {
    if (!SplitPseudoTail(selector, "slotted", head, argument)) return false;
    const SelectorList* list = ParsedArgument(argument);
    if (!list) return false;
    // The slot is what the rest of the selector is about; the argument is about the slotted element.
    if (!MatchesComplex(head, slot, matchContext)) return false;
    MatchContext inElement;
    for (const ComplexSelector& s : *list) {
      if (s.compounds.size() == 1 && MatchesComplex(s, element, inElement)) {
        extra = SpecificityOf(s);
        return true;
      }
    }
    return false;
  }
  if (!SplitPseudoTail(selector, "part", head, argument)) return false;
  for (const std::string& name : SplitWords(argument)) {
    if (std::find(partNames.begin(), partNames.end(), name) == partNames.end()) return false;
  }
  return MatchesComplex(head, partHost, matchContext);
}

// ---- The resolver ----

// What was worked out for an element; elements that are styled the same way and inherit from the same share it.
struct StringKeyHash {
  using is_transparent = void;
  size_t operator()(std::string_view text) const { return std::hash<std::string_view>()(text); }
};

// What was worked out for a style, by property: the values one after the other in the order they were made, and a small open-addressing table of their places by the number of the
// property (its place in the list of properties). A page has a thousand styles and each answers a hundred and fifty properties; a node of a hash table per answer was 13 MB of the
// 77 of Wikipedia, and its allocation and release a tenth of the time of making a style again.
// The computed values of one element that have been worked out, by property. A full style has two hundred of them and a page has thousands of elements: each was a std::string in a vector
// that grew by doubling (so room for 256 at the hundred and twenty-ninth: eight kilobytes), and a table to find them by; now the texts are in one string and what finds one is a short
// record of where, sorted by the property's number: about a third of what it was (YouTube's page had five thousand of the eight-kilobyte blocks alone).
class ComputedMap {
 public:
  bool empty() const { return entries_.empty(); }
  // The value kept for the property: a view into the map, good until the map is written again.
  std::optional<std::string_view> Find(std::string_view name) const {
    if (entries_.empty()) return std::nullopt;
    const uint32_t key = Number(name);
    if (key == kNone) return std::nullopt;
    return FindNumber(static_cast<uint16_t>(key));
  }
  // The same by the number of the property (its place in the list of them), for one that has been looked up already.
  std::optional<std::string_view> FindNumber(uint16_t key) const {
    if (entries_.empty()) return std::nullopt;
    const auto at = Lower(key);
    if (at == entries_.end() || at->key != key) return std::nullopt;
    return std::string_view(arena_).substr(at->offset, at->length);
  }
  void Set(std::string_view name, std::string_view value) {
    const uint32_t number = Number(name);
    if (number == kNone) return;
    SetNumber(static_cast<uint16_t>(number), value);
  }
  void SetNumber(uint16_t key, std::string_view value) {
    const auto at = Lower(key);
    if (at != entries_.end() && at->key == key) {
      Entry& entry = entries_[static_cast<size_t>(at - entries_.begin())];
      if (value.size() <= entry.length) {  // (written again with the same or less: where it is)
        arena_.replace(entry.offset, value.size(), value);
        entry.length = static_cast<uint32_t>(value.size());
        return;
      }
      entry.offset = static_cast<uint32_t>(arena_.size());
      entry.length = static_cast<uint32_t>(value.size());
      Room(value.size());
      arena_.append(value);
      return;
    }
    const size_t place = static_cast<size_t>(at - entries_.begin());
    // (Room is made a little at a time: a doubling vector holds as much again as it uses, for each of thousands of these.)
    if (entries_.size() == entries_.capacity()) entries_.reserve(entries_.capacity() + 32);
    Room(value.size());
    const Entry entry{static_cast<uint32_t>(arena_.size()), static_cast<uint32_t>(value.size()), key};
    arena_.append(value);
    entries_.insert(entries_.begin() + static_cast<std::ptrdiff_t>(place), entry);
  }

 private:
  struct Entry {
    uint32_t offset = 0, length = 0;
    uint16_t key = 0;  // the number of the property
  };
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  std::vector<Entry>::const_iterator Lower(uint16_t key) const {
    return std::lower_bound(entries_.begin(), entries_.end(), key, [](const Entry& e, uint16_t k) { return e.key < k; });
  }
  void Room(size_t more) {
    if (arena_.size() + more > arena_.capacity()) arena_.reserve(arena_.size() + more + std::max<size_t>(128, arena_.capacity() / 4));
  }
  // The number of a property. A name that is not a property's (an alias, a custom property) has none, and is not kept here. The names are the list's, not copies.
  struct Named {
    std::string_view name;
    uint16_t number = 0;  // 1 + the number; 0: free
  };
  static size_t Hash(std::string_view text) {
    if (text.empty()) return 0;
    return (text.size() * 131 + static_cast<unsigned char>(text[0]) * 31 + static_cast<unsigned char>(text[text.size() - 1]) * 17 + static_cast<unsigned char>(text[text.size() / 2]) * 7 +
            static_cast<unsigned char>(text[text.size() > 3 ? 3 : 1])) * 2654435761u >> 9;
  }
  static uint32_t Number(std::string_view name) {
    static const std::vector<Named> table = [] {
      std::vector<Named> t(8192);
      for (size_t i = 0; i < kPropertyDefinitionCount; ++i) {
        const std::string_view text = kPropertyDefinitions[i].name;
        size_t at = Hash(text) & 8191;
        while (t[at].number) at = (at + 1) & 8191;
        t[at] = Named{text, static_cast<uint16_t>(i + 1)};
      }
      return t;
    }();
    for (size_t at = Hash(name) & 8191; table[at].number; at = (at + 1) & 8191) {
      if (table[at].name == name) return table[at].number - 1u;
    }
    return kNone;
  }
  std::vector<Entry> entries_;  // by the number of the property
  std::string arena_;           // the values, one after the other
};

struct Memo {
  bool shared = false;  // more than one element has it (what was worked out for the same cascade): an element whose cascade is another does not keep it
  ComputedMap computed;
  std::unordered_map<std::string, std::optional<std::string>> custom;
};

struct ElementStyle {
  uint64_t version = 0;
  Cascade cascade;
  std::shared_ptr<Memo> memo = std::make_shared<Memo>();
  std::set<std::string> resolving;
  std::vector<const PropertyDefinition*> resolvingProps;  // the properties being worked out (a cycle through them is none of the values)
  std::vector<std::vector<DeclarationEntry>> storage;  // the style attribute's declarations
  bool built = false;
  HasUse has;               // what the :has() looked at for it were: what is under it, and beside it, is what its style was made from, too
  bool hasLogical = false;  // a logical property is declared for the element
  // The custom properties its values use with var(), worked out when asked (see UsedVarIds).
  mutable bool varIdsKnown = false;
  mutable std::vector<uint32_t> varIds;
};

// What the selectors of the document and of the user agent look at of an element (see ShareFromSibling).
struct ShareFeatures {
  bool nth = false;
  bool language = false;
  std::unordered_set<std::string> attributes;
  // The elements that a selector asks the place of by number (:nth-child) or the siblings before them (+, ~) of can be styled differently from their siblings that look the
  // same: the keys (id, class, type) of what such selectors end in. Where a selector like that has none, none is shared.
  std::unordered_set<uint64_t> positionKeys;
  std::vector<ComplexSelector> positionSelectors;  // the ones that have no key: what they match is looked at
  bool positionAny = false;
  // The same for everything that asks of the tree around an element, not only by number: first, last, only, empty, the siblings before it, :has(). An element no such selector can
  // be for is styled the same when a child is put in or taken out beside it (a parent of two thousand children is not styled again two thousand times for each one).
  std::unordered_set<uint64_t> structureKeys;
  std::vector<ComplexSelector> structureSelectors;
  // Where what asks has no key of its own (".card :first-child", ".stack > * + *"): the keys of its parent, or of an element above it, that the selector asks for.
  std::unordered_set<uint64_t> structureParentKeys;
  std::unordered_set<uint64_t> structureAncestorKeys;
  bool structureAny = false;
  // The elements whose place among their siblings (or being empty) a selector asks where they are above its subject (".a:first-child span", ".a ~ .b span"): only for
  // those does a change of the siblings change what the rules for the elements under them are.
  std::unordered_set<uint64_t> aboveKeys;
  std::vector<ComplexSelector> aboveSelectors;
  bool aboveAny = false;
};
ShareFeatures g_shareFeatures;

// Whether a selector of the document or of the user agent that asks of the tree around an element can be for it.
bool ElementAsksStructure(const dom::Element* element) {
  if (g_shareFeatures.structureAny) return true;
  const ElementKeys own(element);
  if (!own.usable) return true;
  for (uint64_t key : own.keys) {
    if (g_shareFeatures.structureKeys.count(key)) return true;
  }
  if (!g_shareFeatures.structureSelectors.empty()) {
    MatchContext context;
    for (const ComplexSelector& selector : g_shareFeatures.structureSelectors) {
      if (MatchesComplex(selector, element, context)) return true;
    }
  }
  if (!g_shareFeatures.structureParentKeys.empty() || !g_shareFeatures.structureAncestorKeys.empty()) {
    bool parent = true;
    for (const dom::Node* n = dom::ParentOf(element); n && n->IsElement(); n = dom::ParentOf(n), parent = false) {
      const ElementKeys above(static_cast<const dom::Element*>(n));
      if (!above.usable) return true;
      for (uint64_t key : above.keys) {
        if (g_shareFeatures.structureAncestorKeys.count(key) || (parent && g_shareFeatures.structureParentKeys.count(key))) return true;
      }
      if (g_shareFeatures.structureAncestorKeys.empty()) break;
    }
  }
  return false;
}

bool ElementAsksPlaceAbove(const dom::Element* element) {
  if (g_shareFeatures.aboveAny) return true;
  const ElementKeys own(element);
  if (!own.usable) return true;
  for (uint64_t key : own.keys) {
    if (g_shareFeatures.aboveKeys.count(key)) return true;
  }
  MatchContext context;
  for (const ComplexSelector& selector : g_shareFeatures.aboveSelectors) {
    if (MatchesComplex(selector, element, context)) return true;
  }
  return false;
}

// The styles of an element: the plain one, and those of its pseudo-elements and of the variants (animations suppressed, the starting style).
struct StyleEntry {
  ElementStyle plain;
  std::map<std::string, ElementStyle> others;
  // What the styles were made from: they are kept while it is the same (see Validate).
  uint64_t serial = 0;
  uint64_t epoch = 0;    // a number for each time the styles are made anew: the elements below compare with it (what they have worked out from it)
  uint64_t cascadeEpoch = 0;  // the same for what the rules that apply to the elements below can be told by of this one: its attributes, its place, its states
  uint64_t parentCascadeEpoch = 0;
  uint64_t checked = 0;  // the version of the tree it was last seen to be good at
  bool shadowed = false;  // it was made when the element was in a shadow tree, a host or assigned to a slot
  const dom::Node* parent = nullptr;
  uint64_t parentEpoch = 0;
  // The same as the epoch, and a new number too when only the custom properties of the style changed (what is made of it by the elements below that use none, with var(), is as it was).
  uint64_t customEpoch = 0, parentCustomEpoch = 0;
  // The custom properties it declares (by number) and a hash of the value of each, as they were when its style was made: when one is another, a custom property changed (see NoteCustomDeclarations).
  uint64_t snapSerial = 0;
  std::vector<std::pair<uint32_t, uint64_t>> snap;
  uint64_t varSeen = 0;  // the count of changes of custom properties (VarState::clock) it was last made or looked at for
  // What the elements under are told by of the style: the epoch, except that it stays when what changed is none of what they have from it (a property that is not inherited).
  uint64_t inheritEpoch = 0;
  uint32_t animInherit = 0;
  uint32_t attr = 0, anim = 0, children = 0, parentChildren = 0, parentChildAttr = 0, state = 0;
  uint64_t treeVersion = 0;  // of the tree when the styles were begun
  uint32_t subtree = 0, parentSubtree = 0;
  bool dirty = false;  // rules were added that may be for the element: its styles are made again, and kept as they are when the same declarations win
  // A container query was asked of the element (or a container unit worked out for it) when its style was made, with the sizes the containers had at g_containerEpoch: the style is good only
  // while they have not changed since. The elements that never asked are not touched by a change of sizes.
  bool usesContainer = false;
  uint64_t containerEpoch = 0;
  // A number that changes when what the boxes of what is under the element are made from changes (see StructureDiffers), and the one of the element above it the last time.
  uint64_t structEpoch = 0, parentStructEpoch = 0;
};

std::unordered_map<dom::Element*, StyleEntry>& Cache() {
  static std::unordered_map<dom::Element*, StyleEntry> cache;
  return cache;
}

// The element's entry, made when there is none. (Entries leave the table only when it is emptied, which makes a new generation, and when their element is gone.)
StyleEntry& EntryOf(dom::Element* element) {
  if (element->extras && element->extras->styleEntry && element->extras->styleEntryGeneration == g_cacheGeneration) return *static_cast<StyleEntry*>(element->extras->styleEntry);
  StyleEntry& entry = Cache()[element];
  dom::Element::Extras& extras = element->MakeX();
  extras.styleEntry = &entry;
  extras.styleEntryGeneration = g_cacheGeneration;
  return entry;
}

void NoteUsesContainer(const dom::Element* element, bool evaluated) {
  StyleEntry& entry = EntryOf(const_cast<dom::Element*>(element));
  entry.usesContainer = true;
  entry.containerEpoch = evaluated ? g_containerEpoch : 0;  // (not evaluated at all: stale at once)
}

struct DocumentState {
  uint64_t checkedAt = 0;
  uint64_t signature = 0;
  std::vector<const CssStyleSheet*> sheets;  // the sheets that counted when the styles were last looked at, in order
  std::vector<char> disabled;                // and whether each was off
};
std::unordered_map<const dom::Document*, DocumentState>& DocumentStates() {
  static std::unordered_map<const dom::Document*, DocumentState> states;
  return states;
}

void ClearShared();
void Share(dom::Element* element, ElementStyle& style, const std::string& pseudo);
void DropSharedBuckets();

// A number for the sheets of a document that count and the environment its media queries are of: the styles kept are good while it is the same.
uint64_t DocumentSignature(dom::Document* document) {
  uint64_t h = 1469598103934665603ull;
  const auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
  const MediaEnvironment e = EnvironmentFor(document);
  mix(static_cast<uint64_t>(e.width * 8));
  mix(static_cast<uint64_t>(e.height * 8));
  mix(static_cast<uint64_t>(e.resolution * 100));
  mix(std::hash<std::string>()(e.colorScheme));
  mix(std::hash<std::string>()(e.type));
  mix(document->hasPreferredSheetSet ? std::hash<std::string>()(document->preferredSheetSet) : 7);
  const size_t hash = document->url.find('#');  // (:target)
  mix(hash == std::string::npos ? 3 : std::hash<std::string>()(document->url.substr(hash)));
  return h | 1;
}

uint64_t g_styleEpoch = 0;

// The styles made of an element are good while what they were made from is the same: the sheets, the element and its attributes, the styles of the elements
// above it, and (when a rule looks at them) its children and its siblings. A document with rules that look at more than that has nothing kept across changes.
void Build(dom::Element* element, ElementStyle& style, const std::string& pseudo);

// Whether two declarations say the same (the style attribute of an element is parsed into declarations of its own each time its style is made: they are not the same objects, and are the same declarations).
bool SameDeclaration(const DeclarationEntry* a, const DeclarationEntry* b) {
  if (a == b) return true;
  if (!a || !b) return false;
  return a->important == b->important && a->name == b->name && a->value == b->value && a->pendingShorthand == b->pendingShorthand && a->pendingText == b->pendingText && a->base == b->base;
}

bool SameWinners(const Winner& a, const Winner& b) {
  if (!SameDeclaration(a.entry, b.entry) || a.origin != b.origin || a.layer != b.layer || a.context != b.context || a.rest.size() != b.rest.size()) return false;
  for (size_t i = 0; i < a.rest.size(); ++i) {
    if (!SameWinners(a.rest[i], b.rest[i])) return false;
  }
  return true;
}

// Whether two cascades have the same declaration winning for every property: what comes of them is the same.
bool SameCascade(const ElementStyle& a, const ElementStyle& b) {
  if (a.cascade.size() != b.cascade.size() || a.hasLogical != b.hasLogical) {
    return false;
  }
  auto x = a.cascade.begin();
  auto y = b.cascade.begin();
  for (; x != a.cascade.end(); ++x, ++y) {
    if (x->first != y->first || !SameWinners(x->second, y->second)) {
      return false;
    }
  }
  return true;
}


// ---- Which custom properties changed ----
// A custom property that changes (one element's declaration of it is another) tells the elements that use that name, and the names that are made from it, that their styles are not as they were:
// the others (nearly all) keep what was worked out, where each change of a custom property of an element above used to make again every style that has a var() in it.
struct VarState {
  std::unordered_map<std::string, uint32_t> ids;
  std::vector<uint64_t> changed;           // by number: the clock when a declaration of the name was last another
  std::vector<std::vector<uint32_t>> deps;  // by number: the names the declarations of it use (a custom property made from others)
  std::vector<uint64_t> reachAt, reachValue;  // by number: the answer of Reach, and the (clock, depsVersion) it was for
  uint64_t clock = 1, depsVersion = 1;
};
VarState g_var;

uint32_t VarId(std::string_view name) {
  auto found = g_var.ids.find(std::string(name));
  if (found != g_var.ids.end()) return found->second;
  const uint32_t id = static_cast<uint32_t>(g_var.changed.size());
  g_var.ids.emplace(std::string(name), id);
  g_var.changed.push_back(0);
  g_var.deps.emplace_back();
  g_var.reachAt.push_back(0);
  g_var.reachValue.push_back(0);
  return id;
}

// The custom properties named by var() in a text (also in the fallback of one).
void VarNamesIn(std::string_view text, std::vector<uint32_t>& out) {
  size_t at = 0;
  while ((at = text.find("var(", at)) != std::string_view::npos) {
    at += 4;
    while (at < text.size() && (text[at] == ' ' || text[at] == '\t' || text[at] == '\n')) ++at;
    size_t end = at;
    while (end < text.size() && text[end] != ',' && text[end] != ')' && text[end] != ' ' && text[end] != '\t' && text[end] != '\n') ++end;
    if (end > at + 1 && text[at] == '-' && text[at + 1] == '-') {
      const uint32_t id = VarId(text.substr(at, end - at));
      if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
    }
    at = end;
  }
}

// When the name, or one it is made from, last changed.
uint64_t VarReach(uint32_t id) {
  const uint64_t stamp = g_var.clock * 1000003 + g_var.depsVersion;
  if (g_var.reachAt[id] == stamp) return g_var.reachValue[id];
  uint64_t reach = 0;
  std::vector<uint32_t> stack{id}, seen{id};
  while (!stack.empty()) {
    const uint32_t at = stack.back();
    stack.pop_back();
    reach = std::max(reach, g_var.changed[at]);
    for (uint32_t next : g_var.deps[at]) {
      if (std::find(seen.begin(), seen.end(), next) != seen.end()) continue;
      seen.push_back(next);
      stack.push_back(next);
    }
  }
  g_var.reachAt[id] = stamp;
  g_var.reachValue[id] = reach;
  return reach;
}

const std::vector<uint32_t>& UsedVarIds(const ElementStyle& style) {
  if (style.varIdsKnown) return style.varIds;
  style.varIdsKnown = true;
  for (const auto& [name, winner] : style.cascade) {
    if (!winner.entry) continue;
    VarNamesIn(winner.entry->value, style.varIds);
    if (!winner.entry->pendingText.empty()) VarNamesIn(winner.entry->pendingText.str(), style.varIds);
  }
  return style.varIds;
}

// Whether what a style says is made from a custom property that changed after `seen`.
bool UsesChangedVar(const ElementStyle& style, uint64_t seen) {
  for (uint32_t id : UsedVarIds(style)) {
    if (VarReach(id) > seen) return true;
  }
  return false;
}

// The custom properties a style declares, compared with what the element declared when its style was made before: the ones that are other are what changed.
void NoteCustomDeclarations(dom::Element* element, const ElementStyle& style, StyleEntry& entry) {
  std::vector<std::pair<uint32_t, uint64_t>> now;
  for (const auto& [name, winner] : style.cascade) {
    if (name.size() < 3 || name[0] != '-' || name[1] != '-' || !winner.entry) continue;
    const uint32_t id = VarId(name);
    now.push_back({id, std::hash<std::string>{}(winner.entry->value)});
    if (winner.entry->value.find("var(") != std::string::npos) {
      std::vector<uint32_t> used;
      VarNamesIn(winner.entry->value, used);
      std::vector<uint32_t>& have = g_var.deps[id];
      for (uint32_t u : used) {
        if (std::find(have.begin(), have.end(), u) == have.end()) {
          have.push_back(u);
          ++g_var.depsVersion;
        }
      }
    }
  }
  std::sort(now.begin(), now.end());
  if (entry.snapSerial == element->serial) {
    size_t i = 0, j = 0;
    while (i < entry.snap.size() || j < now.size()) {
      if (j == now.size() || (i < entry.snap.size() && entry.snap[i].first < now[j].first)) {
        g_var.changed[entry.snap[i].first] = ++g_var.clock;
        ++i;
      } else if (i == entry.snap.size() || now[j].first < entry.snap[i].first) {
        g_var.changed[now[j].first] = ++g_var.clock;
        ++j;
      } else {
        if (entry.snap[i].second != now[j].second) g_var.changed[now[j].first] = ++g_var.clock;
        ++i;
        ++j;
      }
    }
  }
  entry.snap = std::move(now);
  entry.snapSerial = element->serial;
}

// Whether a style says something with a var() in it (what it is worked out to depends on custom properties).
bool UsesVar(const ElementStyle& style) {
  for (const auto& [name, winner] : style.cascade) {
    if (winner.entry && (winner.entry->value.find("var(") != std::string::npos || !winner.entry->pendingShorthand.empty())) return true;
  }
  return false;
}

// Whether a style says something with an attr() in it (what it is worked out to depends on an attribute of the element).
bool UsesAttr(const ElementStyle& style) {
  for (const auto& [name, winner] : style.cascade) {
    if (winner.entry && (winner.entry->value.find("attr(") != std::string::npos || winner.entry->pendingText.find("attr(") != std::string::npos)) return true;
  }
  return false;
}

// The same winners but for the custom properties (the declarations of --x are not looked at).
bool SameCascadeButCustom(const ElementStyle& a, const ElementStyle& b) {
  if (a.hasLogical != b.hasLogical) return false;
  auto x = a.cascade.begin();
  auto y = b.cascade.begin();
  const auto custom = [](std::string_view name) { return name.size() > 1 && name[0] == '-' && name[1] == '-'; };
  for (;;) {
    while (x != a.cascade.end() && custom(x->first)) ++x;
    while (y != b.cascade.end() && custom(y->first)) ++y;
    if (x == a.cascade.end() || y == b.cascade.end()) return x == a.cascade.end() && y == b.cascade.end();
    if (x->first != y->first || !SameWinners(x->second, y->second)) return false;
    ++x;
    ++y;
  }
}


// ---- Which attribute changes of an element reach the elements under it ----
// The class, id and attribute names that a selector asks of an element that is not its subject (the ones before a combinator, and what is inside :is(), :not() and the like of
// those), and for each the keys of the subjects of the rules that ask: a class that is in none of them cannot make another style for what is under an element that gets or
// loses it, only for the element itself; one that is in some can, for the elements that those subjects are for.
struct SubjectKeys {
  std::unordered_set<uint64_t> keys;
  bool any = false;  // a subject that has no key to tell it by: every element under is looked at
};
struct AncestorKeys {
  std::unordered_map<uint64_t, SubjectKeys> subjects;
  bool everything = false;  // something is in the rules that is not told by names (a scope, a shadow host): every change counts
  bool Has(uint64_t key) const { return subjects.count(key) > 0; }
};

struct SubjectInfo {
  bool known = false;
  std::vector<uint64_t> keys;
};

void AddAllKeys(const SelectorList& list, AncestorKeys& out);

void NoteKey(AncestorKeys& out, uint64_t key, const SubjectInfo* subject) {
  SubjectKeys& entry = out.subjects[key];
  if (!subject || !subject->known) entry.any = true;
  else entry.keys.insert(subject->keys.begin(), subject->keys.end());
}

void AddCompoundKeys(const CompoundSelector& compound, AncestorKeys& out, const SubjectInfo* subject) {
  for (const SimpleSelector& simple : compound.simples) {
    switch (simple.kind) {
      case SimpleSelector::Kind::Class: NoteKey(out, KeyHash(2, simple.name, false), subject); break;
      case SimpleSelector::Kind::Id: NoteKey(out, KeyHash(1, simple.name, false), subject); break;
      case SimpleSelector::Kind::Attribute: NoteKey(out, KeyHash(5, simple.name, true), subject); break;
      case SimpleSelector::Kind::Host: out.everything = true; break;
      default: break;
    }
    if (simple.list) AddAllKeys(*simple.list, out);
  }
}

void AddAllKeys(const SelectorList& list, AncestorKeys& out) {
  for (const ComplexSelector& complex : list) {
    for (const CompoundSelector& compound : complex.compounds) AddCompoundKeys(compound, out, nullptr);
  }
}

void CollectAncestorKeys(const SelectorList& list, AncestorKeys& out) {
  for (const ComplexSelector& complex : list) {
    if (complex.compounds.empty()) continue;
    // What the elements these are asked of are told by: the keys of the subject, when it has some (a pseudo-element is another style of the element: it has none here).
    SubjectInfo subject;
    {
      // (The keys of the element a pseudo-element is of: it is made again with the element.)
      ComplexSelector stripped = complex;
      auto& simples = stripped.compounds.back().simples;
      simples.erase(std::remove_if(simples.begin(), simples.end(), [](const SimpleSelector& x) { return x.kind == SimpleSelector::Kind::PseudoElement; }), simples.end());
      subject.known = !simples.empty() && KeysOfComplex(stripped, subject.keys, 0);
      for (const SimpleSelector& simple : simples) {
        if (simple.kind == SimpleSelector::Kind::Nesting) subject.known = false;
      }
    }
    for (size_t i = 0; i + 1 < complex.compounds.size(); ++i) AddCompoundKeys(complex.compounds[i], out, &subject);
    for (const SimpleSelector& simple : complex.compounds.back().simples) {
      if (simple.kind == SimpleSelector::Kind::Host) out.everything = true;
      if (!simple.list) continue;
      if (simple.kind == SimpleSelector::Kind::Has) continue;  // (what is under the subject: told by the :has() of it)
      if (simple.kind == SimpleSelector::Kind::Not || simple.kind == SimpleSelector::Kind::Is || simple.kind == SimpleSelector::Kind::Where) {
        // (What is asked inside is of the same element, from further up: any element may be the one.)
        for (const ComplexSelector& inner : *simple.list) {
          for (size_t i = 0; i + 1 < inner.compounds.size(); ++i) AddCompoundKeys(inner.compounds[i], out, nullptr);
          if (!inner.compounds.empty()) {
            for (const SimpleSelector& s2 : inner.compounds.back().simples) if (s2.list && s2.kind != SimpleSelector::Kind::Has) AddAllKeys(*s2.list, out);
          }
        }
      } else {
        AddAllKeys(*simple.list, out);  // (a nested & is the rule around it; :nth-child(of S) counts what S says of the siblings)
      }
    }
  }
}

void CollectRuleKeys(const std::vector<CssRule*>& rules, AncestorKeys& out, int depth) {
  if (depth > 12) {
    out.everything = true;
    return;
  }
  for (const CssRule* rule : rules) {
    switch (rule->kind) {
      case RuleKind::Style:
        if (rule->selectors) {
          CollectAncestorKeys(*rule->selectors, out);
          if (!rule->rules.empty()) AddAllKeys(*rule->selectors, out);  // (what is nested in it is under what it is for)
        }
        CollectRuleKeys(rule->rules, out, depth + 1);
        break;
      case RuleKind::Media: case RuleKind::Supports: case RuleKind::Container: case RuleKind::LayerBlock: case RuleKind::StartingStyle:
        CollectRuleKeys(rule->rules, out, depth + 1);
        break;
      case RuleKind::Scope: out.everything = true; break;
      case RuleKind::Import:
        if (rule->importedSheet()) CollectRuleKeys(rule->importedSheet()->rules, out, depth + 1);
        break;
      default: break;
    }
  }
}

uint64_t SheetsSignature(const std::vector<CssStyleSheet*>& sheets);

void MergeKeys(AncestorKeys& into, const AncestorKeys& from) {
  into.everything = into.everything || from.everything;
  for (const auto& [key, subject] : from.subjects) {
    SubjectKeys& entry = into.subjects[key];
    entry.any = entry.any || subject.any;
    entry.keys.insert(subject.keys.begin(), subject.keys.end());
  }
}

// The keys of the rules of the document's sheets and of the user agent's, kept while the rules are the same.
const AncestorKeys& AncestorKeysOf(dom::Document* document) {
  static const AncestorKeys ua = [] {
    AncestorKeys keys;
    for (const UserAgentRule& rule : UserAgentRules()) CollectAncestorKeys(rule.selectors, keys);
    return keys;
  }();
  static AncestorKeys all;
  static const dom::Document* forDocument = nullptr;
  static uint64_t forVersion = 0;
  const std::shared_ptr<const std::vector<CssStyleSheet*>> sheets = SheetsOfTreeShared(document, document->context);
  const uint64_t version = (static_cast<uint64_t>(g_authorVersion) * 1000003 + g_styleVersion) * 1000003 + SheetsSignature(*sheets);
  if (forDocument != document || forVersion != version) {
    all = AncestorKeys();
    MergeKeys(all, ua);
    for (const CssStyleSheet* sheet : *sheets) {
      if (!sheet->disabled) CollectRuleKeys(sheet->rules, all, 0);
    }
    forDocument = document;
    forVersion = version;
  }
  return all;
}

std::vector<std::string_view> ClassTokens(std::string_view text) {
  std::vector<std::string_view> out;
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r' || text[i] == '\f')) ++i;
    size_t j = i;
    while (j < text.size() && !(text[j] == ' ' || text[j] == '\t' || text[j] == '\n' || text[j] == '\r' || text[j] == '\f')) ++j;
    if (j > i) out.push_back(text.substr(i, j - i));
    i = j;
  }
  return out;
}

enum class AttrEffect { Stays, Reaches, Unknown };

bool KeyDebug() {
  static const bool on = std::getenv("SOLAR_KEY_DEBUG") != nullptr;
  return on;
}

// What the changes of the attributes of the element from one count to another (see Element::attrLog) do to the elements under it: nothing (the classes that came and went, the
// id, the data and aria attributes, none of them asked of an element above by any rule), something that is for the elements `subjects` are the keys of, or not known.
// An attribute that nothing but a selector (or attr()) reads for style: data-*, aria-*, the ones of the page's own on an HTML element (a name with a hyphen is no presentational
// hint and no state), and a few more. The others tell a language, a direction, a table's lines, whether something is disabled: what is under an element reads them.
bool ToldBySelectorsAlone(const dom::Element* element, const std::string& name) {
  if (name.rfind("data-", 0) == 0 || name.rfind("aria-", 0) == 0) return true;
  if (!element->IsHtml()) return false;
  if (name == "title" || name == "role" || name == "tabindex") return true;
  return name.find('-') != std::string::npos && name != "http-equiv" && name != "accept-charset";
}

AttrEffect AttrChangesEffect(dom::Element* element, uint32_t from, uint32_t to, std::unordered_set<uint64_t>& subjects) {
  static const bool off = std::getenv("SOLAR_NO_KEYED_ATTRS") != nullptr;
  if (off || to <= from || to - from > 12) return AttrEffect::Unknown;
  dom::Document* document = element->nodeDocument;
  if (!document || document->mode == dom::Document::Mode::Quirks) return AttrEffect::Unknown;
  if (StyleReuseFor(document).shadows) return AttrEffect::Unknown;
  const AncestorKeys& set = AncestorKeysOf(document);
  if (set.everything) return AttrEffect::Unknown;
  uint32_t found = 0;
  bool reaches = false;
  const auto ask = [&](uint64_t key) {
    const auto at = set.subjects.find(key);
    if (at == set.subjects.end()) return true;
    if (at->second.any) return false;
    subjects.insert(at->second.keys.begin(), at->second.keys.end());
    reaches = true;
    return true;
  };
  for (const dom::Element::AttrChange& change : element->AttrLog()) {
    if (change.version <= from || change.version > to) continue;
    ++found;
    const std::string& name = change.name;
    if (name == "class") {
      if (!ask(KeyHash(5, "class", true))) return AttrEffect::Unknown;
      const std::vector<std::string_view> before = ClassTokens(change.oldValue), after = ClassTokens(change.newValue);
      for (const std::string_view token : before) {
        if (std::find(after.begin(), after.end(), token) == after.end() && !ask(KeyHash(2, token, false))) { if (KeyDebug()) std::fprintf(stderr, "  unkeyed subject for removed class %.*s\n", (int)token.size(), token.data()); return AttrEffect::Unknown; }
      }
      for (const std::string_view token : after) {
        if (std::find(before.begin(), before.end(), token) == before.end() && !ask(KeyHash(2, token, false))) { if (KeyDebug()) std::fprintf(stderr, "  unkeyed subject for added class %.*s\n", (int)token.size(), token.data()); return AttrEffect::Unknown; }
      }
    } else if (name == "id") {
      if (!ask(KeyHash(5, "id", true)) || !ask(KeyHash(1, change.oldValue, false)) || !ask(KeyHash(1, change.newValue, false))) return AttrEffect::Unknown;
    } else if (name == "style" || ToldBySelectorsAlone(element, name)) {
      if (!ask(KeyHash(5, name, true))) return AttrEffect::Unknown;
    } else {
      return AttrEffect::Unknown;  // (a language, a direction, a table's attributes, whether something is disabled: what is under an element reads them)
    }
  }
  if (found != to - from) return AttrEffect::Unknown;
  return reaches ? AttrEffect::Reaches : AttrEffect::Stays;
}

uint64_t g_vs[12] = {0};  // (for looking at what the styles are made again for)
size_t g_marked = 0;
// The elements under `element` that the subjects are for have their styles made again (they are kept where the same declarations win).
void MarkSubjectsDirty(dom::Element* element, const std::unordered_set<uint64_t>& subjects) {
  for (dom::Node* node = element->NextInTree(element); node; node = node->NextInTree(element)) {
    dom::Element* below = dom::AsElement(node);
    if (!below) continue;
    const auto at = Cache().find(below);
    if (at == Cache().end()) continue;
    bool touched = subjects.count(KeyHash(3, below->localName, true)) > 0;
    if (!touched) {
      if (const dom::Attr* id = below->FindAttribute("id")) touched = subjects.count(KeyHash(1, id->Value(), false)) > 0;
    }
    if (!touched) {
      for (const dom::Attr* attribute : below->AttributesInView()) {
        if (subjects.count(KeyHash(5, attribute->localName, true))) { touched = true; break; }
        if (attribute->localName == "class") {
          for (const std::string_view token : ClassTokens(attribute->Value())) {
            if (subjects.count(KeyHash(2, token, false))) { touched = true; break; }
          }
          if (touched) break;
        }
      }
    }
    if (touched) {
      at->second.dirty = true;
      ++g_marked;
      // (The boxes of what is above it, up to the element, are no good as they were: the style of this one is made again.)
      for (dom::Node* up = below; up && up != element; up = up->parentNode) {
        if (!up->IsElement()) continue;
        ++static_cast<dom::Element*>(up)->subtreeVersion;
        ++static_cast<dom::Element*>(up)->committedVersions.subtree;
        dom::MarkPending(up, dom::kPendingVersions);
      }
    }
  }
  if (KeyDebug()) std::fprintf(stderr, "  marked dirty %zu\n", g_marked), g_marked = 0;
}


// A property of an element that only the element is made differently by: the boxes of what is under it are made as they were when only these changed (what they are laid out in is
// asked of the box, which layout keys by what it is given: see the memos of LayoutBlockLevel). The others (display, position, float, writing mode, overflow, lists and counters,
// columns, content...) change how what is under it is made.
bool SelfOnlyProperty(std::string_view name) {
  static const char* exact[] = {"width", "height", "top", "right", "bottom", "left", "inset", "opacity", "transform", "translate", "rotate", "scale", "filter", "z-index", "cursor", "box-shadow",
                                "inline-size", "block-size"};
  for (const char* e : exact) if (name == e) return true;
  if (name.rfind("padding", 0) == 0 || name.rfind("margin", 0) == 0 || name.rfind("background", 0) == 0 || name.rfind("outline", 0) == 0 || name.rfind("inset", 0) == 0) return true;
  if (name.rfind("min-", 0) == 0 || name.rfind("max-", 0) == 0) return true;
  if (name.rfind("border", 0) == 0) return name != "border-collapse" && name != "border-spacing";
  return false;
}

// Whether the properties that make what is under an element differ between two cascades of it.
bool StructureDiffers(const ElementStyle& a, const ElementStyle& b) {
  for (const auto& [name, winner] : b.cascade) {
    if (SelfOnlyProperty(name)) continue;
    const auto at = a.cascade.find(name);
    if (at == a.cascade.end() || !SameWinners(at->second, winner)) return true;
  }
  for (const auto& [name, winner] : a.cascade) {
    if (!SelfOnlyProperty(name) && !b.cascade.count(name)) return true;
  }
  return false;
}

// Whether what changed between two cascades of an element is something the elements under it have from it: a property that is inherited, a custom property, one some rule gives
// inherit or unset (for the property of the element above), what container queries ask of a container.
bool InheritRelevantChange(const ElementStyle& before, const ElementStyle& after, bool coupled) {
  static const bool off = std::getenv("SOLAR_NO_INHERIT_EPOCH") != nullptr;
  // What container queries ask of a container is its facts (the properties below), its size (layout finds that, and has the styles that asked made again when it changes: see
  // NoteContainerSizesChanged), and for a style() query its whole style. Every change counted before, and a change of the padding of a block made every style under it again.
  if (off || (coupled && (g_styleContainerQueries || (AnyAnimationAffectsSizes() && g_sizingMatters)))) return true;
  if (coupled) {
    // An element that is a container (or was) has every change of its style count: what is under it asks of it, and its size is what its width, its padding and its display make.
    for (const ElementStyle* style : {&before, &after}) {
      const auto at = style->cascade.find("container-type");
      if (at != style->cascade.end() && at->second.entry && at->second.entry->value.find("normal") == std::string::npos && at->second.entry->value != "none") return true;
    }
  }
  const auto relevant = [&](std::string_view name, const Winner* winner) {
    if (name.size() > 1 && name[0] == '-' && name[1] == '-') return true;
    if (name == "all") return true;
    if (winner && winner->entry && !winner->entry->pendingShorthand.empty()) return true;
    const PropertyDefinition* definition = FindProperty(name);
    if (!definition || definition->inherited || IsShorthand(*definition)) return true;
    if (g_inheritKeywordProps.count(std::string(name))) return true;
    if (coupled && (name == "display" || name == "container-type" || name == "container-name" || name == "writing-mode" || name == "direction")) return true;
    return false;
  };
  for (const auto& [name, winner] : after.cascade) {
    const auto at = before.cascade.find(name);
    if ((at == before.cascade.end() || !SameWinners(at->second, winner)) && relevant(name, &winner)) return true;
  }
  for (const auto& [name, winner] : before.cascade) {
    if (!after.cascade.count(name) && relevant(name, &winner)) return true;
  }
  return false;
}

void Validate(dom::Element* element, StyleEntry& entry, uint64_t treeVersion) {
  if (entry.checked == treeVersion) return;
  entry.checked = treeVersion;
  const StyleReuse reuse = element->nodeDocument ? StyleReuseFor(element->nodeDocument) : StyleReuse();
  const dom::Node* parentNode = dom::ParentOf(element);
  dom::Element* parent = parentNode && parentNode->IsElement() ? const_cast<dom::Element*>(static_cast<const dom::Element*>(parentNode)) : nullptr;
  uint64_t parentEpoch = 0, parentCascade = 0, parentCustom = 0, parentStruct = 0;
  if (parent) {
    StyleEntry& up = EntryOf(parent);
    Validate(parent, up, treeVersion);
    parentEpoch = up.inheritEpoch;
    parentCascade = up.cascadeEpoch;
    parentCustom = up.customEpoch;
    parentStruct = up.structEpoch;
  }
  // (What is under the element is made from what is above it too: it follows.)
  if (entry.parentStructEpoch != parentStruct) {
    entry.structEpoch = ++g_styleEpoch;
    entry.parentStructEpoch = parentStruct;
  }
  // The rules that apply to an element are told by the tree around it (the attributes and states of the elements above), not by their styles: but a container query asks
  // what its container is, which is a style.
  const bool coupled = element->nodeDocument && element->nodeDocument->containerQueriesSeen;
  // An element of a shadow tree, a shadow host and one assigned to a slot are styled by more than what is around them in the tree.
  bool shadowed = false;
  if (reuse.shadows) {
    shadowed = element->ShadowRootInView() || dom::AssignedSlotOf(element);
    if (!shadowed) {
      const dom::Node* top = element;
      while (dom::ParentOf(top)) top = dom::ParentOf(top);
      shadowed = !top->IsDocument();
    }
  }
  const dom::Element::Versions ev = element->VersionsInView();
  const dom::Element::Versions pv = parent ? parent->VersionsInView() : dom::Element::Versions();
  const bool parentSame = coupled ? entry.parentEpoch == parentEpoch : entry.parentCascadeEpoch == parentCascade;
  // (An attribute of the element is another than it was, and none of them is one that what is under it is told by: its own rules are looked at again, the elements under it are not.)
  const bool attrSame = entry.attr == ev.attr;
  std::unordered_set<uint64_t> reachedSubjects;
  const AttrEffect attrEffect = !attrSame && entry.plain.built ? AttrChangesEffect(element, entry.attr, ev.attr, reachedSubjects) : AttrEffect::Unknown;
  const bool attrReaches = attrEffect == AttrEffect::Reaches;
  const bool attrStays = attrEffect != AttrEffect::Unknown;  // (it stays, or it reaches only what the keys are for: that is looked at below)
  const bool basicButParent = reuse.allowed && !shadowed && !entry.shadowed && entry.serial == element->serial && entry.parent == parentNode && (attrSame || attrStays) && entry.animInherit == ev.animInherit;
  const bool containerStale = entry.usesContainer && entry.containerEpoch != g_containerEpoch;
  const bool basic = basicButParent && parentSame && attrSame && !containerStale;
  int structureMatters = -1;
  const auto matters = [&] {
    if (structureMatters < 0) structureMatters = ElementAsksStructure(element) ? 1 : 0;
    return structureMatters == 1;
  };
  const bool structureOk = ((!reuse.structural || (entry.children == ev.children && (!parent || entry.parentChildren == pv.children))) &&
                            (!reuse.sibling || !parent || (entry.parentChildAttr == pv.childAttr && entry.parentChildren == pv.children))) ||
                           !matters();
  bool good = basic;
  bool goodButForHas = false;  // everything that makes a style good held except what :has() looks at below the element
  bool goodButStructure = false;  // everything held except that the children of the element, or of its parent, are others than they were
  const bool animSame = entry.anim == ev.anim;
  // (An element that no selector asks the place of is not another where the children round it are: the numbers it keeps are brought up to date, and its style stays.)
  if (good && reuse.structural && !(entry.children == ev.children && (!parent || entry.parentChildren == pv.children))) {
    good = !matters();
    if (good) { entry.children = ev.children; entry.parentChildren = parent ? pv.children : 0; }
  }
  if (good && reuse.sibling && parent && !(entry.parentChildAttr == pv.childAttr && entry.parentChildren == pv.children)) {
    good = !matters();
    if (good) { entry.parentChildAttr = pv.childAttr; entry.parentChildren = pv.children; }
  }
  // (What the rules that apply are told by is other around the element, or its children are others: the rules are looked at again for it, and what is worked out stays where they come to the same.)
  if (basicButParent && !good && entry.plain.built) goodButStructure = true;
  if (good && reuse.has) {
    const bool before = good;
    HasUse use = entry.plain.has;
    for (const auto& other : entry.others) {
      use.any = use.any || other.second.has.any;
      use.other = use.other || other.second.has.other;
      use.sibling = use.sibling || other.second.has.sibling;
      use.opaque = use.opaque || other.second.has.opaque;
    }
    const auto kept = [&](const auto& visit) {
      for (const HasQuery& q : entry.plain.has.queries) visit(q);
      for (const auto& other : entry.others) for (const HasQuery& q : other.second.has.queries) visit(q);
    };
    bool byQuestions = use.any && !use.opaque;
    if (byQuestions) {
      // Each :has() the style was made from, asked again of the tree as it is: the style is good while every one has the answer it had (a change somewhere in the
      // tree that none of them can see is nothing for it).
      const uint64_t treeNow = dom::DocumentVersion() * 1000003 + dom::StateVersion();
      bool same = true;
      kept([&](const HasQuery& q) { if (same && EvaluateHasQuery(q, treeNow) != q.result) same = false; });
      good = same;
    } else if (use.other) {
      // (The elements it looked at are under it, or after it; when it was for some other element in the selector, they can be anywhere: the styles are made anew at every change of the tree.)
      good = entry.treeVersion == dom::DocumentVersion() * 1000003 + dom::StateVersion();
    } else if (use.sibling) {
      good = entry.subtree == ev.selectorSubtree && (!parent || entry.parentSubtree == pv.selectorSubtree);
    } else if (use.any) {
      good = entry.subtree == ev.selectorSubtree;
    }
    goodButForHas = before && !good && (byQuestions || !use.other);
  }
  const bool stateSame = entry.state == ev.state;
  const bool dirty = entry.dirty;
  // What the style of the element above gave changed, and nothing that tells which rules apply here: the rules that were collected stay, and what was worked out from
  // them is dropped (the elements under it follow: a class on a container was a new cascade for everything in it).
  const bool computedStale = entry.parentEpoch != parentEpoch;
  const auto dropWorkedOut = [&] {
    // Elements that shared what was worked out from one cascade, under styles of an element above that were one too, share what is worked out again (the style of everything came to be made
    // again for each element, where it was made once for the thousand that were the same: a variable of the root changed, 100 us for each element of the page).
    static uint64_t sharedFor = 0;
    struct Remade { std::shared_ptr<Memo> old, fresh; };
    static std::map<std::pair<const Memo*, const Memo*>, Remade> remade;
    if (sharedFor != treeVersion || remade.size() > 100000) { remade.clear(); sharedFor = treeVersion; }
    std::shared_ptr<Memo> fresh;
    static const bool noRemadeSharing = std::getenv("SOLAR_NO_REMADE_SHARING") != nullptr;
    if (parent && entry.plain.memo && entry.plain.memo.use_count() > 1 && !noRemadeSharing) {
      const auto key = std::make_pair(static_cast<const Memo*>(entry.plain.memo.get()), static_cast<const Memo*>(EntryOf(parent).plain.memo.get()));
      const auto found = remade.find(key);
      if (found != remade.end()) fresh = found->second.fresh;
      else {
        fresh = std::make_shared<Memo>();
        remade[key] = {entry.plain.memo, fresh};
      }
    }
    entry.plain.memo = fresh ? fresh : std::make_shared<Memo>();
    if (fresh) fresh->shared = true;
    entry.plain.resolving.clear();
    entry.plain.resolvingProps.clear();
    for (auto& other : entry.others) {
      other.second.memo = std::make_shared<Memo>();
      other.second.resolving.clear();
      other.second.resolvingProps.clear();
    }
  };
  // Only the custom properties of the style above are others than they were: what is worked out here that uses none of them is as it was, and the elements under it follow by their own.
  const bool customStale = !computedStale && entry.parentCustomEpoch != parentCustom;
  if (good && animSame && stateSame && !dirty) {
    if (!computedStale && !customStale) return;
    if (computedStale || g_styleContainerQueries || !entry.plain.built) {
      dropWorkedOut();
      entry.parentEpoch = parentEpoch;
      entry.parentCustomEpoch = parentCustom;
      entry.epoch = ++g_styleEpoch;
      entry.customEpoch = entry.epoch;
      entry.inheritEpoch = entry.epoch;
      return;
    }
    entry.parentCustomEpoch = parentCustom;
    // (Only a style made from a custom property that changed is made again: a var() of one that did not is as it was.)
    bool uses = UsesChangedVar(entry.plain, entry.varSeen);
    for (const auto& other : entry.others) uses = uses || UsesChangedVar(other.second, entry.varSeen);
    entry.varSeen = g_var.clock;
    if (uses) {
      dropWorkedOut();
      entry.epoch = ++g_styleEpoch;
      entry.customEpoch = entry.epoch;
      entry.inheritEpoch = entry.epoch;
    } else {
      // (A memo can be shared with the style of an element beside it: the custom properties are made again by both.)
      entry.plain.memo->custom.clear();
      for (auto& other : entry.others) other.second.memo->custom.clear();
      entry.customEpoch = ++g_styleEpoch;
    }
    return;
  }
  // What animations give is read when a value is worked out, not when the rules that apply are collected: of an element whose style is good but for that, the
  // collected rules stay and only what was worked out from them is dropped (every tick of an animation was a new cascade for the element).
  if (good && !animSame && stateSame && entry.plain.built && !dirty) {
    entry.anim = ev.anim;
    dropWorkedOut();
    if (computedStale || customStale) {
      entry.parentEpoch = parentEpoch;
      entry.parentCustomEpoch = parentCustom;
      entry.epoch = ++g_styleEpoch;
      entry.customEpoch = entry.epoch;
      entry.inheritEpoch = entry.epoch;
    }
    return;
  }
  // What an animation gives that is only of the element itself (its opacity, its transform) makes its own style anew, not the ones of the elements under it.
  const uint64_t keptEpoch = good && !animSame ? entry.epoch : 0;
  // A state of the element that no rule looks at from another element: it is made again at once, and if the same declarations win nothing is different for the
  // elements under it.
  // (What something below the element changed that a :has() may look at, and nothing else of it: the style is made again at once too, and if the same declarations
  // win nothing is different for the elements under it.)
  const bool soft = ((good && animSame && !stateSame) || (goodButForHas && animSame) || (goodButStructure && animSame) || (good && animSame && dirty)) && entry.plain.built;
  entry.dirty = false;
  ++g_vs[0];
  if (soft) { ++g_vs[1]; if (good && animSame && dirty) ++g_vs[9]; else if (goodButStructure && animSame) ++g_vs[10]; else ++g_vs[11]; } else ++g_vs[2];
  if (!soft) { if (!basicButParent) ++g_vs[3]; else if (!parentSame) ++g_vs[4]; else if (!attrSame) ++g_vs[5]; else if (!structureOk) ++g_vs[6]; else if (!animSame) ++g_vs[7]; else ++g_vs[8]; }
  if (KeyDebug() && !attrSame) { std::string names; for (const auto& c : element->AttrLog()) if (c.version > entry.attr && c.version <= ev.attr) names += c.name + " "; std::fprintf(stderr, "attr change <%s>: effect %d subjects %zu soft %d built %d names: %s\n", element->localName.c_str(), (int)attrEffect, reachedSubjects.size(), (int)soft, (int)entry.plain.built, names.c_str()); }
  if (soft && attrReaches) MarkSubjectsDirty(element, reachedSubjects);
  const uint64_t oldEpoch = entry.epoch, oldCascadeEpoch = entry.cascadeEpoch;
  const bool ruleSetOnly = dirty && good && animSame && stateSame;  // (rules came: what the elements under it are told by is the same)
  const bool keepCascade = soft && goodButStructure && attrStays && parentSame && structureOk;  // (only an attribute that the elements under it are not told by: what they are told by is the same)
  // Only what is around the element in the tree changed, nothing of it or above it: as an element above others it answers selectors as it did, if only its own children are
  // others, or if no selector asks the place of an element like it from under it. (A change of one element's siblings was everything under them matched again.)
  const bool aboveSame = soft && goodButStructure && attrSame && parentSame && stateSame && !containerStale &&
                         ((!parent || ((!(reuse.structural || reuse.sibling) || entry.parentChildren == pv.children) && (!reuse.sibling || entry.parentChildAttr == pv.childAttr))) ||
                          !ElementAsksPlaceAbove(element));
  // The same where its animation moved on at the same time (which no selector asks of): it is made again from the start, and what is under it is told by what it was told by.
  const bool aboveSameAnimated = !animSame && goodButStructure && entry.plain.built && attrSame && parentSame && stateSame && !containerStale &&
                                 ((!parent || ((!(reuse.structural || reuse.sibling) || entry.parentChildren == pv.children) && (!reuse.sibling || entry.parentChildAttr == pv.childAttr))) ||
                                  !ElementAsksPlaceAbove(element));
  ElementStyle old;
  std::map<std::string, ElementStyle> oldOthers;
  if (soft) {
    old = std::move(entry.plain);
    oldOthers = std::move(entry.others);
  }
  entry.plain = ElementStyle();
  entry.others.clear();
  entry.usesContainer = false;  // (the style that is made now says whether it asks of a container)
  entry.serial = element->serial;
  const uint64_t oldCustomEpoch = entry.customEpoch, oldInheritEpoch = entry.inheritEpoch;
  const uint64_t oldStruct = entry.structEpoch;
  entry.structEpoch = ++g_styleEpoch;  // (kept below when the style is made again and what is under the element is made from the same)
  entry.epoch = keptEpoch ? keptEpoch : ++g_styleEpoch;
  entry.customEpoch = entry.epoch;
  entry.inheritEpoch = entry.epoch;
  entry.parentCustomEpoch = parentCustom;
  entry.cascadeEpoch = (ruleSetOnly || keepCascade || aboveSameAnimated) ? oldCascadeEpoch : ++g_styleEpoch;
  entry.animInherit = ev.animInherit;
  entry.parent = parentNode;
  entry.parentEpoch = parentEpoch;
  entry.parentCascadeEpoch = parentCascade;
  entry.attr = ev.attr;
  entry.anim = ev.anim;
  entry.children = ev.children;
  entry.parentChildren = parent ? pv.children : 0;
  entry.parentChildAttr = parent ? pv.childAttr : 0;
  entry.shadowed = shadowed;
  entry.treeVersion = dom::DocumentVersion() * 1000003 + dom::StateVersion();
  entry.subtree = ev.selectorSubtree;
  entry.parentSubtree = parent ? pv.selectorSubtree : 0;
  entry.state = ev.state;
  if (soft) {
    Build(element, entry.plain, "");
    // (What is made again for many elements that came to the same cascade, as the h3 of a thousand cards do when their container is of another size, is one style, as it is when it is made the first time.)
    if (entry.plain.cascade.size() && entry.plain.memo && entry.plain.memo->computed.empty() && entry.plain.memo->custom.empty()) Share(element, entry.plain, "");
    bool same = SameCascade(old, entry.plain);
    if (same || !StructureDiffers(old, entry.plain)) entry.structEpoch = oldStruct;
    for (auto it = oldOthers.begin(); same && it != oldOthers.end(); ++it) {
      // (What was not made, and the variants of animations and starting styles, are made when they are asked for.)
      if (it->first.find_first_of("\x03\x04") != std::string::npos || !it->second.built) continue;
      ElementStyle& fresh = entry.others[it->first];
      Build(element, fresh, it->first);
      same = SameCascade(it->second, fresh);
    }
    if (same) {
      // (The memo is good while what it was worked out from is: the style of the element above is the same too.)
      if (!computedStale && !customStale && !(attrStays && (UsesAttr(old) || UsesAttr(entry.plain)))) {
        entry.plain.memo = old.memo;
        for (auto& [key, style] : entry.others) style.memo = oldOthers[key].memo;
        entry.epoch = oldEpoch;
        entry.customEpoch = oldCustomEpoch;
        entry.inheritEpoch = oldInheritEpoch;
      }
      // (What the elements under it are told by is a new number where the tree around it is another: they look at the rules again, as it did.)
      if (!goodButStructure || keepCascade) entry.cascadeEpoch = oldCascadeEpoch;
    } else if (!computedStale && !g_styleContainerQueries && oldEpoch != 0 && entry.others.empty() && oldOthers.empty() && SameCascadeButCustom(old, entry.plain) &&
               !UsesVar(old) && !UsesVar(entry.plain) && !(attrStays && (UsesAttr(old) || UsesAttr(entry.plain)))) {
      // Only custom properties are others, and nothing of the element is worked out from them: what it was worked out to stays; the elements under it are told.
      // (A memo that other elements share was worked out for a cascade they all had: this one is another now, and has a copy of its own.)
      entry.plain.memo = !old.memo->shared ? old.memo : std::make_shared<Memo>(*old.memo);
      entry.plain.memo->shared = false;
      entry.plain.memo->custom.clear();
      entry.epoch = oldEpoch;
      entry.inheritEpoch = oldInheritEpoch;
      entry.customEpoch = ++g_styleEpoch;
      entry.cascadeEpoch = oldCascadeEpoch;
    } else if (!computedStale && !customStale && !InheritRelevantChange(old, entry.plain, coupled)) {
      // What changed is none of what the elements under it have from it (a property that is not inherited): its own style is a new one, theirs are as they were.
      entry.inheritEpoch = oldInheritEpoch;
      entry.customEpoch = oldCustomEpoch;
    }
    // (Whatever the element's own style came to: what it gives the elements under it is told by the other numbers.)
    if (aboveSame) entry.cascadeEpoch = oldCascadeEpoch;
  }
}


// Whether the element is in a document (shadow-including): asked for each property of an element in turn, so the answer for the last element is kept while the trees are the same.
bool InDocumentTree(dom::Element* element) {
  static dom::Element* lastElement = nullptr;
  static uint64_t lastSerial = 0, lastVersion = 0;
  static bool lastAnswer = false;
  const uint64_t version = dom::DocumentVersion();
  if (lastElement == element && lastSerial == element->serial && lastVersion == version) return lastAnswer;
  dom::Node* top = dom::ShadowIncludingRoot(element);
  lastAnswer = top && top->IsDocument();
  lastElement = element;
  lastSerial = element->serial;
  lastVersion = version;
  return lastAnswer;
}

ElementStyle& StyleOf(dom::Element* element, const std::string& pseudo = "") {
  static uint64_t cachedStyleVersion = 0;
  const uint64_t version = dom::DocumentVersion() * 1000003 + g_styleVersion;
  const uint64_t treeVersion = (version * 1000003 + g_animationVersion) * 1000003 + dom::StateVersion();  // (what animations give is looked at element by element)
  // The same element asked again with nothing changed (a style is read property by property): the answer is the one given last.
  struct Last {
    dom::Element* element = nullptr;
    uint64_t serial = 0, generation = 0, cacheVersion = 0, treeVersion = 0;
    ElementStyle* style = nullptr;
  };
  static Last last;
  const bool plainAsk = pseudo.empty() && !AnimatedValuesSuppressed() && !StartingStyleFor(element, pseudo);
  if (plainAsk && last.element == element && last.serial == element->serial && last.generation == g_cacheGeneration && last.cacheVersion == g_cacheVersion && last.treeVersion == treeVersion) return *last.style;
  if (g_styleHolds == 0 && g_sharedStale) {
    ClearShared();
    g_sharedStale = false;
  }
  if (g_styleHolds == 0) {
    // (What was kept for elements that are gone: the entry of one is not small (the cascade, the memo), and it would stay until the cache is emptied, at sixty thousand of them.)
    std::vector<dom::Element*>& dead = dom::DeadElements();
    for (dom::Element* gone : dead) Cache().erase(gone);
    // (An element made where a gone one was may already hold on to the entry under its address: see EntryOf.)
    if (!dead.empty()) ++g_cacheGeneration;
    dead.clear();
  }
  if ((cachedStyleVersion != g_cacheVersion || Cache().size() > 60000 || g_clearDeferred) && g_styleHolds == 0) {
    ClearShared();
    Cache().clear();
    ++g_cacheGeneration;
    cachedStyleVersion = g_cacheVersion;
    g_clearDeferred = false;
  } else if (cachedStyleVersion != g_cacheVersion || Cache().size() > 60000) {
    g_clearDeferred = true;  // (a computation holds a reference into the cache: it is emptied when none does)
  }
  // The elements that share what was worked out are found anew when anything changes (what is kept of an element is still good for it).
  static uint64_t sharedVersion = 0;
  if (sharedVersion != version) {
    DropSharedBuckets();
    sharedVersion = version;
  }
  // What the sheets of the document are (which of them count, and the size of the window the media queries are of) is what every style depends on.
  if (element->nodeDocument) {
    DocumentState& state = DocumentStates()[element->nodeDocument];
    if (state.checkedAt != version) {
      state.checkedAt = version;
      const uint64_t signature = DocumentSignature(element->nodeDocument);
      // The sheets are the same as they were, or sheets that were seen to as they came (NoteSheetAdded) have come after them.
      const std::vector<CssStyleSheet*> sheetsNow = SheetsOfTree(element->nodeDocument, element->nodeDocument->context);
      // (The sheets there were are all there, in their order, and the ones that came, wherever they are among them, were seen to as they came.)
      // (The sheets that went and were seen to as they went are not looked for.)
      std::vector<const CssStyleSheet*> before;
      std::vector<char> beforeDisabled;
      for (size_t i = 0; i < state.sheets.size(); ++i) {
        if (g_removedSheets.count(state.sheets[i])) continue;
        before.push_back(state.sheets[i]);
        beforeDisabled.push_back(state.disabled[i]);
      }
      bool sheetsSame = before.size() <= sheetsNow.size();
      size_t kept = 0;
      for (size_t i = 0; sheetsSame && i < sheetsNow.size(); ++i) {
        if (kept < before.size() && sheetsNow[i] == before[kept]) {
          if ((sheetsNow[i]->disabled ? 1 : 0) != beforeDisabled[kept]) sheetsSame = false;
          ++kept;
        } else if (!sheetsNow[i]->additiveAnnounced) {
          sheetsSame = false;
        }
      }
      if (kept != before.size()) sheetsSame = false;
      g_removedSheets.clear();
      if (state.signature != signature || !sheetsSame) {
        if (state.signature != 0) {
          if (g_styleHolds > 0) {
            g_clearDeferred = true;
          } else {
            ClearShared();
            Cache().clear();
            ++g_cacheGeneration;
          }
        }
        state.signature = signature;
      }
      state.sheets.assign(sheetsNow.begin(), sheetsNow.end());
      state.disabled.assign(sheetsNow.size(), 0);
      for (size_t i = 0; i < sheetsNow.size(); ++i) state.disabled[i] = sheetsNow[i]->disabled ? 1 : 0;
    }
  }
  StyleEntry& entry = EntryOf(element);
  Validate(element, entry, treeVersion);
  const bool suppressed = AnimatedValuesSuppressed(), starting = StartingStyleFor(element, pseudo);
  ElementStyle& style = pseudo.empty() && !suppressed && !starting ? entry.plain : entry.others[(suppressed ? pseudo + "\x03" : pseudo) + (starting ? "\x04" : "")];
  style.version = version;
  if (plainAsk && Cache().size() <= 60000) last = {element, element->serial, g_cacheGeneration, g_cacheVersion, treeVersion, &style};
  return style;
}

void Build(dom::Element* element, ElementStyle& style, const std::string& pseudo);

// The room the scrollbars and the gutter of the viewport take: the overflow is that of the root element, or of the body when the root's is visible.
double ViewportScrollbarsUncached(dom::Document* document, const std::function<std::string(dom::Element*, const char*)>& get, double& horizontal, ViewportAuto* autos);

// (Every length with a digit in it asks, and it takes the overflow of two elements: what it comes to is kept until something changes.)
double ViewportScrollbarsWith(dom::Document* document, const std::function<std::string(dom::Element*, const char*)>& get, double& horizontal, ViewportAuto* autos = nullptr) {
  struct Kept {
    dom::Document* document = nullptr;
    uint64_t version = 0;
    double vertical = 0, horizontal = 0;
    ViewportAuto autos;
  };
  static Kept kept;
  const uint64_t version = (dom::DocumentVersion() * 1000003 + g_styleVersion) * 1000003 + g_animationVersion;
  if (kept.document == document && kept.version == version && document) {
    horizontal = kept.horizontal;
    if (autos) *autos = kept.autos;
    return kept.vertical;
  }
  ViewportAuto computedAutos;
  const double vertical = ViewportScrollbarsUncached(document, get, horizontal, &computedAutos);
  kept = {document, version, vertical, horizontal, computedAutos};
  if (autos) *autos = computedAutos;
  return vertical;
}

double ViewportScrollbarsUncached(dom::Document* document, const std::function<std::string(dom::Element*, const char*)>& get, double& horizontal, ViewportAuto* autos) {
  horizontal = 0;
  if (autos) *autos = ViewportAuto();
  dom::Element* root = document ? document->DocumentElement() : nullptr;
  if (!root) return 0;
  const auto visible = [&](dom::Element* e) {
    const std::string x = get(e, "overflow-x"), y = get(e, "overflow-y");
    return (x == "visible" || x == "clip") && (y == "visible" || y == "clip");
  };
  dom::Element* source = root;
  if (visible(root)) {
    source = nullptr;
    for (dom::Node* child = dom::FirstChildOf(root); child; child = dom::NextSiblingOf(child)) {
      if (child->IsElement() && static_cast<dom::Element*>(child)->IsHtml("body")) source = static_cast<dom::Element*>(child);
    }
    if (!source || visible(source)) source = root;  // (the overflow of the viewport is auto when it is visible)
  }
  std::string ox = get(source, "overflow-x"), oy = get(source, "overflow-y");
  if (ox == "clip") ox = "hidden";
  if (oy == "clip") oy = "hidden";
  if (ox == "visible") ox = "auto";
  if (oy == "visible") oy = "auto";
  const std::string width = get(root, "scrollbar-width"), gutter = get(root, "scrollbar-gutter");
  // (Scrollbars that float over the page take no room: the page is not laid out again for the room of one.)
  const double thickness = g_overlayScrollbars || width == "none" ? 0.0 : width == "thin" ? 8.0 : 15.0;
  const bool stable = gutter.find("stable") != std::string::npos, both = gutter.find("both-edges") != std::string::npos;
  const std::string mode = get(source, "writing-mode");
  const bool vertical = mode.starts_with("vertical") || mode.starts_with("sideways");
  if (autos) {
    autos->x = ox == "auto";
    autos->y = oy == "auto";
    autos->thickness = thickness;
  }
  double verticalBar = 0;
  if (oy == "scroll") verticalBar = thickness;
  if (ox == "scroll") horizontal = thickness;
  if (stable) {
    if (!vertical) verticalBar = thickness * (both ? 2 : 1);
    else horizontal = thickness * (both ? 2 : 1);
  }
  return verticalBar;
}

// ---- Sharing what was worked out ----

// Elements that the same declarations apply to, with the same tag and a parent whose computed values are shared, have the same
// computed values: they are worked out once. (What looks at more than the declarations and the parent is left out: attr(), the
// sizes of containers, the siblings, the animations.)
struct SharedKey {
  std::shared_ptr<const Memo> parent;  // (kept: its address is not taken for another memo's)
  std::string localName;
  std::string namespaceUri;
  const ElementStyle* style = nullptr;
  std::string pseudo;
};

std::unordered_map<uint64_t, std::vector<SharedKey>>& SharedStyles() {
  static std::unordered_map<uint64_t, std::vector<SharedKey>> shared;
  return shared;
}

std::unordered_map<const DeclarationEntry*, bool>& EntrySafety() {
  static std::unordered_map<const DeclarationEntry*, bool> safety;
  return safety;
}

void DropSharedBuckets() { SharedStyles().clear(); }

void ClearShared() {
  SharedStyles().clear();
  EntrySafety().clear();
}

bool SafeToShare(const DeclarationEntry* entry) {
  const auto found = EntrySafety().find(entry);
  if (found != EntrySafety().end()) return found->second;
  bool safe = true;
  for (const std::string* text : {&entry->value, &entry->pendingText.str()}) {
    for (const char* word : {"attr(", "cq", "sibling-", "anchor", "random(", "element(", "if(", "inherit(", "container"}) {
      if (text->find(word) != std::string::npos) safe = false;
    }
  }
  EntrySafety()[entry] = safe;
  return safe;
}

void Share(dom::Element* element, ElementStyle& style, const std::string& pseudo = "") {
  static const bool debug = std::getenv("SOLAR_STYLE_DEBUG") != nullptr;
  static std::map<std::string, int> why;
  static int calls = 0;
  const auto no = [&](const char* reason) {
    if (debug) {
      ++why[reason];
      if (++calls % 4000 == 0) {
        std::fprintf(stderr, "styles not shared (%d):", calls);
        for (const auto& [name, count] : why) std::fprintf(stderr, " %s=%d", name.c_str(), count);
        std::fprintf(stderr, "\n");
      }
    }
  };
  if (!style.memo->computed.empty() || !style.memo->custom.empty()) return no("already worked out");
  if (!style.storage.empty()) return no("style attribute or presentation attributes");
  if (element->VersionsInView().anim != 0 || !dom::ParentOf(element) || !dom::ParentOf(element)->IsElement()) return no("animation or no parent element");
  // (An element of a shadow tree, a shadow host, and one that is assigned to a slot are styled by more than the declarations around them.)
  if (dom::HasShadowTrees()) {
    if (element->ShadowRootInView() || dom::AssignedSlotOf(element)) return no("shadow");
    dom::Node* top = element;
    while (dom::ParentOf(top)) top = dom::ParentOf(top);
    if (!top->IsDocument()) return no("shadow");
  }
  if (element->FindAttribute("", "style")) return no("style attribute");
  dom::Element* parent = static_cast<dom::Element*>(dom::ParentOf(element));
  if (parent->VersionsInView().anim != 0) return no("parent animation");
  // A pseudo-element inherits from the element it is of; it is shared among those of the same style and the same name.
  ElementStyle& parentStyle = pseudo.empty() ? StyleOf(parent) : StyleOf(element);
  if (!pseudo.empty() && !parentStyle.built) return no("parent style not built");
  uint64_t hash = std::hash<const void*>()(parentStyle.memo.get());
  hash = hash * 1000003 + std::hash<std::string>()(pseudo);
  hash = hash * 1000003 + std::hash<std::string>()(element->localName);
  hash = hash * 1000003 + std::hash<std::string>()(element->namespaceUri);
  for (const auto& [name, winner] : style.cascade) {
    if (!SafeToShare(winner.entry)) return no("a declaration that looks at the element");
    hash = hash * 1000003 + std::hash<std::string_view>()(name);
    hash = hash * 1000003 + std::hash<const void*>()(winner.entry);
    hash = hash * 1000003 + static_cast<uint64_t>(winner.origin * 31 + winner.layer);
    // (The declarations that lost are part of the style too: the same ones lost.)
    for (const Winner& lost : winner.rest) {
      if (!SafeToShare(lost.entry)) return no("a declaration that looks at the element");
      hash = hash * 1000003 + std::hash<const void*>()(lost.entry);
      hash = hash * 1000003 + static_cast<uint64_t>(lost.origin * 31 + lost.layer);
    }
  }
  std::vector<SharedKey>& bucket = SharedStyles()[hash];
  for (const SharedKey& other : bucket) {
    if (other.parent.get() != parentStyle.memo.get() || other.localName != element->localName || other.namespaceUri != element->namespaceUri || other.pseudo != pseudo) continue;
    const auto& a = other.style->cascade;
    const auto& b = style.cascade;
    if (a.size() != b.size()) continue;
    bool same = true;
    for (auto i = a.begin(), j = b.begin(); i != a.end(); ++i, ++j) {
      if (i->first != j->first || i->second.entry != j->second.entry || i->second.origin != j->second.origin || i->second.layer != j->second.layer || i->second.rest.size() != j->second.rest.size()) {
        same = false;
        break;
      }
      for (size_t k = 0; k < i->second.rest.size() && same; ++k) {
        const Winner& x = i->second.rest[k];
        const Winner& y = j->second.rest[k];
        same = x.entry == y.entry && x.origin == y.origin && x.layer == y.layer;
      }
      if (!same) break;
    }
    if (!same) continue;
    style.memo = other.style->memo;
    style.memo->shared = true;
    return;
  }
  bucket.push_back({parentStyle.memo, element->localName, element->namespaceUri, &style, pseudo});
}

// The cascade of an element is made, and what is shared with others of the same style is found.
void Prepare(dom::Element* element) {
  ElementStyle& style = StyleOf(element);
  if (style.built) return;
  if (dom::ParentOf(element) && dom::ParentOf(element)->IsElement()) Prepare(static_cast<dom::Element*>(dom::ParentOf(element)));
  Build(element, style, "");
  Share(element, style);
}

// Whether a property that is not inherited applies to ::first-letter or ::first-line (https://www.w3.org/TR/css-pseudo-4/#first-line-styling).
bool AppliesToFirstPseudo(const std::string& property, bool letter) {
  const auto starts = [&](const char* prefix) { return property.rfind(prefix, 0) == 0; };
  if (property.rfind("--", 0) == 0 || property == "display" || property == "content" || property == "opacity" || property == "vertical-align" || property == "unicode-bidi" || property == "all") return true;
  if (starts("background") || starts("text-decoration") || starts("text-underline") || starts("-webkit-text") || starts("-webkit-background") || starts("mix-blend") || starts("text-emphasis")) return true;
  if (starts("font") || starts("line-height") || starts("-webkit-font") || property == "color" || property == "letter-spacing" || property == "word-spacing" || property == "text-transform" ||
      property == "text-shadow" || property == "text-justify") return true;
  if (letter) {
    if (starts("margin") || starts("padding") || starts("border") || starts("-webkit-border") || starts("-webkit-margin") || starts("-webkit-padding")) return true;
    if (property == "float" || property == "box-shadow" || property == "-webkit-box-shadow" || starts("initial-letter") || property == "clear" || property == "text-box-trim" || starts("text-box")) return true;
  }
  return false;
}

// What the initial value of a property computes to, for the properties it is the same for whatever the element (a plain keyword or a number of px).
const std::string* FastInitial(const PropertyDefinition& definition);
void NoteInitial(const PropertyDefinition& definition, const std::string& computed);

class Resolver {
 public:
  std::string UsedScheme(dom::Element* element, const std::string& pseudo);
  explicit Resolver(Quanta::Context& ctx) : ctx_(ctx) {}

  std::string Compute(dom::Element* element, const std::string& property, const std::string& pseudo = "");
  std::optional<std::string> Custom(dom::Element* element, const std::string& name, const std::string& pseudo = "");

 private:
  bool plainInherit_ = false;  // Specified answered with the parent's value
  const char* lastKind_ = "other";
  std::string ComputeInner(dom::Element* element, const std::string& property, const std::string& pseudo);
  std::optional<std::string> Substitute(dom::Element* element, const std::string& pseudo, const std::string& text, int depth, std::set<std::string>& stack);
  bool SubstituteValues(dom::Element* element, const std::string& pseudo, const ComponentValues& in, ComponentValues& out, int depth, std::set<std::string>& stack);
  ComputeContext ContextFor(dom::Element* element, const std::string& property, const std::string& pseudo, const std::string& text);
  std::string Specified(dom::Element* element, const std::string& property, const PropertyDefinition& definition, bool& valid, const std::string& pseudo);
  std::string Finish(dom::Element* element, const std::string& property, const PropertyDefinition& definition, const std::string& specified, ComputeContext& context, const std::string& pseudo);

  Quanta::Context& ctx_;
  bool cycleHit_ = false;  // a property was asked for while it was being worked out
};

// revert and revert-layer: the declaration is replaced by the one that applies when its origin or layer is left out.
void RollBack(Cascade& winners) {
  for (auto it = winners.begin(); it != winners.end();) {
    Winner* w = &it->second;
    bool gone = false;
    Winner holder;
    for (;;) {
      if (w->entry->value.find("evert") == std::string::npos && w->entry->value.find("EVERT") == std::string::npos) break;
      const ComponentValues value = Trimmed(ParseComponentValues(w->entry->value));
      if (value.size() != 1 || !value[0].IsIdent()) break;
      const std::string keyword = Lower(value[0].token.value);
      if (keyword != "revert" && keyword != "revert-layer" && keyword != "revert-rule") break;
      const bool layerOnly = keyword == "revert-layer";
      const bool ruleOnly = keyword == "revert-rule";
      Winner best;
      std::vector<Winner> left;
      for (Winner& c : w->rest) {
        const bool sameOrigin = c.author == w->author;
        const bool dropped = ruleOnly ? c.rule == w->rule : layerOnly ? (sameOrigin && c.layer == w->layer && (c.origin == w->origin)) : sameOrigin;
        if (dropped) continue;
        left.push_back(std::move(c));
      }
      if (left.empty()) {
        gone = true;
        break;
      }
      size_t top = 0;
      for (size_t i = 1; i < left.size(); ++i) {
        if (Beats(left[i], left[top])) top = i;
      }
      holder = std::move(left[top]);
      left.erase(left.begin() + top);
      holder.rest = std::move(left);
      w = &holder;
    }
    if (gone) {
      it = winners.erase(it);
      continue;
    }
    if (w == &holder) it->second = std::move(holder);
    ++it;
  }
}

// The rules of the user agent's sheet, by key, as the rules of the author are.
struct UserAgentIndex {
  std::vector<uint32_t> always;
  std::unordered_map<uint64_t, std::vector<uint32_t>> buckets;
};

const UserAgentIndex& UaIndex() {
  static const UserAgentIndex index = [] {
    UserAgentIndex built;
    const std::vector<UserAgentRule>& rules = UserAgentRules();
    for (uint32_t i = 0; i < rules.size(); ++i) {
      std::vector<uint64_t> keys, markers;
      if (!KeysOf(rules[i].selectors, keys, markers)) { built.always.push_back(i); continue; }
      std::vector<uint64_t> done;
      for (uint64_t key : keys) {
        if (std::find(done.begin(), done.end(), key) != done.end()) continue;
        done.push_back(key);
        built.buckets[key].push_back(i);
      }
    }
    return built;
  }();
  return index;
}

namespace {

// Where an element is among its siblings, as far as the selectors that ask of the place look (first, last, only, of its type, empty).
struct Place {
  bool first = true, last = true, firstOfType = true, lastOfType = true, empty = true;
  bool operator==(const Place& o) const { return first == o.first && last == o.last && firstOfType == o.firstOfType && lastOfType == o.lastOfType && empty == o.empty; }
};

Place PlaceOf(const dom::Element* element) {
  Place place;
  for (const dom::Node* n = dom::PreviousSiblingOf(element); n; n = dom::PreviousSiblingOf(n)) {
    if (!n->IsElement()) continue;
    place.first = false;
    if (static_cast<const dom::Element*>(n)->localName == element->localName) {
      place.firstOfType = false;
      break;
    }
  }
  if (place.firstOfType == false) {
    // (There is one of the type before it, so it is not first either: what is known is enough.)
    place.first = false;
  } else {
    for (const dom::Node* n = dom::PreviousSiblingOf(element); n && place.first; n = dom::PreviousSiblingOf(n)) {
      if (n->IsElement()) place.first = false;
    }
  }
  for (const dom::Node* n = dom::NextSiblingOf(element); n; n = dom::NextSiblingOf(n)) {
    if (!n->IsElement()) continue;
    place.last = false;
    if (static_cast<const dom::Element*>(n)->localName == element->localName) {
      place.lastOfType = false;
      break;
    }
  }
  if (!place.lastOfType) {
    place.last = false;
  } else {
    for (const dom::Node* n = dom::NextSiblingOf(element); n && place.last; n = dom::NextSiblingOf(n)) {
      if (n->IsElement()) place.last = false;
    }
  }
  for (const dom::Node* n = dom::FirstChildOf(element); n; n = dom::NextSiblingOf(n)) {
    if (n->IsElement() || (n->IsText() && !static_cast<const dom::CharacterData*>(n)->Data().empty())) {
      place.empty = false;
      break;
    }
  }
  return place;
}

// What the selectors look at in an attribute of the element, besides its classes and id: as a number.
uint64_t RelevantAttributes(const dom::Element* element) {
  uint64_t sum = 0;
  for (const dom::Attr* attribute : element->AttributesInView()) {
    if (!attribute->namespaceUri.empty() && attribute->namespaceUri != dom::kXmlNamespace) continue;
    const std::string& name = attribute->localName;
    if (g_shareFeatures.attributes.count(name) || (g_shareFeatures.language && (name == "lang" || name == "dir"))) {
      uint64_t h = std::hash<std::string>()(name) * 1000003 + std::hash<std::string>()(attribute->Value());
      h ^= h >> 31;
      h *= 0x9e3779b97f4a7c15ull;
      sum += h ^ (h >> 29);
    }
  }
  return sum;
}

// The elements that are not looked at for sharing: those whose style is more than what the rules say of them (form controls and the like have states that no
// attribute tells of, images and frames have attributes that are declarations, a custom element has its definition).
bool SharingTag(const dom::Element* element) {
  if (!element->IsHtml()) return false;
  static const std::unordered_set<std::string> not_shared = {"input", "select", "textarea", "button", "option", "optgroup", "fieldset", "a", "area", "img", "video", "audio", "iframe", "embed",
                                                              "object", "svg", "canvas", "details", "summary", "dialog", "label", "progress", "meter", "output", "html", "body", "head",
                                                              "slot", "template", "script", "style", "link", "meta", "base", "title", "form", "map", "source", "track", "marquee"};
  return element->localName.find('-') == std::string::npos && !not_shared.count(element->localName);
}

}  // namespace

// The siblings before an element are looked at for one that is styled the same way: the same tag and classes, the same of what the selectors look at in its attributes, in
// the same place for what asks of the place (first, last, only, empty), and styled for the same parent. What the rules gave it is what they give the element: the rules are
// not matched again.
bool ShareFromSibling(dom::Element* element, ElementStyle& style) {
  static const bool never = std::getenv("SOLAR_NO_STYLE_SHARING") != nullptr;
  static const bool debug = std::getenv("SOLAR_STYLE_DEBUG") != nullptr;
  static std::map<std::string, int> gates;
  static int asked = 0;
  const auto no = [&](const char* why) {
    if (debug) {
      ++gates[why];
      if (++asked % 3000 == 0) {
        std::fprintf(stderr, "sharing refused (%d):", asked);
        for (const auto& [name, count] : gates) std::fprintf(stderr, " %s=%d", name.c_str(), count);
        std::fprintf(stderr, "\n");
      }
    }
    return false;
  };
  if (never || !element->nodeDocument) return false;
  if (element->nodeDocument->containerQueriesSeen) return no("container queries");
  if (!SharingTag(element)) return no("tag");
  const StyleReuse reuse = StyleReuseFor(element->nodeDocument);
  if (!reuse.allowed) return no("reuse not allowed");
  if (g_shareFeatures.positionAny) return no("a rule asks the place of any element");
  {
    const ElementKeys ownKeys(element);
    if (!ownKeys.usable) return no("quirks");
    for (uint64_t key : ownKeys.keys) {
      if (g_shareFeatures.positionKeys.count(key)) return no("a rule asks its place");
    }
    if (!g_shareFeatures.positionSelectors.empty()) {
      MatchContext context;
      for (const ComplexSelector& selector : g_shareFeatures.positionSelectors) {
        if (MatchesComplex(selector, element, context)) return no("a rule with no key asks its place");
      }
    }
  }
  if (reuse.shadows || dom::HasShadowTrees()) return no("shadow");
  if (AnimatedValuesSuppressed() || StartingStyleFor(element, "")) return false;
  const dom::Element::Versions ev = element->VersionsInView();
  if (ev.anim != 0 || ev.state != 0 || element->FindAttribute("", "id") || element->FindAttribute("", "style") || element->ShadowRootInView() || dom::AssignedSlotOf(element)) return false;
  const dom::Node* parentNode = dom::ParentOf(element);
  if (!parentNode || !parentNode->IsElement()) return false;
  const auto own = Cache().find(element);
  if (own == Cache().end()) return false;
  const dom::Attr* classAttribute = element->FindAttribute("", "class");
  const std::string noClass;
  const std::string& classes = classAttribute ? classAttribute->Value() : noClass;
  Place place;
  uint64_t relevant = 0;
  bool known = false;
  int tried = 0;
  for (const dom::Node* n = dom::PreviousSiblingOf(element); n && tried < 8; n = dom::PreviousSiblingOf(n)) {
    if (!n->IsElement()) continue;
    ++tried;
    const dom::Element* candidate = static_cast<const dom::Element*>(n);
    if (candidate->localName != element->localName || candidate->namespaceUri != element->namespaceUri) continue;
    const dom::Attr* candidateClass = candidate->FindAttribute("", "class");
    if ((candidateClass ? candidateClass->Value() : noClass) != classes) continue;
    if (candidate->FindAttribute("", "id") || candidate->FindAttribute("", "style")) continue;
    const auto found = Cache().find(const_cast<dom::Element*>(candidate));
    if (found == Cache().end()) continue;
    const StyleEntry& other = found->second;
    const dom::Element::Versions cv = candidate->VersionsInView();
    if (!other.plain.built || other.serial != candidate->serial || other.parent != parentNode || other.parentEpoch != own->second.parentEpoch || other.attr != cv.attr || other.shadowed ||
        cv.anim != 0 || cv.state != 0 || !other.plain.storage.empty() || other.plain.has.any || other.plain.cascade.empty()) {
      continue;
    }
    if (!known) {
      place = PlaceOf(element);
      relevant = RelevantAttributes(element);
      known = true;
    }
    if (!(PlaceOf(candidate) == place) || RelevantAttributes(candidate) != relevant) continue;
    // (A declaration that is worked out from the element's own attributes, or from the elements around it, is not what the other has.)
    bool safe = true;
    for (const auto& [name, winner] : other.plain.cascade) {
      if (!SafeToShare(winner.entry)) { safe = false; break; }
      for (const Winner& lost : winner.rest) if (!SafeToShare(lost.entry)) { safe = false; break; }
      if (!safe) break;
    }
    if (!safe) return false;
    if (other.usesContainer) {
      // (A style made from the sizes of containers is taken from a sibling only while they are the sizes it was made with, and then it is as much a style of that kind.)
      if (other.containerEpoch != g_containerEpoch) return false;
      own->second.usesContainer = true;
      own->second.containerEpoch = other.containerEpoch;
    }
    style.cascade = other.plain.cascade;
    style.memo = other.plain.memo;
    style.memo->shared = true;
    style.has = other.plain.has;
    style.hasLogical = other.plain.hasLogical;
    static const bool debug = std::getenv("SOLAR_STYLE_DEBUG") != nullptr;
    if (debug) {
      static int shared = 0;
      if (++shared % 2000 == 0) std::fprintf(stderr, "styles taken from a sibling: %d\n", shared);
    }
    return true;
  }
  return false;
}

void BuildUntimed(dom::Element* element, ElementStyle& style, const std::string& pseudo);

void Build(dom::Element* element, ElementStyle& style, const std::string& pseudo) {
  static const bool debug = std::getenv("SOLAR_STYLE_DEBUG") != nullptr;
  if (!debug) {
    const bool was = style.built;
    BuildUntimed(element, style, pseudo);
    if (!was && pseudo.empty()) {
      const auto found = Cache().find(element);
      if (found != Cache().end()) {
        NoteCustomDeclarations(element, style, found->second);
        found->second.varSeen = g_var.clock;
      }
    }
    return;
  }
  static double ms = 0, sharedMs = 0;
  static long builds = 0, shares = 0;
  const bool was = style.built;
  const auto from = std::chrono::steady_clock::now();
  BuildUntimed(element, style, pseudo);
  if (!was && pseudo.empty()) {
    const auto found = Cache().find(element);
    if (found != Cache().end()) {
      NoteCustomDeclarations(element, style, found->second);
      found->second.varSeen = g_var.clock;
    }
  }
  if (was) return;
  const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
  ms += took;
  if (++builds % 3000 == 0) std::fprintf(stderr, "Build: %ld builds, %.0f ms (%.0f us each)\n", builds, ms, ms * 1000 / builds);
  (void)sharedMs;
  (void)shares;
}

uint64_t g_buildCount = 0, g_shareCount = 0;
}  // namespace
uint64_t BuildCountForDebug() { return g_buildCount; }
std::string ValidateStatsForDebug() {
  char buffer[300];
  std::snprintf(buffer, sizeof buffer, "validate rebuilds %llu soft %llu full %llu (not basic %llu, parent %llu, attr %llu, structure %llu, anim %llu, other %llu; soft by dirty %llu structure %llu state-or-has %llu)", (unsigned long long)g_vs[0], (unsigned long long)g_vs[1], (unsigned long long)g_vs[2], (unsigned long long)g_vs[3], (unsigned long long)g_vs[4], (unsigned long long)g_vs[5], (unsigned long long)g_vs[6], (unsigned long long)g_vs[7], (unsigned long long)g_vs[8], (unsigned long long)g_vs[9], (unsigned long long)g_vs[10], (unsigned long long)g_vs[11]);
  for (auto& v : g_vs) v = 0;
  return buffer;
}
namespace {
struct UserAgentCompiled {
  std::vector<style::CompiledSelector> selectors;
  std::vector<Specificity> specificities;
  std::shared_ptr<const style::Block> block;
};

const std::vector<UserAgentCompiled>& CompiledUserAgent() {
  static const std::vector<UserAgentCompiled> rules = [] {
    std::vector<UserAgentCompiled> out;
    for (const UserAgentRule& rule : UserAgentRules()) {
      UserAgentCompiled one;
      for (const ComplexSelector& selector : rule.selectors) {
        one.selectors.emplace_back(selector);
        one.specificities.push_back(SpecificityOf(selector));
      }
      one.block = style::Compile(rule.declarations);
      out.push_back(std::move(one));
    }
    return out;
  }();
  return rules;
}

// The same thing said: the property, its priority and the value as it would be written.
bool SameDeclared(const style::Declared& now, const DeclarationEntry& old) {
  if (now.important != old.important) return false;
  if (!old.pendingShorthand.empty()) return now.shorthand == style::PropertyIdOf(old.pendingShorthand.str()) && now.value.Text() == SerializeValue(ParseComponentValues(old.pendingText.str()));
  const std::string text = now.value.Text();
  return text == old.value || text == SerializeValue(ParseComponentValues(old.value));
}

// The new path as a whole: what reaches the element from its trees, the user agent's rules, its style attribute and hints, into the new cascade; and for each
// property the same has to win as in the old one.
const style::RuleSet* EngineRules(dom::Node* tree, bool host, Quanta::Context* ctx, const MediaEnvironment& media) {
  std::vector<CssStyleSheet*> sheets = SheetsOfTree(tree, ctx);
  // (Alternate sheets are off: those with a title that is not the preferred set's.)
  const dom::Document* document = tree->IsDocument() ? static_cast<const dom::Document*>(tree) : tree->nodeDocument;
  if (document && document->hasPreferredSheetSet) {
    std::erase_if(sheets, [&](const CssStyleSheet* sheet) { return sheet->hasTitle && sheet->ownerNode && sheet->title != document->preferredSheetSet; });
  }
  if (sheets.empty()) return nullptr;
  // (The set is made again when the rules may be others.)
  using Key = std::pair<std::vector<CssStyleSheet*>, bool>;
  static std::map<Key, std::pair<uint64_t, std::shared_ptr<style::RuleSet>>> sets;
  // The set a tree had last, and where it is kept among the sets.
  struct Last {
    Key key;
    std::shared_ptr<style::RuleSet> set;
    // What the set was made at, to tell that only sheets came after it (then they are added to it).
    uint64_t style = 0, author = 0;
    double width = 0, height = 0;
    std::string scheme, type;
  };
  static std::map<std::pair<dom::Node*, bool>, Last> latest;
  const auto made = [&](const Key& key, std::shared_ptr<style::RuleSet> set) {
    return Last{key, std::move(set), g_styleVersion, g_authorVersion, media.width, media.height, media.colorScheme, media.type};
  };
  // (The set is brought up to date when the rules may be others.)
  const uint64_t version = dom::SheetOwnersVersion() * 0x9E3779B97F4A7C15ull + (static_cast<uint64_t>(g_authorVersion) * 1000003 + g_styleVersion) * 1000003 + static_cast<uint64_t>(media.width * 8) * 31 + static_cast<uint64_t>(media.height * 8) + std::hash<std::string>()(media.colorScheme) + std::hash<std::string>()(media.type);
  // (Kept while a match goes on: one that is replaced may be in the middle of being matched against, as the question of a container brings layout about, which asks
  // for styles. Those are let go of later.)
  static std::deque<std::shared_ptr<style::RuleSet>> retired;
  while (!retired.empty() && !retired.front()->InUse()) retired.pop_front();
  const Key key{sheets, host};
  auto& entry = sets[key];
  Last& last = latest[{tree, host}];
  if (entry.second && entry.first == version) {
    if (last.set != entry.second) last = made(key, entry.second);
    return entry.second.get();
  }
  // (Most of the times the version moves, or a sheet comes to a tree, the rules are the ones there were, and some more.)
  const std::shared_ptr<style::RuleSet> had = entry.second ? entry.second : last.set;
  std::shared_ptr<style::RuleSet> set;
  if (had) {
    const auto old = last.set == had && last.key != key ? sets.find(last.key) : sets.end();
    const bool there = old != sets.end() && old->second.second == had;
    const long held = 1 + (entry.second == had) + (last.set == had) + there;
    const bool own = had.use_count() == held;
    // (Every change since it was made was a sheet that came with new rules only, after the ones it has, and the window is as it was.)
    const std::vector<CssStyleSheet*>& before = last.key.first;
    if (own && !had->InUse() && last.set == had && last.key.second == host && g_authorNonAdditive <= last.author && g_styleVersion - last.style == g_authorVersion - last.author &&
        last.width == media.width && last.height == media.height && last.scheme == media.colorScheme && last.type == media.type && before.size() < sheets.size() &&
        std::equal(before.begin(), before.end(), sheets.begin()) && had->Append({sheets.begin() + static_cast<std::ptrdiff_t>(before.size()), sheets.end()}, media)) {
      set = had;
    } else if (had->Refresh(sheets, media, own) != style::RuleSet::Update::Other) set = had;
    else if (had->InUse()) retired.push_back(had);
    // (The tree has another list of sheets now: what was kept for the one before goes, if no other tree has it.)
    if (own && there) sets.erase(old);
  }
  if (!set) set = std::make_shared<style::RuleSet>(sheets, media, host ? -1000 : style::kUnlayered, host ? -1000000 : 0);
  entry = {version, set};
  last = made(key, std::move(set));
  return entry.second.get();
}

// The engine of each document that has asked for one.
// The selectors of the user agent's rules by what an element must have, apart for elements and for pseudo-elements: (rule, selector) as one number.
struct UserAgentKeys {
  struct Index {
    std::unordered_map<std::string_view, std::vector<uint32_t>> byId, byClass, byName, byAttribute;
    std::vector<uint32_t> any;
  };
  static bool Indexed() {
    static const bool on = std::getenv("SOLAR_UA_ATTR_ANY") == nullptr;
    return on;
  }
  Index index[2];
  UserAgentKeys() {
    uint32_t rule = 0;
    for (const UserAgentRule& each : UserAgentRules()) {
      uint32_t selector = 0;
      for (const ComplexSelector& complex : each.selectors) {
        const SimpleSelector *id = nullptr, *klass = nullptr, *name = nullptr, *attribute = nullptr;
        bool pseudo = false;
        if (!complex.compounds.empty()) {
          for (const SimpleSelector& simple : complex.compounds.back().simples) {
            pseudo = pseudo || simple.kind == SimpleSelector::Kind::PseudoElement;
            if (simple.kind == SimpleSelector::Kind::Id) id = &simple;
            else if (simple.kind == SimpleSelector::Kind::Class) klass = &simple;
            else if (simple.kind == SimpleSelector::Kind::Type) name = &simple;
            else if (simple.kind == SimpleSelector::Kind::Attribute) attribute = &simple;
          }
        }
        const uint32_t at = (rule << 8) | selector++;
        Index& into = index[pseudo];
        if (id) into.byId[id->name.str()].push_back(at);
        else if (klass) into.byClass[klass->name.str()].push_back(at);
        else if (name) into.byName[name->name.str()].push_back(at);
        else if (attribute && Indexed()) {
          // (By the attribute's name, as RuleSet keeps them: an HTML element has its attributes' names in lower case, another as they were written. An element
          // with none of these attributes is not looked at for them: thirty-odd of the rules, [dir], [hidden], [popover] and the like, were tried on every element.)
          std::string lowered = attribute->name.str();
          for (char& c : lowered) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
          }
          into.byAttribute[dom::Name(lowered).str()].push_back(at);
          if (lowered != attribute->name.str()) into.byAttribute[attribute->name.str()].push_back(at);
        } else into.any.push_back(at);
      }
      ++rule;
    }
  }
  // The selectors that can be for the element, in the order of the rules. (Good until the next call.)
  // (Those of an element whose id and classes the rules do not name are those of its name: made once for each name. They were gathered and sorted twice for
  // every element that was matched, a list of a hundred and more.)
  const std::vector<uint32_t>& Candidates(const dom::Element* element, bool pseudo) const {
    const Index& from = index[pseudo];
    const style::ElementAtoms& atoms = style::AtomsOf(element);
    bool keyed = false;
    if (atoms.hasId && !from.byId.empty()) keyed = from.byId.count(atoms.Id()) != 0;
    if (!keyed && !from.byClass.empty()) {
      for (const style::ElementAtoms::Class& c : atoms.List()) {
        if (from.byClass.count(atoms.Classes().substr(c.start, c.length))) {
          keyed = true;
          break;
        }
      }
    }
    if (!keyed && !from.byAttribute.empty()) {
      for (const dom::Attr* attribute : element->AttributesInView()) {
        if (from.byAttribute.count(attribute->localName.str())) {
          keyed = true;
          break;
        }
      }
    }
    const auto take = [&](std::vector<uint32_t>& out, const std::unordered_map<std::string_view, std::vector<uint32_t>>& map, std::string_view key) {
      const auto found = map.find(key);
      if (found != map.end()) out.insert(out.end(), found->second.begin(), found->second.end());
    };
    const auto finish = [](std::vector<uint32_t>& out) {
      std::sort(out.begin(), out.end());
      out.erase(std::unique(out.begin(), out.end()), out.end());
    };
    if (!keyed) {
      auto [at, fresh] = byNameDone_[pseudo].try_emplace(&element->localName.str());
      if (fresh) {
        at->second = from.any;
        take(at->second, from.byName, element->localName.str());
        finish(at->second);
      }
      return at->second;
    }
    std::vector<uint32_t>& out = scratch_;
    out = from.any;
    if (atoms.hasId) take(out, from.byId, atoms.Id());
    for (const style::ElementAtoms::Class& c : atoms.List()) take(out, from.byClass, atoms.Classes().substr(c.start, c.length));
    take(out, from.byName, element->localName.str());
    if (!from.byAttribute.empty()) {
      for (const dom::Attr* attribute : element->AttributesInView()) take(out, from.byAttribute, attribute->localName.str());
    }
    finish(out);
    return out;
  }

 private:
  mutable std::unordered_map<const std::string*, std::vector<uint32_t>> byNameDone_[2];  // by the interned name of the element
  mutable std::vector<uint32_t> scratch_;
};

// The new engine answers for the old one, unless SOLAR_STYLE_OLD is set.
bool NewEngine() {
  static const bool on = std::getenv("SOLAR_STYLE_OLD") == nullptr;
  return on;
}
bool g_engineAsking = false;  // (the engine's own questions of the containers come back to it)

std::map<const dom::Document*, std::unique_ptr<style::Engine>>& DocumentEngines() {
  static std::map<const dom::Document*, std::unique_ptr<style::Engine>> engines;
  return engines;
}
// (The engine last asked for, and its document: a style is asked for several times for each element, and nearly always of one document. Let go with the document.)
const dom::Document* g_lastEngineDocument = nullptr;
style::Engine* g_lastEngine = nullptr;

style::Engine& DocumentEngine(dom::Element* element) {
  static const bool hooked = [] {
    dom::g_changeHook = [](dom::Node* node, uint8_t flags) {
      for (auto& [document, engine] : DocumentEngines()) {
        if (node->nodeDocument == document || node == document) engine->Changed(node, flags);
      }
    };
    dom::g_commitHook = [](bool viewChanged) {
      for (auto& [document, engine] : DocumentEngines()) engine->Committed(viewChanged);
    };
    dom::g_insertHook = [](dom::Node* node) {
      for (auto& [document, engine] : DocumentEngines()) {
        if (node->nodeDocument == document) engine->Inserted(node);
      }
    };
    return true;
  }();
  (void)hooked;
  dom::Document* document = element->nodeDocument;
  if (document == g_lastEngineDocument && g_lastEngine) return *g_lastEngine;
  std::unique_ptr<style::Engine>& engine = DocumentEngines()[document];
  if (engine) {
    g_lastEngineDocument = document;
    g_lastEngine = engine.get();
    return *engine;
  }
  static const std::shared_ptr<const style::Block> hidden = style::Compile({DeclarationEntry{"display", "none", true, "", "", dom::Name()}});
  style::Sources sources;
  sources.quirks = document->mode == dom::Document::Mode::Quirks;
  sources.rules = [document](dom::Node* tree, bool host) { return EngineRules(tree, host, document->context, EnvironmentFor(document)); };
  sources.agent = [](const dom::Element* element, const MatchContext& context, const std::function<void(const style::Block&, Specificity)>& add) {
    static const UserAgentKeys keys;
    const std::vector<UserAgentCompiled>& rules = CompiledUserAgent();
    const std::vector<uint32_t>& candidates = keys.Candidates(element, context.pseudoElement != nullptr);
    for (size_t i = 0; i < candidates.size();) {
      const uint32_t number = candidates[i] >> 8;
      const UserAgentCompiled& rule = rules[number];
      Specificity best;
      bool matched = false;
      for (; i < candidates.size() && candidates[i] >> 8 == number; ++i) {
        const uint32_t selector = candidates[i] & 0xFF;
        if (!rule.selectors[selector].Matches(element, context)) continue;
        if (!matched || best < rule.specificities[selector]) best = rule.specificities[selector];
        matched = true;
      }
      if (matched) add(*rule.block, best);
    }
    if (!context.pseudoElement && HiddenByBlocker(const_cast<dom::Element*>(element), context)) add(*hidden, Specificity{});
  };
  sources.agentState = [](const dom::Element* element, std::vector<uint8_t>& out) {
    static const UserAgentKeys keys;
    const std::vector<UserAgentCompiled>& rules = CompiledUserAgent();
    const MatchContext context;
    for (const uint32_t at : keys.Candidates(element, false)) {
      const style::CompiledSelector& selector = rules[at >> 8].selectors[at & 0xFF];
      if (!selector.Pure()) out.push_back(selector.Matches(element, context));
    }
    out.push_back(HiddenByBlocker(const_cast<dom::Element*>(element), context) ? 2 : 3);
  };
  sources.agentLooksAt = [](std::string_view name) {
    static const std::unordered_set<std::string> names = [] {
      std::unordered_set<std::string> out;
      std::function<void(const ComplexSelector&)> walk = [&](const ComplexSelector& selector) {
        for (const CompoundSelector& compound : selector.compounds) {
          for (const SimpleSelector& simple : compound.simples) {
            if (simple.kind == SimpleSelector::Kind::Attribute) {
              std::string lowered(simple.name.str());
              for (char& c : lowered) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
              out.insert(std::move(lowered));
            }
            if (simple.list) for (const ComplexSelector& each : *simple.list) walk(each);
          }
        }
      };
      for (const UserAgentRule& rule : UserAgentRules()) for (const ComplexSelector& selector : rule.selectors) walk(selector);
      return out;
    }();
    return names.count(std::string(name)) != 0;
  };
  sources.container = [document](dom::Element* element, const CssRule& rule, bool pseudoElement) {
    Quanta::Context* asking = g_activeContext ? g_activeContext : document->context;
    // (What the old engine notes where it meets a query: layout is brought up to date for the documents that have them, and again for those that asked.)
    document->containerQueriesSeen = true;
    g_anyContainerQueries = true;
    if (!g_styleContainerQueries && rule.prelude().find("tyle(") != std::string::npos) g_styleContainerQueries = true;
    NoteUsesContainer(element, asking != nullptr);
    return asking && ContainerRuleMatches(*asking, element, pseudoElement, rule.prelude());
  };
  sources.styleParent = [](dom::Element* element) { return StyleParentOf(element); };
  sources.agentGivesContent = [](const dom::Element* element) {
    static const UserAgentKeys keys;
    // (Which rules of the sheet give content, found once: each element asked went through the declarations of each rule it may match, twice for each restyle.)
    static const std::vector<char> givesContent = [] {
      std::vector<char> out;
      for (const UserAgentRule& rule : UserAgentRules()) out.push_back(std::any_of(rule.declarations.begin(), rule.declarations.end(), [](const DeclarationEntry& entry) { return entry.name == "content"; }));
      return out;
    }();
    // (The sheet gives no pseudo-element content at all: no element need be looked up in it.)
    static const bool none = std::none_of(givesContent.begin(), givesContent.end(), [](char c) { return c != 0; });
    if (none) return false;
    for (const uint32_t at : keys.Candidates(element, true)) {
      if (givesContent[at >> 8]) return true;
    }
    return false;
  };
  sources.containerSize = [document](dom::Element* element, bool pseudoElement, double& width, double& height, bool& vertical) {
    Quanta::Context* asking = g_activeContext ? g_activeContext : document->context;
    document->containerQueriesSeen = true;
    g_anyContainerQueries = true;
    NoteUsesContainer(element, asking != nullptr);
    return asking && NearestContainerSize(*asking, element, pseudoElement, width, height, vertical);
  };
  sources.environment = [document](style::Environment& out) {
    const MediaEnvironment media = EnvironmentFor(document);
    out.viewportWidth = media.width;
    out.viewportHeight = media.height;
    // (The room the scrollbars and the gutter of the viewport take is not for the lengths in viewport units: what the root and the body say of them is read from the engine's styles.)
    if (const auto engine = DocumentEngines().find(document); engine != DocumentEngines().end()) {
      style::Engine& own = *engine->second;
      double horizontal = 0;
      const double vertical = ViewportScrollbarsUncached(document, [&](dom::Element* e, const char* name) {
        const std::optional<style::Value> value = own.StyleOf(e)->Get(style::PropertyIdOf(name));
        return value ? value->Text() : std::string();
      }, horizontal, nullptr);
      out.viewportWidth -= vertical;
      out.viewportHeight -= horizontal;
    }
    // (The list is made once for each change of the rules: it walks every sheet.)
    static std::map<const dom::Document*, std::pair<uint64_t, std::shared_ptr<const std::map<std::string, RegisteredProperty>>>> lists;
    auto& entry = lists[document];
    const uint64_t version = static_cast<uint64_t>(g_authorVersion) * 1000003 + g_styleVersion;
    if (entry.first != version) {
      const std::map<std::string, RegisteredProperty> fromSheets = RegisteredFromSheets(document);
      auto made = std::make_shared<std::map<std::string, RegisteredProperty>>();
      for (const std::string& name : ApiRegisteredNames(document)) {
        if (std::optional<RegisteredProperty> property = LookupRegistered(document, name, &fromSheets)) made->emplace(name, std::move(*property));
      }
      for (const auto& [name, property] : fromSheets) made->emplace(name, property);
      entry = {version, made->empty() ? nullptr : std::move(made)};
    }
    out.registered = entry.second;
    out.prefersDark = CurrentMediaEnvironment().colorScheme == "dark";
    out.metaScheme.clear();
    dom::Element* root = document->DocumentElement();
    for (dom::Node* head = root ? root->firstChild : nullptr; head && out.metaScheme.empty(); head = head->nextSibling) {
      if (!head->IsElement() || !static_cast<dom::Element*>(head)->IsHtml("head")) continue;
      for (dom::Node* child = head->firstChild; child && out.metaScheme.empty(); child = child->nextSibling) {
        if (!child->IsElement() || !static_cast<dom::Element*>(child)->IsHtml("meta")) continue;
        std::string name = dom::GetAttribute(static_cast<const dom::Element*>(child), "name").value_or("");
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (name == "color-scheme") out.metaScheme = dom::GetAttribute(static_cast<const dom::Element*>(child), "content").value_or("");
      }
    }
  };
  sources.version = [document] {
    const auto of = [](const MediaEnvironment& media, uint64_t strings) {
      return dom::SheetOwnersVersion() * 0x9E3779B97F4A7C15ull + (((static_cast<uint64_t>(g_authorVersion) * 1000003 + g_styleVersion) * 1000003 + g_containerEpoch) * 1000003 + static_cast<uint64_t>(media.width * 8)) * 1000003 + static_cast<uint64_t>(media.height * 8) + strings;
    };
    const auto stringsOf = [](const MediaEnvironment& media) -> uint64_t { return std::hash<std::string>()(media.colorScheme) + std::hash<std::string>()(media.type); };
    // (Asked at every style asked for: the environment of a document that is not a frame's is the current one, not a copy of it.)
    const dom::Element* frame = document->frameElement;
    if (!frame || !frame->nodeDocument || !frame->nodeDocument->context || frame->nodeDocument == document) {
      // (What its strings come to is kept while it is the environment it was: they were hashed again for every style asked for.)
      static uint64_t generation = 0, strings = 0;
      const MediaEnvironment& current = CurrentMediaEnvironment();
      if (generation != CurrentMediaEnvironmentGeneration()) {
        generation = CurrentMediaEnvironmentGeneration();
        strings = stringsOf(current);
      }
      return of(current, strings);
    }
    const MediaEnvironment environment = EnvironmentFor(document);
    return of(environment, stringsOf(environment));
  };
  sources.page = [document]() -> const std::string& { return document->url; };
  engine = std::make_unique<style::Engine>(std::move(sources));
  return *engine;
}

void VerifyCascade(dom::Element* element, const MatchContext& context, bool starting, const Cascade& old) {
  static long checked = 0, differ = 0;
  if (!element->nodeDocument) return;
  style::Engine& engine = DocumentEngine(element);
  // (A document that is not drawn has no one to tell its engine of what the rules are: nothing is kept for it.)
  std::shared_ptr<const style::ComputedStyle> computed;
  if (!starting && !context.pseudoElement && InDocumentTree(element)) {
    static long asks = 0;
    computed = engine.StyleOf(element);
    // (SOLAR_STYLE_SWEEP) Every so often the whole document is asked for: how much of it the changes since the last time left stale.
    static const bool sweeping = std::getenv("SOLAR_STYLE_SWEEP") != nullptr;
    if (sweeping && ++asks % 500 == 0) {
      static unsigned long long swept = 0, rematched = 0, sweeps = 0;
      const unsigned long long before = engine.matches;
      for (dom::Node* node = element->nodeDocument; node; node = node->NextInTree(element->nodeDocument)) {
        if (dom::Element* each = dom::AsElement(node)) {
          engine.StyleOf(each);
          ++swept;
        }
      }
      rematched += engine.matches - before;
      if (++sweeps % 10 == 0) std::fprintf(stderr, "STYLEVERIFY engine swept %llu elements, matched again %llu, everything %llu\n", swept, rematched, static_cast<unsigned long long>(engine.everything));
    }
  } else {
    computed = engine.Match(element, context, nullptr, nullptr, starting);
  }
  const auto winnerOf = [&](style::PropertyId property) -> const style::Declared* {
    const auto& winners = computed->Winners();
    const auto at = std::lower_bound(winners.begin(), winners.end(), property, [](const style::Won& w, style::PropertyId p) { return w.property < p; });
    return at != winners.end() && at->property == property ? at->declared : nullptr;
  };
  const auto customOf = [&](const std::string& name) -> const style::CustomDeclared* {
    const auto& custom = computed->CustomWinners();
    const auto at = std::lower_bound(custom.begin(), custom.end(), name, [](const style::CustomDeclared& c, const std::string& n) { return c.name < n; });
    return at != custom.end() && at->name == name ? &*at : nullptr;
  };
  ++checked;
  for (const auto& [name, winner] : old) {
    if (!winner.entry) continue;
    const std::string text(name);
    bool same = true;
    std::string mine = "(none)";
    if (text.starts_with("--")) {
      const style::CustomDeclared* now = customOf(text);
      same = now && now->important == winner.entry->important && SerializeValue(*now->tokens) == SerializeValue(ParseComponentValues(winner.entry->value));
      if (now) mine = SerializeValue(*now->tokens);
    } else {
      const style::PropertyId property = style::PropertyIdOf(name);
      if (property == style::kNoProperty) continue;
      const style::Declared* now = winnerOf(property);
      same = now && SameDeclared(*now, *winner.entry);
      if (now) mine = now->value.Text();
    }
    if (!same && ++differ <= 20) std::fprintf(stderr, "STYLEVERIFY path <%s> %s: old \"%.80s\"%s, new \"%.80s\"\n", element->localName.c_str(), text.c_str(), winner.entry->value.c_str(), winner.entry->important ? " !important" : (winner.author ? " author" : " ua"), mine.c_str());
  }
  for (size_t i = 0; i < css::kPropertyDefinitionCount; ++i) {
    const style::Declared* now = winnerOf(static_cast<style::PropertyId>(i));
    if (!now) continue;
    const std::string name = css::kPropertyDefinitions[i].name;
    bool there = false;
    for (const auto& [other, winner] : old) there = there || (winner.entry && (other == name || style::PropertyIdOf(other) == static_cast<style::PropertyId>(i)));
    if (!there && ++differ <= 20) std::fprintf(stderr, "STYLEVERIFY path <%s> %s: old (none), new \"%.80s\"\n", element->localName.c_str(), name.c_str(), now->value.Text().c_str());
  }
  if (checked % 5000 == 0) std::fprintf(stderr, "STYLEVERIFY paths checked %ld, differ %ld\n", checked, differ);
}

void VerifyComputed(dom::Element* element, const std::string& property, const std::string& expected) {
  static long checked = 0, unknown = 0, differ = 0;
  static std::map<std::string, std::pair<long, std::string>> differing, unknowns;
  static bool asking = false;  // (the engine's own questions of the containers come back here)
  if (asking || !element->nodeDocument || !InDocumentTree(element)) return;
  asking = true;
  const std::shared_ptr<const style::ComputedStyle> mine = DocumentEngine(element).StyleOf(element);
  asking = false;
  const style::PropertyId id = style::PropertyIdOf(property);
  if (id == style::kNoProperty || !style::Definition(id).longhands.empty() || property != style::Definition(id).name) return;
  ++checked;
  const std::optional<style::Value> now = mine->Get(id);
  if (!now) {
    ++unknown;
    ++unknowns[property].first;
    unknowns[property].second = mine->Declaration(id);
  } else if (now->Text() != expected) {
    // (The first of them as they come: a short page never gets to the summary.)
    if (++differ <= 6) std::fprintf(stderr, "STYLEVERIFY value <%s> %s: old \"%.60s\", new \"%.60s\"\n", element->localName.c_str(), property.c_str(), expected.c_str(), now->Text().c_str());
    auto& entry = differing[property];
    ++entry.first;
    entry.second = "<" + std::string(element->localName) + "> old \"" + expected.substr(0, 40) + "\" new \"" + now->Text().substr(0, 40) + "\"";
  }
  if (checked % 20000 == 0) {
    std::fprintf(stderr, "STYLEVERIFY computed checked %ld, not yet %ld, differ %ld\n", checked, unknown, differ);
    const auto top = [](const char* what, const std::map<std::string, std::pair<long, std::string>>& map) {
      std::vector<std::pair<long, std::string>> sorted;
      for (const auto& e : map) sorted.push_back({e.second.first, e.first + " " + e.second.second});
      std::sort(sorted.rbegin(), sorted.rend());
      for (size_t i = 0; i < sorted.size() && i < 25; ++i) std::fprintf(stderr, "STYLEVERIFY %s %ld %s\n", what, sorted[i].first, sorted[i].second.c_str());
    };
    top("differs", differing);
    top("unknown", unknowns);
  }
}

void BuildUntimed(dom::Element* element, ElementStyle& style, const std::string& pseudo) {
  if (style.built) return;
  style.built = true;
  ++g_buildCount;
  if (pseudo.empty() && ShareFromSibling(element, style)) { ++g_shareCount; return; }
  const HasUse hasOfOuter = TakeHasUse();  // (another style may be under way, which asked for this one)
  const dom::Element* subjectOfOuter = SetHasSubject(element);
  static const bool verifyCascade = std::getenv("SOLAR_STYLE_VERIFY") != nullptr;
  dom::Node* root = dom::ShadowIncludingRoot(element);
  MatchContext matchContext;
  matchContext.pseudoElement = pseudo.empty() ? nullptr : &pseudo;
  Gatherer gatherer{element, matchContext, style.cascade};
  gatherer.startingMode = StartingStyleFor(element, pseudo);
  // The user agent's rules first, then the author's.
  const std::vector<UserAgentRule>& uaRules = UserAgentRules();
  std::vector<uint32_t> uaPositions;
  if (gatherer.keys.usable) {
    const UserAgentIndex& index = UaIndex();
    uaPositions = index.always;
    const uint64_t marker = PseudoMarker(matchContext.pseudoElement);
    const auto take = [&](uint64_t key) {
      const auto found = index.buckets.find(key);
      if (found != index.buckets.end()) uaPositions.insert(uaPositions.end(), found->second.begin(), found->second.end());
    };
    for (uint64_t key : gatherer.keys.keys) take(key ^ marker);
    if (marker) take(marker);
    std::sort(uaPositions.begin(), uaPositions.end());
    uaPositions.erase(std::unique(uaPositions.begin(), uaPositions.end()), uaPositions.end());
  } else {
    for (uint32_t i = 0; i < uaRules.size(); ++i) uaPositions.push_back(i);
  }
  for (const uint32_t position : uaPositions) {
    const UserAgentRule& rule = uaRules[position];
    Specificity best;
    bool matched = false;
    for (const ComplexSelector& selector : rule.selectors) {
      if (MatchesComplex(selector, element, gatherer.matchContext)) {
        const Specificity s = SpecificityOf(selector);
        if (!matched || best < s) best = s;
        matched = true;
      }
    }
    if (matched) {
      ++gatherer.ruleSerial;
      for (const DeclarationEntry& entry : rule.declarations) gatherer.Offer(entry, false, false, kUnlayered, best);
    }
  }
  // What the content blocker hides (the lists' cosmetic rules): important, and of the user agent, so no rule of the page wins over it.
  if (pseudo.empty() && HiddenByBlocker(element, gatherer.matchContext)) {
    static const DeclarationEntry hidden{"display", "none", true, "", "", dom::Name()};
    ++gatherer.ruleSerial;
    gatherer.Offer(hidden, false, false, kUnlayered, Specificity{});
  }
  // The presentational hints (width, bgcolor, align, cellpadding, the size of a font...): declarations of no weight, below every layer.
  if (pseudo.empty() && (element->IsHtml() || element->namespaceUri == dom::kSvgNamespace)) {
    std::vector<DeclarationEntry> hints = PresentationalHints(element);
    if (!hints.empty()) {
      style.storage.push_back(std::move(hints));
      ++gatherer.ruleSerial;
      for (const DeclarationEntry& entry : style.storage.back()) gatherer.Offer(entry, true, false, -1000000, Specificity{});
    }
  }
  // The tree the element is in: a shadow tree's elements are styled by that tree's sheets (and the document's own are not for
  // them). The root of the element's own tree is not the document's when it is in a shadow tree.
  dom::Node* treeRoot = element;
  while (dom::ParentOf(treeRoot)) treeRoot = dom::ParentOf(treeRoot);
  if (treeRoot && (treeRoot->IsDocument() || treeRoot->IsFragment())) {
    if (treeRoot->IsFragment() && static_cast<dom::DocumentFragment*>(treeRoot)->isShadowRoot) gatherer.matchContext.host = static_cast<dom::DocumentFragment*>(treeRoot)->host;
    const std::shared_ptr<const std::vector<CssStyleSheet*>> allSheets = SheetsOfTreeShared(treeRoot, element->nodeDocument ? element->nodeDocument->context : nullptr);
    std::vector<CssStyleSheet*> preferredOnly;
    const std::vector<CssStyleSheet*>* sheetsPointer = allSheets.get();
    // The preferred set is named by the first sheet with a title that was on; sheets with another title are alternates, and off.
    if (element->nodeDocument && element->nodeDocument->hasPreferredSheetSet) {
      const std::string& preferred = element->nodeDocument->preferredSheetSet;
      preferredOnly = *allSheets;
      preferredOnly.erase(std::remove_if(preferredOnly.begin(), preferredOnly.end(), [&](const CssStyleSheet* sheet) { return sheet->hasTitle && sheet->ownerNode && sheet->title != preferred; }), preferredOnly.end());
      sheetsPointer = &preferredOnly;
    }
    const std::vector<CssStyleSheet*>& sheets = *sheetsPointer;
    // The layers there are, and their order, are the same for every element of the tree (unless a container query decides on them): they are worked out once.
    // (Kept by what they are made from, the sheets and the media, and not by the tree: a page of components has hundreds of shadow trees with the same few
    // sheets, which would each have its own and push the others out.)
    static std::unordered_map<uint64_t, std::shared_ptr<const std::map<std::string, int>>> snapshots;
    const bool shareable = true;  // (the layers a container query holds are all taken into account when they are collected)
    uint64_t snapshotVersion = static_cast<uint64_t>(g_authorVersion) * 1000003 + SheetsSignature(sheets);  // (the rules, not the tree: a page that is being built has them listed once for each sheet)
    {
      const MediaEnvironment& m = gatherer.media;
      snapshotVersion = (snapshotVersion * 31 + static_cast<uint64_t>(m.width * 8)) * 31 + static_cast<uint64_t>(m.height * 8);
      snapshotVersion = (snapshotVersion * 31 + static_cast<uint64_t>(m.resolution * 100)) * 31 + std::hash<std::string>()(m.colorScheme) + std::hash<std::string>()(m.type);
      snapshotVersion = (snapshotVersion * 31 + static_cast<uint64_t>(m.deviceWidth)) * 31 + static_cast<uint64_t>(m.deviceHeight);
    }
    auto snapshot = snapshots.find(snapshotVersion);
    if (shareable && snapshot != snapshots.end()) {
      gatherer.sharedRank = snapshot->second;
      gatherer.anonymousLayers = 0;
    } else {
      gatherer.collecting = true;
      for (CssStyleSheet* sheet : sheets) {
        if (sheet->disabled || !MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), gatherer.media)) continue;
        gatherer.Rules(sheet->rules, kUnlayered);
      }
      gatherer.RankLayers();
      if (shareable) {
        if (snapshots.size() > 256) snapshots.clear();
        snapshots[snapshotVersion] = std::make_shared<const std::map<std::string, int>>(gatherer.layerRank);
      }
    }
    gatherer.collecting = false;
    // The rules, with the conditions of their groups settled, are listed once for the sheets (until their rules or the environment change): an element
    // reads the ones of its own keys off one index.
    static std::unordered_map<uint64_t, std::shared_ptr<const FlatList>> flats;  // (null: the rules cannot be listed)
    std::shared_ptr<const FlatList> flat;
    if (shareable && !gatherer.startingMode && !NoFlatRules()) {
      auto entry = flats.find(snapshotVersion);
      if (entry == flats.end()) {
        auto list = std::make_shared<FlatList>();
        bool unsafe = false;
        gatherer.anonymousLayers = 0;
        for (CssStyleSheet* sheet : sheets) {
          if (sheet->disabled || !MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), gatherer.media)) continue;
          gatherer.Flatten(sheet->rules, kUnlayered, *list, unsafe);
        }
        gatherer.anonymousLayers = 0;
        gatherer.layerPath.clear();
        if (!unsafe) {
          BuildFlatIndex(list->rules, list->index);
          list->ancestorKey1.assign(list->rules.size(), 0);
          list->ancestorKey2.assign(list->rules.size(), 0);
          for (size_t i = 0; i < list->rules.size(); ++i) {
            CssRule* rule = list->rules[i];
            if (rule->kind != RuleKind::Style || !rule->selectors || !rule->style || !rule->rules.empty() || rule->selectors->size() != 1) continue;
            if (rule->quickState() == 0) WorkOutQuickKeys(*rule);
            if (rule->quickAncestors().size() != 1 || rule->quickAncestors()[0].empty()) continue;
            list->ancestorKey1[i] = rule->quickAncestors()[0][0];
            if (rule->quickAncestors()[0].size() > 1) list->ancestorKey2[i] = rule->quickAncestors()[0][1];
          }
          list->altOf.assign(list->rules.size(), 0);
          for (size_t i = 0; i < list->rules.size(); ++i) {
            CssRule* rule = list->rules[i];
            if (rule->kind != RuleKind::Style || !rule->selectors || !rule->style || !rule->rules.empty() || rule->selectors->size() < 2) continue;
            if (rule->quickState() == 0) WorkOutQuickKeys(*rule);
            if (rule->quickAncestors().size() != rule->selectors->size()) continue;
            std::vector<std::pair<uint64_t, uint64_t>> alternatives;
            bool all = true;
            for (const std::vector<uint64_t>& keys : rule->quickAncestors()) {
              if (keys.empty()) { all = false; break; }
              alternatives.push_back({keys[0], keys.size() > 1 ? keys[1] : 0});
            }
            if (!all) continue;
            list->alts.push_back(std::move(alternatives));
            list->altOf[i] = static_cast<uint32_t>(list->alts.size());
          }
        }
        if (flats.size() > 256) flats.clear();
        entry = flats.insert_or_assign(snapshotVersion, unsafe ? nullptr : std::shared_ptr<const FlatList>(list)).first;
      }
      flat = entry->second;
    }
    if (flat) {
      gatherer.FlatRules(*flat);
    } else {
      for (CssStyleSheet* sheet : sheets) {
        if (sheet->disabled || !MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), gatherer.media)) continue;
        gatherer.Rules(sheet->rules, kUnlayered);
      }
    }
  }
  // A shadow host also takes the :host rules of its shadow tree, below the rules of the tree it is in.
  if (element->ShadowRootInView() && pseudo.empty()) {
    Gatherer inner{element, gatherer.matchContext, style.cascade};
    inner.startingMode = gatherer.startingMode;
    inner.matchContext.host = element;
    inner.order = gatherer.order;
    inner.ruleSerial = gatherer.ruleSerial + 1000000;
    const std::vector<CssStyleSheet*> sheets = SheetsOfTree(element->ShadowRootInView(), element->nodeDocument ? element->nodeDocument->context : nullptr);
    inner.hostScoped = true;
    inner.layerBase = -1000000;
    inner.collecting = true;
    for (CssStyleSheet* sheet : sheets) {
      if (sheet->disabled || !MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), inner.media)) continue;
      inner.Rules(sheet->rules, -1000);
    }
    inner.RankLayers();
    inner.collecting = false;
    for (CssStyleSheet* sheet : sheets) {
      if (sheet->disabled || !MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), inner.media)) continue;
      inner.Rules(sheet->rules, -1000);
    }
  }
  if (pseudo.empty()) {
    const auto runSheets = [&](Gatherer& g, dom::Node* tree) {
      const std::vector<CssStyleSheet*> sheets = SheetsOfTree(tree, element->nodeDocument ? element->nodeDocument->context : nullptr);
      g.order = gatherer.order;
      g.ruleSerial = gatherer.ruleSerial + 2000000;
      // What the rules of a tree for ::slotted() and ::part() are, and the layers of it, are the same for every element that asks (the other rules are for none of
      // them): they are worked out once for the tree and the way it is asked.
      struct Special {
        std::shared_ptr<const std::map<std::string, int>> rank;
        std::shared_ptr<const FlatList> list;
      };
      static std::map<std::pair<uint64_t, int>, Special> specials;
      uint64_t version = static_cast<uint64_t>(g_authorVersion) * 1000003 + SheetsSignature(sheets);
      {
        const MediaEnvironment& m = g.media;
        version = (version * 31 + static_cast<uint64_t>(m.width * 8)) * 31 + static_cast<uint64_t>(m.height * 8);
        version = (version * 31 + static_cast<uint64_t>(m.resolution * 100)) * 31 + std::hash<std::string>()(m.colorScheme) + std::hash<std::string>()(m.type);
        version = (version * 31 + static_cast<uint64_t>(m.deviceWidth)) * 31 + static_cast<uint64_t>(m.deviceHeight);
      }
      const auto key = std::make_pair(version, static_cast<int>(g.mode));
      auto found = specials.find(key);
      if (found == specials.end()) {
        Special made;
        g.collecting = true;
        for (CssStyleSheet* sheet : sheets) {
          if (sheet->disabled || !MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), g.media)) continue;
          g.Rules(sheet->rules, kUnlayered);
        }
        g.RankLayers();
        g.collecting = false;
        made.rank = std::make_shared<const std::map<std::string, int>>(g.layerRank);
        auto list = std::make_shared<FlatList>();
        bool unsafe = false;
        g.anonymousLayers = 0;
        for (CssStyleSheet* sheet : sheets) {
          if (sheet->disabled || !MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), g.media)) continue;
          g.Flatten(sheet->rules, kUnlayered, *list, unsafe, true);
        }
        g.layerPath.clear();
        if (!unsafe) made.list = list;
        if (specials.size() > 256) specials.clear();
        found = specials.insert_or_assign(key, std::move(made)).first;
      }
      if (found->second.list) {
        g.sharedRank = found->second.rank;
        g.anonymousLayers = 0;
        g.EveryRule(*found->second.list);
      } else {
        g.collecting = true;
        for (CssStyleSheet* sheet : sheets) {
          if (sheet->disabled || !MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), g.media)) continue;
          g.Rules(sheet->rules, kUnlayered);
        }
        g.RankLayers();
        g.collecting = false;
        for (CssStyleSheet* sheet : sheets) {
          if (sheet->disabled || !MediaListMatches(sheet->media ? sheet->media->queries : std::vector<std::string>(), g.media)) continue;
          g.Rules(sheet->rules, kUnlayered);
        }
      }
      gatherer.order = std::max(gatherer.order, g.order);
      gatherer.ruleSerial = std::max(gatherer.ruleSerial, g.ruleSerial);
    };
    // ::slotted() rules of the trees of the slots the element is assigned to.
    for (const dom::Element* slot = dom::AssignedSlotOf(element); slot; slot = dom::AssignedSlotOf(slot)) {
      dom::Node* slotRoot = const_cast<dom::Element*>(slot);
      while (dom::ParentOf(slotRoot)) slotRoot = dom::ParentOf(slotRoot);
      if (!slotRoot->IsFragment() || !static_cast<dom::DocumentFragment*>(slotRoot)->isShadowRoot) break;
      Gatherer g{element, gatherer.matchContext, style.cascade};
      g.mode = Gatherer::Mode::Slotted;
      g.slot = slot;
      g.contextRank = -1;
      g.matchContext.host = static_cast<dom::DocumentFragment*>(slotRoot)->host;
      runSheets(g, slotRoot);
    }
    // ::part() rules of the trees around the shadow host whose tree the element is in.
    if (treeRoot && treeRoot->IsFragment() && static_cast<dom::DocumentFragment*>(treeRoot)->isShadowRoot) {
      std::vector<std::string> names;
      if (const dom::Attr* part = element->FindAttribute("part")) names = SplitWords(part->Value());
      const dom::Element* host = static_cast<dom::DocumentFragment*>(treeRoot)->host;
      int rank = 1;
      while (host && !names.empty()) {
        dom::Node* outer = const_cast<dom::Element*>(host);
        while (dom::ParentOf(outer)) outer = dom::ParentOf(outer);
        if (outer->IsDocument() || outer->IsFragment()) {
          Gatherer g{element, gatherer.matchContext, style.cascade};
          g.mode = Gatherer::Mode::Part;
          g.partHost = host;
          g.partNames = names;
          g.contextRank = rank++;
          g.matchContext.host = outer->IsFragment() && static_cast<dom::DocumentFragment*>(outer)->isShadowRoot ? static_cast<dom::DocumentFragment*>(outer)->host : nullptr;
          runSheets(g, outer);
        }
        // exportparts="inner: outer, ..." lets the names go on to the tree around that one.
        if (!outer->IsFragment() || !static_cast<dom::DocumentFragment*>(outer)->isShadowRoot) break;
        std::vector<std::string> exported;
        if (const dom::Attr* attr = host->FindAttribute("exportparts")) {
          std::string current;
          std::vector<std::string> pieces;
          for (char c : attr->Value()) {
            if (c == ',') { pieces.push_back(current); current.clear(); } else current += c;
          }
          pieces.push_back(current);
          for (const std::string& piece : pieces) {
            const size_t colon = piece.find(':');
            const std::vector<std::string> inner = SplitWords(colon == std::string::npos ? piece : piece.substr(0, colon));
            const std::vector<std::string> outerName = SplitWords(colon == std::string::npos ? piece : piece.substr(colon + 1));
            if (inner.empty() || outerName.empty()) continue;
            if (std::find(names.begin(), names.end(), inner[0]) != names.end()) exported.push_back(outerName[0]);
          }
        }
        names = exported;
        host = static_cast<dom::DocumentFragment*>(outer)->host;
      }
    }
  }
  // The style attribute (a pseudo-element has none).
  if (const dom::Attr* attribute = pseudo.empty() ? element->FindAttribute("", "style") : nullptr) {
    // (The same text is parsed once: a page puts the same style attribute on many elements, and a style made again reads it again.)
    const std::string base = element->nodeDocument ? dom::DocumentBaseUri(element->nodeDocument) : "";
    static std::unordered_map<std::string, std::vector<DeclarationEntry>> parsed;
    const std::string key = base + '\x01' + attribute->Value();
    auto found = parsed.find(key);
    if (found == parsed.end()) {
      SetValueBaseUrl(base);
      std::vector<DeclarationEntry> entries = ParseDeclarationList(attribute->Value());
      SetValueBaseUrl("");
      if (parsed.size() > 20000) parsed.clear();
      found = parsed.emplace(key, std::move(entries)).first;
    }
    style.storage.push_back(found->second);
    ++gatherer.ruleSerial;
    for (const DeclarationEntry& entry : style.storage.back()) gatherer.Offer(entry, true, true, kUnlayered, Specificity{});
  }
  style.has = TakeHasUse();
  SetHasSubject(subjectOfOuter);
  MergeHasUse(hasOfOuter);
  RollBack(style.cascade);
  if (verifyCascade) VerifyCascade(const_cast<dom::Element*>(element), gatherer.matchContext, gatherer.startingMode, style.cascade);
  style.cascade.Compact();
  for (const auto& [name, winner] : style.cascade) {
    (void)winner;
    if (IsLogicalProperty(std::string(name))) {
      style.hasLogical = true;
      break;
    }
  }
}

// ---- var() ----

bool Resolver::SubstituteValues(dom::Element* element, const std::string& pseudo, const ComponentValues& in, ComponentValues& out, int depth, std::set<std::string>& stack) {
  if (depth > 64) return false;
  for (const Cv& v : in) {
    if (v.kind == Cv::Kind::Function && Lower(v.name) == "var") {
      // var( --name [, fallback] )
      size_t i = 0;
      while (i < v.children.size() && v.children[i].IsWhitespace()) ++i;
      if (i >= v.children.size() || !v.children[i].IsIdent() || !v.children[i].token.value.starts_with("--")) return false;
      const std::string name = v.children[i].token.value;
      ++i;
      while (i < v.children.size() && v.children[i].IsWhitespace()) ++i;
      ComponentValues fallback;
      bool hasFallback = false;
      if (i < v.children.size()) {
        if (!v.children[i].IsToken(T::Comma)) return false;
        hasFallback = true;
        for (size_t j = i + 1; j < v.children.size(); ++j) fallback.push_back(v.children[j]);
      }
      std::optional<std::string> value;
      if (!stack.count(name)) {
        stack.insert(name);
        value = Custom(element, name, pseudo);
        stack.erase(name);
      }
      if (value) {
        ComponentValues parts = ParseComponentValues(*value);
        for (Cv& p : parts) out.push_back(p);
      } else if (hasFallback) {
        if (!SubstituteValues(element, pseudo, fallback, out, depth + 1, stack)) return false;
      } else {
        return false;
      }
      continue;
    }
    if (v.kind == Cv::Kind::Function && Lower(v.name) == "attr") {
      AttrCall call;
      Cv head = v;
      if (ContainsSubstitution(v.children)) {
        // var() in the name and type; the fallback is substituted only if it is used.
        size_t comma = v.children.size();
        for (size_t i = 0; i < v.children.size(); ++i) {
          if (v.children[i].IsToken(T::Comma)) {
            comma = i;
            break;
          }
        }
        const ComponentValues before(v.children.begin(), v.children.begin() + comma);
        head.children.clear();
        if (!SubstituteValues(element, pseudo, before, head.children, depth + 1, stack)) return false;
        head.children.insert(head.children.end(), v.children.begin() + comma, v.children.end());
      }
      if (!ParseAttrCall(head, call)) return false;
      const dom::Attr* attribute = nullptr;
      if (!call.hasNamespace) {
        attribute = call.anyNamespace ? element->FindAttribute(call.name) : element->FindAttribute("", call.name);
        if (!attribute && element->namespaceUri == "http://www.w3.org/1999/xhtml") {
          const std::string lower = Lower(call.name);
          attribute = call.anyNamespace ? element->FindAttribute(lower) : element->FindAttribute("", lower);
        }
      }
      ComponentValues produced;
      bool ok = false;
      if (attribute) {
        const std::string& text = attribute->Value();
        switch (call.type) {
          case AttrCall::Type::Raw: {
            Cv string;
            string.token.type = T::String;
            string.token.value = text;
            produced.push_back(string);
            ok = true;
            break;
          }
          case AttrCall::Type::Number:
          case AttrCall::Type::Unit: {
            const ComponentValues parsed = Trimmed(ParseComponentValues(text));
            if (parsed.size() == 1 && parsed[0].IsToken(T::Number)) {
              Cv number = parsed[0];
              if (call.type == AttrCall::Type::Unit) {
                number.token.type = call.unit == "%" ? T::Percentage : T::Dimension;
                if (call.unit != "%") number.token.value = call.unit;
              }
              produced.push_back(number);
              ok = true;
            }
            break;
          }
          case AttrCall::Type::Syntax: {
            const ComponentValues parsed = Trimmed(ParseComponentValues(text));
            ValueMatch match;
            if (!parsed.empty() && !ContainsSubstitution(parsed) && (call.syntax == "*" || MatchSyntax(call.syntax, parsed, match))) {
              produced = parsed;
              for (Cv& p : produced) {
                if (p.IsToken(T::Dimension)) p.token.value = Lower(p.token.value);
              }
              ok = true;
            }
            break;
          }
        }
      }
      if (ok) {
        for (Cv& p : produced) out.push_back(p);
      } else if (call.hasFallback) {
        if (!SubstituteValues(element, pseudo, call.fallback, out, depth + 1, stack)) return false;
      } else if (!call.explicitType || call.type == AttrCall::Type::Raw) {
        Cv empty;
        empty.token.type = T::String;
        out.push_back(empty);
      } else {
        return false;
      }
      continue;
    }
    if (v.kind != Cv::Kind::Token && ContainsSubstitution(v.children)) {
      Cv copy = v;
      copy.children.clear();
      if (!SubstituteValues(element, pseudo, v.children, copy.children, depth + 1, stack)) return false;
      out.push_back(copy);
      continue;
    }
    out.push_back(v);
  }
  return true;
}

std::optional<std::string> Resolver::Substitute(dom::Element* element, const std::string& pseudo, const std::string& text, int depth, std::set<std::string>& stack) {
  ComponentValues out;
  if (!SubstituteValues(element, pseudo, ParseComponentValues(text), out, depth, stack)) return std::nullopt;
  return SerializeTrimmed(out);
}

// The registration of a custom property in the element's document, remembered until style changes.
std::optional<RegisteredProperty> RegistrationOf(dom::Element* element, const std::string& name) {
  static std::map<std::pair<dom::Document*, std::string>, std::optional<RegisteredProperty>> cache;
  static std::map<dom::Document*, std::map<std::string, RegisteredProperty>> sheetRegistrations;  // (what the sheets register: made once for each version, not for each name)
  static uint64_t cachedVersion = 0, sheetsVersion = 0;
  const uint64_t version = dom::DocumentVersion() * 1000003 + g_styleVersion;
  if (version != cachedVersion) {
    cache.clear();
    cachedVersion = version;
  }
  // (What the sheets register changes with the sheets, not with any change of the tree: the walk of the document that finds it was made for each one.)
  const uint64_t sheetsNow = (dom::SheetOwnersVersion() * 1000003 + g_styleVersion) * 1000003 + g_authorVersion;
  if (sheetsNow != sheetsVersion) {
    sheetRegistrations.clear();
    sheetsVersion = sheetsNow;
  }
  const auto key = std::make_pair(element->nodeDocument, name);
  const auto found = cache.find(key);
  if (found != cache.end()) return found->second;
  auto sheets = sheetRegistrations.find(element->nodeDocument);
  if (sheets == sheetRegistrations.end()) sheets = sheetRegistrations.emplace(element->nodeDocument, RegisteredFromSheets(element->nodeDocument)).first;
  std::optional<RegisteredProperty> registration = LookupRegistered(element->nodeDocument, name, &sheets->second);
  cache[key] = registration;
  return registration;
}

// The value of a custom property on an element: its own, or its parent's; nothing for the guaranteed-invalid value.
std::optional<std::string> Resolver::Custom(dom::Element* element, const std::string& name, const std::string& pseudo) {
  ElementStyle& style = StyleOf(element, pseudo);
  const bool fresh = !style.built;
  Build(element, style, pseudo);
  if (fresh && !pseudo.empty() && (!style.cascade.empty() || pseudo == "marker")) Share(element, style, pseudo);
  const auto cached = style.memo->custom.find(name);
  if (cached != style.memo->custom.end()) return cached->second;
  if (style.resolving.count(name)) return std::nullopt;  // a cycle
  style.resolving.insert(name);
  const std::optional<RegisteredProperty> registration = RegistrationOf(element, name);
  // The computed initial value of a registered property.
  const auto initialOf = [&]() -> std::optional<std::string> {
    if (!registration || !registration->initialValue) return std::nullopt;
    if (registration->universal()) return registration->initialValue;
    ComputeContext context = ContextFor(element, "--", pseudo, *registration->initialValue);
    ValueMatch match;
    if (!MatchSyntax(registration->matcherSyntax, Trimmed(ParseComponentValues(*registration->initialValue)), match, &context)) return std::nullopt;
    return SerializeValue(match.normalized);
  };
  const auto inheritedValue = [&]() -> std::optional<std::string> {
    if (!pseudo.empty()) return Custom(element, name, "");
    if (dom::Element* parent = FlatParent(element)) return Custom(parent, name, "");
    return std::nullopt;
  };
  std::optional<std::string> result;
  const auto winner = style.cascade.find(name);
  bool inherit = !registration || registration->inherits;  // an unregistered property always inherits
  bool useInitial = false;
  if (winner != style.cascade.end()) {
    const std::string& value = winner->second.entry->value;
    const ComponentValues parsed = Trimmed(ParseComponentValues(value));
    if (IsCssWideKeyword(parsed)) {
      const std::string keyword = Lower(parsed[0].token.value);
      if (keyword == "initial") {
        useInitial = true;
        inherit = false;
      } else if (keyword == "inherit") {
        inherit = true;
      }  // unset and the reverts: inherit if the property does
    } else {
      std::optional<std::string> text;
      if (ContainsSubstitution(parsed)) {
        std::set<std::string> stack{name};
        text = Substitute(element, pseudo, value, 0, stack);
      } else {
        text = value;
      }
      inherit = false;
      if (text && registration && !registration->universal()) {
        cycleHit_ = false;
        ComputeContext context = ContextFor(element, "--", pseudo, *text);
        ValueMatch match;
        if (cycleHit_) {
          // It depends on a value that depends on it.
          style.resolving.erase(name);
          style.memo->custom[name] = std::nullopt;
          return std::nullopt;
        }
        if (MatchSyntax(registration->matcherSyntax, Trimmed(ParseComponentValues(*text)), match, &context)) result = SerializeValue(match.normalized);
        else inherit = registration->inherits, useInitial = !registration->inherits;  // invalid at computed-value time: as unset
      } else if (text) {
        result = SerializeTrimmed(ParseComponentValues(*text));
      } else if (registration) {
        inherit = registration->inherits;
        useInitial = !registration->inherits;
      }
    }
  } else if (registration && !registration->inherits) {
    useInitial = true;
    inherit = false;
  }
  if (useInitial) result = initialOf();
  else if (inherit) result = (pseudo.empty() && !FlatParent(element)) ? initialOf() : inheritedValue();
  style.resolving.erase(name);
  style.memo->custom[name] = result;
  return result;
}

// ---- Computing ----

double ParsePx(const std::string& text) {
  const ComponentValues v = Trimmed(ParseComponentValues(text));
  if (v.size() == 1 && v[0].kind == Cv::Kind::Token && v[0].token.type == T::Dimension) return v[0].token.number;
  return NAN;
}

// Where inheritance comes from: a pseudo-element inherits from its element, an element from its parent.
struct Parent {
  dom::Element* element;
  std::string pseudo;
};

Parent ParentOf(dom::Element* element, const std::string& pseudo) {
  if (!pseudo.empty()) return {element, ""};
  return {FlatParent(element), ""};
}

// Dark only for what says it can be dark (the color-scheme property, and where that says nothing the document's meta) when the user asks for dark, or can only be dark.
std::string Resolver::UsedScheme(dom::Element* element, const std::string& pseudo) {
  std::string supported = Compute(element, "color-scheme", pseudo);
  if (supported.empty() || supported == "normal") {
    supported.clear();
    dom::Element* root = element->nodeDocument ? element->nodeDocument->DocumentElement() : nullptr;
    for (dom::Node* head = root ? root->firstChild : nullptr; head && supported.empty(); head = head->nextSibling) {
      if (!head->IsElement() || !static_cast<dom::Element*>(head)->IsHtml("head")) continue;
      for (dom::Node* child = head->firstChild; child && supported.empty(); child = child->nextSibling) {
        if (!child->IsElement() || !static_cast<dom::Element*>(child)->IsHtml("meta")) continue;
        const dom::Element* meta = static_cast<const dom::Element*>(child);
        std::string name = dom::GetAttribute(meta, "name").value_or("");
        for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (name == "color-scheme") supported = dom::GetAttribute(meta, "content").value_or("");
      }
    }
  }
  const std::string words = " " + supported + " ";
  const bool dark = words.find(" dark ") != std::string::npos, light = words.find(" light ") != std::string::npos;
  return dark && (!light || CurrentMediaEnvironment().colorScheme == "dark") ? "dark" : "light";
}

ComputeContext Resolver::ContextFor(dom::Element* element, const std::string& property, const std::string& pseudo, const std::string& text) {
  ComputeContext c;
  // What the value needs to be worked out: the sizes and the color only when it says something about them.
  const bool hasDigit = std::any_of(text.begin(), text.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
  std::string lowered = text;
  for (char& ch : lowered) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  const bool needsLineHeight = lowered.find("lh") != std::string::npos;
  // (A shadow with no color is of the current color too.)
  const bool needsColor = lowered.find("currentcolor") != std::string::npos || property == "box-shadow" || property == "text-shadow" || property == "-webkit-box-shadow";
  const bool needsSizes = hasDigit || property == "font-size";
  const Parent parent = ParentOf(element, pseudo);
  const MediaEnvironment& media = CurrentMediaEnvironment();
  c.viewportWidth = media.width;
  c.viewportHeight = media.height;
  const bool viewportUnits = hasDigit && (lowered.find("vw") != std::string::npos || lowered.find("vh") != std::string::npos || lowered.find("vi") != std::string::npos || lowered.find("vb") != std::string::npos || lowered.find("vmin") != std::string::npos || lowered.find("vmax") != std::string::npos);
  if (viewportUnits && property != "scrollbar-gutter" && property != "scrollbar-width" && !property.starts_with("overflow") && property != "writing-mode") {
    double bar = 0;
    const double barWidth = ViewportScrollbarsWith(element->nodeDocument, [&](dom::Element* e, const char* p) { return Compute(e, p); }, bar);
    c.viewportWidth -= barWidth;
    c.viewportHeight -= bar;
  }
  // (Which of light and dark the system colors and light-dark() are: looked for only for a value that says one of them.)
  c.colorScheme = "light";
  if (property != "color-scheme") {
    for (const char* word : {"canvas", "text", "field", "button", "mark", "highlight", "accentcolor", "selecteditem", "light-dark"}) {
      if (lowered.find(word) != std::string::npos) {
        c.colorScheme = UsedScheme(element, pseudo);
        break;
      }
    }
  }
  dom::Document* document = element->nodeDocument;
  dom::Element* root = document ? document->DocumentElement() : nullptr;
  if (root) {
    const double rootSize = root == element && pseudo.empty() ? NAN : ParsePx(Compute(root, "font-size"));
    c.rootFontSize = std::isnan(rootSize) ? 16 : rootSize;
  }
  const bool isFontSize = property == "font-size";
  if (!needsSizes) {
    // keywords only
  } else if (isFontSize) {
    const double parentSize = parent.element ? ParsePx(Compute(parent.element, "font-size", parent.pseudo)) : 16;
    c.fontSize = std::isnan(parentSize) ? 16 : parentSize;
    if (root == element && pseudo.empty()) c.rootFontSize = c.fontSize;
  } else {
    const double own = ParsePx(Compute(element, "font-size", pseudo));
    c.fontSize = std::isnan(own) ? 16 : own;
    if (root == element && pseudo.empty()) c.rootFontSize = c.fontSize;
  }
  c.lineHeight = c.fontSize * 1.15;
  c.rootLineHeight = c.rootFontSize * 1.15;
  // The units that come from the font.
  {
    const auto mentions = [&](const char* unit) { return lowered.find(unit) != std::string::npos; };
    const bool fontUnits = needsSizes && (mentions("ex") || mentions("ch") || mentions("cap") || mentions("ic"));
    if (fontUnits || needsLineHeight) {
      // (font-size is relative to the parent's font)
      dom::Element* fontElement = isFontSize ? parent.element : element;
      const std::string fontPseudo = isFontSize ? parent.pseudo : pseudo;
      if (fontElement) {
        const FontUnits u = FontUnitsFor(fontElement, fontPseudo, c.fontSize);
        c.exHeight = u.ex;
        c.chWidth = u.ch;
        c.capHeight = u.cap;
        c.icWidth = u.ic;
        if (u.lineHeight >= 0) c.lineHeight = u.lineHeight;
      }
      if (root && (mentions("rex") || mentions("rch") || mentions("rcap") || mentions("ric") || mentions("rlh"))) {
        const FontUnits r = FontUnitsFor(root, "", c.rootFontSize);
        c.rootExHeight = r.ex;
        c.rootChWidth = r.ch;
        c.rootCapHeight = r.cap;
        c.rootIcWidth = r.ic;
        if (r.lineHeight >= 0) c.rootLineHeight = r.lineHeight;
      }
    }
  }
  if (needsLineHeight && property != "line-height" && property != "font-size") {
    const std::string lh = Compute(element, "line-height", pseudo);
    const double px = ParsePx(lh);
    if (!std::isnan(px)) c.lineHeight = px;
    else {
      const ComponentValues v = Trimmed(ParseComponentValues(lh));
      if (v.size() == 1 && v[0].kind == Cv::Kind::Token && v[0].token.type == T::Number) c.lineHeight = v[0].token.number * c.fontSize;
    }
  }
  // The container query units are against the nearest container.
  if (text.find("cq") != std::string::npos) {
    double w, h;
    bool vertical = false;
    NoteUsesContainer(element, true);
    if (NearestContainerSize(ctx_, element, !pseudo.empty(), w, h, vertical)) {
      c.containerWidth = w;
      c.containerHeight = h;
      c.containerVertical = vertical;
    }
  }
  // currentcolor: the element's color, and for color itself the parent's.
  if (!needsColor) {
    c.currentColor = "rgb(0, 0, 0)";
  } else if (property == "color") {
    c.currentColor = parent.element ? Compute(parent.element, "color", parent.pseudo) : "rgb(0, 0, 0)";
  } else {
    c.currentColor = Compute(element, "color", pseudo);
  }
  if (c.currentColor.empty()) c.currentColor = "rgb(0, 0, 0)";
  return c;
}

// The specified value text of a property for the element: the declared one, or the inherited or initial one.
std::string Resolver::Specified(dom::Element* element, const std::string& property, const PropertyDefinition& definition, bool& valid, const std::string& pseudo) {
  valid = true;
  plainInherit_ = false;
  ElementStyle& style = StyleOf(element, pseudo);
  const bool fresh = !style.built;
  Build(element, style, pseudo);
  if (fresh && !pseudo.empty() && (!style.cascade.empty() || pseudo == "marker")) Share(element, style, pseudo);
  const Parent parent = ParentOf(element, pseudo);
  const auto fromParent = [&]() -> std::string {
    if (parent.element) return Compute(parent.element, property, parent.pseudo);
    return Compute(element, "\x01initial:" + property, pseudo);
  };
  // These two are inline, or a block when floated.
  if (property == "display" && (pseudo == "first-letter" || pseudo == "first-line")) {
    if (pseudo == "first-letter" && Compute(element, "float", pseudo) != "none") return "block";
    return "inline";
  }
  // The properties that do not apply to ::first-letter and ::first-line are the initial ones, if they are not inherited.
  if ((pseudo == "first-letter" || pseudo == "first-line") && !AppliesToFirstPseudo(property, pseudo == "first-letter")) return definition.inherited ? fromParent() : "initial";
  // What the rest of a declared value comes to: var() substituted, a CSS-wide keyword answered.
  const auto fromText = [&](std::string text) -> std::string {
    if (ContainsSubstitution(ParseComponentValues(text))) {
      std::set<std::string> stack;
      std::optional<std::string> substituted = Substitute(element, pseudo, text, 0, stack);
      if (!substituted) {
        valid = false;
        return definition.inherited && parent.element ? fromParent() : "initial";
      }
      text = *substituted;
    }
    const ComponentValues parsed = Trimmed(ParseComponentValues(text));
    if (IsCssWideKeyword(parsed)) {
      const std::string keyword = Lower(parsed[0].token.value);
      if (keyword == "initial") return "initial";
      if (keyword == "inherit") return parent.element ? Compute(parent.element, property, parent.pseudo) : "initial";
      if (definition.inherited && parent.element) return fromParent();
      return "initial";
    }
    return text;
  };
  // The animations' values come over the declared ones (but for !important and transitions, which are not here).
  if (const std::string* animated = AnimatedValue(element, pseudo, property)) return fromText(*animated);
  auto winner = style.cascade.find(property);
  std::string ownName = property;
  if (style.hasLogical && HasLogicalCounterparts(property)) {
    // A logical property that is, here, this one competes with it in the cascade.
    const WritingContext writing = {Compute(element, "writing-mode", pseudo), Compute(element, "direction", pseudo)};
    for (const std::string& logical : LogicalsOf(property, writing)) {
      const auto candidate = style.cascade.find(logical);
      if (candidate != style.cascade.end() && (winner == style.cascade.end() || Beats(candidate->second, winner->second))) {
        winner = candidate;
        ownName = logical;
      }
    }
  }
  if (winner == style.cascade.end()) {
    if (definition.inherited && parent.element) {
      std::string inherited = fromParent();
      plainInherit_ = true;  // (it is what the parent has, finished already)
      return inherited;
    }
    return "initial";
  }
  const DeclarationEntry& entry = *winner->second.entry;
  std::string text = entry.value;
  if (!entry.pendingShorthand.empty()) {
    std::set<std::string> stack;
    std::optional<std::string> substituted = Substitute(element, pseudo, entry.pendingText, 0, stack);
    std::vector<Longhand> longhands;
    if (!substituted || !ExpandDeclaration(entry.pendingShorthand, *substituted, longhands)) {
      valid = false;
      return definition.inherited && parent.element ? fromParent() : "initial";
    }
    text.clear();
    for (const Longhand& l : longhands) {
      if (l.name == ownName) text = l.value;
    }
    if (text.empty()) {
      valid = false;
      return "initial";
    }
  }
  return fromText(text);
}

std::string TextOfComputed(const ValueMatch& match) { return SerializeValue(match.normalized); }

namespace {
std::unordered_map<const PropertyDefinition*, std::string>& InitialComputed() {
  static std::unordered_map<const PropertyDefinition*, std::string> cache;
  return cache;
}

// Whether the initial value of the property comes to the same for every element: only keywords that mean one thing, and numbers.
bool ContextFreeInitial(const PropertyDefinition& definition) {
  const std::string name = definition.name;
  if (name.size() >= 6 && name.compare(name.size() - 6, 6, "-width") == 0) return false;
  if (name.rfind("font", 0) == 0 || name.rfind("line-height", 0) == 0 || name.rfind("outline", 0) == 0 || name.rfind("text-decoration", 0) == 0 || name.rfind("-webkit", 0) == 0) return false;
  const std::string text = InitialValueText(definition);
  if (text.empty() || text == "initial") return false;
  static const std::set<std::string> keywords = {"auto", "none", "normal", "visible", "static", "baseline", "start", "stretch", "row", "nowrap", "ltr", "horizontal-tb", "inline", "block", "repeat",
                                                 "scroll", "padding-box", "border-box", "content-box", "transparent", "separate", "outside", "clip", "default", "wrap", "ease", "flex-start", "0",
                                                 "left", "top", "stroke", "butt", "miter", "evenodd", "nonzero", "fill", "visiblepainted", "match-parent", "space-around", "manipulation", "disc"};
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && text[i] == ' ') ++i;
    size_t j = i;
    while (j < text.size() && text[j] != ' ') ++j;
    if (j == i) break;
    const std::string token = text.substr(i, j - i);
    i = j;
    if (keywords.count(token)) continue;
    // A number, in px or a percentage.
    size_t k = 0;
    if (k < token.size() && (token[k] == '-' || token[k] == '+')) ++k;
    const size_t digits = k;
    while (k < token.size() && ((token[k] >= '0' && token[k] <= '9') || token[k] == '.')) ++k;
    if (k == digits) return false;
    const std::string unit = token.substr(k);
    if (!(unit.empty() || unit == "px" || unit == "%")) return false;
  }
  return true;
}
}  // namespace



const std::string* FastInitial(const PropertyDefinition& definition) {
  const auto found = InitialComputed().find(&definition);
  return found == InitialComputed().end() ? nullptr : &found->second;
}

void NoteInitial(const PropertyDefinition& definition, const std::string& computed) {
  if (!(&definition >= kPropertyDefinitions && &definition < kPropertyDefinitions + kPropertyDefinitionCount)) return;
  if (computed.empty() || InitialComputed().count(&definition)) return;
  if (ContextFreeInitial(definition)) InitialComputed()[&definition] = computed;
}

// The value from the new engine, where it has one: false, and the old engine is asked, for what it does not work out yet.
bool EngineValue(dom::Element* element, const std::string& property, const std::string& pseudo, std::string& out) {
  static long long answered = 0, left = 0;
  static const bool count = std::getenv("SOLAR_STYLE_COUNT") != nullptr;
  if (g_engineAsking || !element->nodeDocument || !InDocumentTree(element)) return false;
  const bool custom = property.starts_with("--");
  const style::PropertyId id = custom ? style::kNoProperty : style::PropertyIdOf(property);  // (an old name gives the property it is another name of)
  if (!custom && id == style::kNoProperty) return false;
  if (!custom && IsShorthandProperty(style::Definition(id))) {
    // A shorthand is written from what its longhands come to.
    ShorthandInput input;
    for (const std::string& leaf : LeavesOf(style::Definition(id))) {
      std::string one;
      if (!EngineValue(element, leaf, pseudo, one)) return false;
      input.values.push_back(std::move(one));
      input.pending.push_back(false);
    }
    out = SerializeShorthand(style::Definition(id), input).value_or("");
    return true;
  }
  g_engineAsking = true;
  style::Engine& engine = DocumentEngine(element);
  // (attr() is read from the element, the one a pseudo-element is of: a value that has one is worked out here, and not left to the old engine's cascade.)
  const style::AttrElementScope attrScope(element);
  std::shared_ptr<const style::ComputedStyle> mine;
  if (StartingStyleFor(element, pseudo)) {
    css::MatchContext context;
    if (!pseudo.empty()) context.pseudoElement = &pseudo;
    dom::Element* up = pseudo.empty() ? FlatParent(element) : element;
    mine = engine.Match(element, context, up ? engine.StyleOf(up) : nullptr, nullptr, true);
  } else {
    mine = pseudo.empty() ? engine.StyleOf(element) : engine.PseudoStyleOf(element, pseudo);
  }
  if (AnimatedValuesSuppressed()) mine = style::ComputedStyle::Still(mine);
  // (::first-line and ::first-letter are inline, or a block when floated; what does not apply to them is not theirs.)
  const bool first = pseudo == "first-letter" || pseudo == "first-line";
  std::optional<std::string> value;
  if (first && property == "display") {
    static const style::PropertyId floating = style::PropertyIdOf("float");
    const std::optional<style::Value> side = mine->Get(floating);
    value = pseudo == "first-letter" && side && side->Text() != "none" ? "block" : "inline";
  } else if (first && !custom && !style::Definition(id).inherited && !AppliesToFirstPseudo(property, pseudo == "first-letter")) {
    const std::string initial = InitialValueText(style::Definition(id));
    value = initial;
  } else
  if (custom) {
    value = mine->CustomText(property);
  } else if (const std::optional<style::Value> typed = mine->Get(id)) {
    value = typed->Text();
  }
  g_engineAsking = false;
  (value ? answered : left) += 1;
  if (count && (answered + left) % 100000 == 0) std::fprintf(stderr, "STYLENEW answered %lld, left to the old engine %lld\n", answered, left);
  if (!value) return false;
  out = std::move(*value);
  return true;
}

std::string Resolver::Compute(dom::Element* element, const std::string& property, const std::string& pseudo) {
  // (SOLAR_STYLE_WORK) How much each engine has done: the elements and pseudo-elements the old one made a cascade for and the new one matched.
  static const bool work = std::getenv("SOLAR_STYLE_WORK") != nullptr;
  if (work) {
    static long asked = 0;
    if (++asked % 2000 == 0) {
      unsigned long long matched = 0;
      for (const auto& [document, engine] : DocumentEngines()) matched += engine->matches;
      std::fprintf(stderr, "STYLEWORK old cascades %llu, new matches %llu\n", static_cast<unsigned long long>(g_buildCount - g_shareCount), matched);
    }
  }
  static const bool verify = std::getenv("SOLAR_STYLE_VERIFY") != nullptr;
  static const bool useNew = NewEngine();
  if (useNew && element) {
    std::string out;
    if (EngineValue(element, property, pseudo, out)) {
      lastKind_ = "other";
      return out;
    }
  }
  std::string result = ComputeInner(element, property, pseudo);
  if (verify && element && pseudo.empty() && !AnimatedValuesSuppressed() && !StartingStyleFor(element, pseudo)) VerifyComputed(element, property, result);
  return result;
}

std::string Resolver::ComputeInner(dom::Element* element, const std::string& property, const std::string& pseudo) {
  lastKind_ = "other";
  if (!element) return "";
  // The initial value, asked for by the root of the tree.
  const bool initialOnly = property.rfind("\x01initial:", 0) == 0;
  // (What was worked out before is answered at once: the style is made, and its parents', when it is not there yet.)
  ElementStyle* madeStyle = nullptr;
  if (!initialOnly) {
    ElementStyle& made = StyleOf(element, pseudo);
    madeStyle = &made;
    if (made.built) {
      if (const auto cached = made.memo->computed.Find(property)) {
        lastKind_ = "memo hit";
        return std::string(*cached);
      }
    }
  }
  const std::string name = initialOnly ? property.substr(9) : property;
  bool prepared = false;
  if (!initialOnly && pseudo.empty() && !AnimatedValuesSuppressed() && !StartingStyleFor(element, pseudo)) {
    if (InDocumentTree(element)) { Prepare(element); prepared = true; }
  }
  // (The style asked for again only when it may have been made since.)
  ElementStyle& style = madeStyle && !prepared && madeStyle->built ? *madeStyle : StyleOf(element, pseudo);
  const StyleHold hold;  // (what is computed from here on holds `style`: the cache is not emptied under it)
  if (!initialOnly) {
    if (const auto cached = style.memo->computed.Find(name)) {
      lastKind_ = "memo hit";
      return std::string(*cached);
    }
  }
  if (name.starts_with("--")) {
    lastKind_ = "custom";
    std::optional<std::string> value = Custom(element, name, pseudo);
    return value.value_or("");
  }
  const PropertyDefinition* definition = FindProperty(name);
  if (!definition) return "";
  if (IsLogicalProperty(name)) {
    // A logical property computes to what the physical one it is here computes to.
    const WritingContext writing = {Compute(element, "writing-mode", pseudo), Compute(element, "direction", pseudo)};
    const std::string physical = PhysicalOf(name, writing);
    if (!physical.empty() && FindProperty(physical)) return Compute(element, initialOnly ? "\x01initial:" + physical : physical, pseudo);
  }
  // Not in a document: no computed style.
  if (!InDocumentTree(element)) return "";
  // A property that nothing declares for the element (no animation gives it, no logical property competes for it): what it is is what the parent has when it is inherited, and the initial value
  // when it is not. Most of the properties of most elements are so, and the way that goes through all that a declared one needs is the cost of a style.
  if (!initialOnly && pseudo.empty() && style.built && !(style.hasLogical && HasLogicalCounterparts(name)) && !AnimatedValue(element, pseudo, name) && style.cascade.find(name) == style.cascade.end()) {
    if (definition->inherited) {
      if (dom::Element* up = FlatParent(element)) {
        std::string inherited = Compute(up, name, "");
        style.memo->computed.Set(name, inherited);
        lastKind_ = "inherited as it is";
        return inherited;
      }
    } else if (const std::string* fast = FastInitial(*definition)) {
      style.memo->computed.Set(name, *fast);
      lastKind_ = "fast initial";
      return *fast;
    }
  }

  const auto unresolve = [&] {
    const auto at = std::find(style.resolvingProps.begin(), style.resolvingProps.end(), definition);
    if (at != style.resolvingProps.end()) style.resolvingProps.erase(at);
  };
  if (std::find(style.resolvingProps.begin(), style.resolvingProps.end(), definition) != style.resolvingProps.end()) {
    // Only the sizes that lengths are relative to make a cycle of it.
    if (name == "font-size" || name == "line-height") cycleHit_ = true;
    return "";
  }
  style.resolvingProps.push_back(definition);
  bool valid = true;
  std::string specified = initialOnly ? "initial" : Specified(element, name, *definition, valid, pseudo);
  // A value nothing was declared for is the parent's, as it was finished there, or the initial one: neither is worked out again for each element.
  if (!initialOnly && plainInherit_ && valid) {
    plainInherit_ = false;
    unresolve();
    style.memo->computed.Set(name, specified);
    lastKind_ = "inherited as it is";
    return specified;
  }
  plainInherit_ = false;
  if (specified == "initial") {
    if (const std::string* fast = FastInitial(*definition)) {
      unresolve();
      if (!initialOnly) style.memo->computed.Set(name, *fast);
      lastKind_ = "fast initial";
      return *fast;
    }
  }
  ComputeContext context = ContextFor(element, name, pseudo, specified == "initial" ? InitialValueText(*definition) : specified);
  std::string result = Finish(element, name, *definition, specified, context, pseudo);
  lastKind_ = specified == "initial" ? "initial, finished" : "declared, finished";
  if (specified == "initial") NoteInitial(*definition, result);
  unresolve();
  if (!initialOnly) style.memo->computed.Set(name, result);
  return result;
}

// The computed value of a shadow list: each shadow as color, offsets, blur (and spread, for a box), then inset, nothing left out.
std::string Resolver::Finish(dom::Element* element, const std::string& property, const PropertyDefinition& definition, const std::string& specified, ComputeContext& context, const std::string& pseudo) {
  std::string text = specified;
  if (text == "initial") text = InitialValueText(definition);
  ComponentValues values = Trimmed(ParseComponentValues(text));
  if (values.empty()) return "";
  if (IsCssWideKeyword(values)) return Lower(values[0].token.value);
  const Parent parent = ParentOf(element, pseudo);

  // A subgrid is a grid container in a grid: elsewhere what it says of itself does not count.
  if ((property == "grid-template-columns" || property == "grid-template-rows") && values.size() >= 1 && values[0].IsIdent() && Lower(values[0].token.value) == "subgrid" && pseudo.empty()) {
    const std::string own = Compute(element, "display", pseudo);
    if (own == "grid" || own == "inline-grid" || own == "grid-lanes" || own == "inline-grid-lanes") {
      const std::string up = parent.element ? Compute(parent.element, "display", "") : std::string();
      if (up != "grid" && up != "inline-grid" && up != "grid-lanes" && up != "inline-grid-lanes") return "none";
      // The axis that grid lanes run along is not a grid of lines, so there is nothing to be a subgrid of.
      if (up == "grid-lanes" || up == "inline-grid-lanes") {
        const std::string direction = Compute(parent.element, "grid-lanes-direction", "");
        const bool rowLanes = direction.rfind("row", 0) == 0 || (direction.rfind("normal", 0) == 0 && Compute(parent.element, "grid-template-columns", "") == "none" && Compute(parent.element, "grid-template-rows", "") != "none");
        if ((property == "grid-template-columns") == rowLanes) return "none";
      }
    }
  }

  // The legend of a fieldset is block-level (https://html.spec.whatwg.org/multipage/rendering.html#fieldset-and-legend): its display is blockified.
  if (property == "display" && pseudo.empty() && element->IsHtml("legend") &&
      values.size() == 1 && values[0].IsIdent()) {
    const std::string word = Lower(values[0].token.value);
    if (word == "inline") return "block";
    if (word == "inline-block") return "flow-root";
    if (word == "inline-flex") return "flex";
    if (word == "inline-grid") return "grid";
    if (word == "inline-table") return "table";
  }

  // Properties whose computed values are not got by working through their types.
  if (property == "font-size") {
    if (values.size() == 1 && values[0].IsIdent()) {
      const std::string word = Lower(values[0].token.value);
      if (const double size = style::FontSizeKeyword(word); size > 0) return FormatNumber(size) + "px";
      if (word == "larger") return FormatNumber(context.fontSize * 1.2) + "px";
      if (word == "smaller") return FormatNumber(context.fontSize / 1.2) + "px";
    }
    if (values.size() == 1 && values[0].kind == Cv::Kind::Token && values[0].token.type == T::Percentage) return FormatNumber(context.fontSize * values[0].token.number / 100) + "px";
  }
  if (property == "grid-lanes-direction") {
    // Computed, the reversals come in one order: fill-reverse, then track-reverse.
    std::string base;
    bool fill = false, track = false;
    for (const ComponentValue& v : values) {
      if (!v.IsIdent()) continue;
      const std::string w = Lower(v.token.value);
      if (w == "fill-reverse") fill = true;
      else if (w == "track-reverse") track = true;
      else base = w;
    }
    if (!base.empty()) return base + (fill ? " fill-reverse" : "") + (track ? " track-reverse" : "");
  }
  if (property == "font-weight" && values.size() == 1 && values[0].IsIdent()) {
    const std::string word = Lower(values[0].token.value);
    if (word == "normal") return "400";
    if (word == "bold") return "700";
    if (word == "bolder" || word == "lighter") {
      const double inherited = parent.element ? std::atof(Compute(parent.element, "font-weight", parent.pseudo).c_str()) : 400;
      if (word == "bolder") return inherited < 350 ? "400" : inherited < 550 ? "700" : "900";
      return inherited < 550 ? "100" : inherited < 750 ? "400" : "700";
    }
  }
  if (property == "line-height" && values.size() == 1 && values[0].kind == Cv::Kind::Token && values[0].token.type == T::Percentage) {
    return FormatNumber(context.fontSize * values[0].token.number / 100) + "px";
  }
  static const std::set<std::string> borderWidths = {"border-top-width", "border-right-width", "border-bottom-width", "border-left-width", "outline-width", "column-rule-width"};
  if (borderWidths.count(property)) {
    std::string styleProperty = property.substr(0, property.size() - 5) + "style";
    const std::string borderStyle = Compute(element, styleProperty, pseudo);
    if (borderStyle == "none" || borderStyle == "hidden") return "0px";
    if (values.size() == 1 && values[0].IsIdent()) {
      const std::string word = Lower(values[0].token.value);
      if (word == "thin") return "1px";
      if (word == "medium") return "3px";
      if (word == "thick") return "5px";
    }
  }

  // What a value comes to is a matter of the property, the value and the context it is worked out in, and nothing of the element (the cases of the element
  // are above): the same declaration is worked out once for every context.
  std::string memoKey;
  static std::unordered_map<std::string, std::string> memo;
  static uint64_t memoVersion = 0;
  const bool memoable = text.find("url(") == std::string::npos;
  if (memoable) {
    if (memoVersion != g_cacheVersion || memo.size() > 200000) {
      memo.clear();
      memoVersion = g_cacheVersion;
    }
    memoKey.reserve(property.size() + text.size() + 160);
    memoKey += property;
    memoKey += '|';
    memoKey += text;
    memoKey += '|';
    const double numbers[] = {context.fontSize, context.rootFontSize, context.lineHeight, context.rootLineHeight, context.exHeight, context.chWidth, context.capHeight, context.icWidth,
                              context.rootExHeight, context.rootChWidth, context.rootCapHeight, context.rootIcWidth, context.viewportWidth, context.viewportHeight, context.containerWidth, context.containerHeight};
    memoKey.append(reinterpret_cast<const char*>(numbers), sizeof(numbers));
    memoKey += context.containerVertical ? 'v' : 'h';
    memoKey += context.currentColor;
    memoKey += '|';
    memoKey += context.colorScheme;
    const auto hit = memo.find(memoKey);
    if (hit != memo.end()) return hit->second;
  }
  const auto remember = [&](std::string result) {
    if (memoable) memo[memoKey] = result;
    return result;
  };

  ValueMatch match;
  {
    // A relative url() is taken against where the declaration came from.
    const auto source = StyleOf(element, pseudo).cascade.find(property);
    SetValueBaseUrl(source != StyleOf(element, pseudo).cascade.end() ? source->second.entry->base.str() : "");
  }
  struct ResetBase {
    ~ResetBase() { SetValueBaseUrl(""); }
  } resetBase;
  if (!MatchPropertyValue(definition, values, match, &context)) {
    // Not a value of the property after all (a var() that made it one that is not): as if unset.
    if (definition.inherited && parent.element) return Compute(parent.element, property, parent.pseudo);
    ComponentValues initial = Trimmed(ParseComponentValues(InitialValueText(definition)));
    ValueMatch fallback;
    if (!initial.empty() && MatchPropertyValue(definition, initial, fallback, &context)) return TextOfComputed(fallback);
    return "";
  }
  // Opacities are computed to the range of 0 to 1.
  static const std::set<std::string> opacities = {"opacity", "shape-image-threshold", "fill-opacity", "stroke-opacity", "flood-opacity", "stop-opacity"};
  if (opacities.count(property) && match.normalized.size() == 1 && match.normalized[0].kind == Cv::Kind::Token && match.normalized[0].token.type == T::Number) {
    match.normalized[0].token.number = std::max(0.0, std::min(1.0, match.normalized[0].token.number));
  }
  if (property == "box-shadow" || property == "-webkit-box-shadow") return remember(style::NormalizeShadows(TextOfComputed(match), 4, context.currentColor));
  if (property == "text-shadow") return remember(style::NormalizeShadows(TextOfComputed(match), 3, context.currentColor));
  return remember(TextOfComputed(match));
}

}  // namespace

void SetLayoutHook(LayoutHook hook) { g_layoutHook = hook; }
uint64_t g_animationMentions = 0;
void SnapshotComputedValues(Quanta::Context& ctx, dom::Element* element) {
  if (!element || !element->nodeDocument || !dom::ShadowIncludingRoot(element)->IsDocument()) return;
  for (size_t i = 0; i < kPropertyDefinitionCount; ++i) {
    const PropertyDefinition& definition = kPropertyDefinitions[i];
    if (IsShorthand(definition)) continue;
    const std::string name = definition.name;
    if (name.rfind("transition", 0) == 0 || name.rfind("animation", 0) == 0 || name.rfind("-webkit-", 0) == 0) continue;
    const std::string value = ComputedValue(ctx, element, name);
    if (!value.empty()) element->MakeRare().lastRead[""][name] = value;
  }
}
namespace {
// Each document with script has its own animations and transitions, run by its own realm: every one of them is asked for its frame.
struct Waker {
  Quanta::Context* context;
  dom::Document* document;
};
std::vector<Waker> g_wakers;
bool g_inWake = false;
void WakerGone(dom::Document* document) {
  g_wakers.erase(std::remove_if(g_wakers.begin(), g_wakers.end(), [&](const Waker& w) { return w.document == document; }), g_wakers.end());
}
}  // namespace
void SetAnimationWake(Quanta::Context& ctx, dom::Document* document) {
  dom::SetDocumentGoneHook(WakerGone);
  for (Waker& waker : g_wakers) {
    if (waker.document == document) {
      waker.context = &ctx;
      return;
    }
  }
  g_wakers.push_back({&ctx, document});
}

// The frame that starts what is declared has to be asked for, as nothing else tells that there is something to start.
void WakeAnimations() {
  if (g_inWake) return;
  g_inWake = true;
  const std::vector<Waker> wakers = g_wakers;  // (a call may add or take away a document)
  for (const Waker& waker : wakers) {
    if (!waker.document->animationWake) continue;
    dom::CommittedViewSuspend suspend;
    Quanta::Embed::Call(*waker.context, Quanta::Embed::FromObject(waker.document->animationWake), Quanta::Embed::Undefined());
  }
  g_inWake = false;
}

namespace {

// The keys of the subject of a selector (an id, a class, a type, the name of an attribute, root for :root; for :is() and :where() those of each selector): an element that
// has none of them can not be what the selector is for. False when it has none.
bool DirtyKeysOf(const ComplexSelector& selector, std::unordered_set<uint64_t>& keys, int depth) {
  if (selector.compounds.empty() || depth > 3) return false;
  const CompoundSelector& last = selector.compounds.back();
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Host || simple.kind == SimpleSelector::Kind::Unknown) return false;
    // (What ::part() and ::slotted() are for is not the element of the compound: an element of another tree.)
    if (simple.kind == SimpleSelector::Kind::PseudoElement && (simple.name == "part" || simple.name == "slotted")) return false;
  }
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Id) { keys.insert(KeyHash(1, simple.name, false)); return true; }
  }
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Class) { keys.insert(KeyHash(2, simple.name, false)); return true; }
  }
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Type && !simple.name.empty() && simple.name != "*") { keys.insert(KeyHash(3, simple.name, true)); return true; }
  }
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Attribute && !simple.namespaceName && !simple.namespaceUri && !simple.name.empty()) { keys.insert(KeyHash(5, simple.name, true)); return true; }
  }
  for (const SimpleSelector& simple : last.simples) {
    if (simple.kind == SimpleSelector::Kind::Pseudo && simple.pseudo == PseudoClass::Root) { keys.insert(KeyHash(6, "root", false)); return true; }
  }
  for (const SimpleSelector& simple : last.simples) {
    if ((simple.kind == SimpleSelector::Kind::Is || simple.kind == SimpleSelector::Kind::Where) && simple.list && !simple.list->empty()) {
      std::unordered_set<uint64_t> inner;
      bool all = true;
      for (const ComplexSelector& alternative : *simple.list) {
        if (!DirtyKeysOf(alternative, inner, depth + 1)) { all = false; break; }
      }
      if (all) { keys.insert(inner.begin(), inner.end()); return true; }
    }
  }
  return false;
}

// The keys of the elements the rules can be for; `everything` is set when some can be for any element (a selector with no key). False when they change more than the
// styles of elements. `layers` says whether the layers of the sheet may be left to the ranks as they are (see NoteSheetAdded).
bool DirtyKeysOfRules(const std::vector<CssRule*>& rules, std::unordered_set<uint64_t>& keys, bool& everything, bool& usesLayers, std::vector<std::string>& registered, int depth, bool insideLayer) {
  if (depth > 8) return false;
  for (const CssRule* rule : rules) {
    switch (rule->kind) {
      case RuleKind::Style:
        if (!rule->rules.empty()) { everything = true; break; }  // (nested rules are of the selectors they are nested in)
        if (!rule->selectors) break;
        for (const ComplexSelector& selector : *rule->selectors) {
          if (!DirtyKeysOf(selector, keys, 0)) everything = true;
        }
        break;
      case RuleKind::Media: case RuleKind::Supports: case RuleKind::Container:
        if (!DirtyKeysOfRules(rule->rules, keys, everything, usesLayers, registered, depth + 1, insideLayer)) return false;
        break;
      case RuleKind::Import:
        if (!rule->layerName().empty()) return false;
        if (rule->importedSheet() && !DirtyKeysOfRules(rule->importedSheet()->rules, keys, everything, usesLayers, registered, depth + 1, insideLayer)) return false;
        break;
      case RuleKind::LayerBlock:
        // (Whether what the layers do to the ranks of the ones there are is nothing is looked at by the caller.)
        usesLayers = true;
        if (rule->name().empty()) usesLayers = true;
        if (!DirtyKeysOfRules(rule->rules, keys, everything, usesLayers, registered, depth + 1, true)) return false;
        break;
      case RuleKind::LayerStatement:
        usesLayers = true;
        break;
      case RuleKind::Property:
        registered.push_back(rule->name());  // (what the elements that have the property are made again for: see NoteSheetAdded)
        break;
      case RuleKind::Keyframes: case RuleKind::Keyframe: case RuleKind::FontFace: case RuleKind::Page: case RuleKind::FontPaletteValues: case RuleKind::NestedDeclarations: case RuleKind::PositionTry:
        break;
      default:
        return false;  // (scopes, registered properties, counter styles...: what they change is more than the styles of some elements)
    }
  }
  return true;
}

// Whether a declaration of the rules names one of the custom properties (to set it or to read it).
bool MentionsAny(const std::vector<CssRule*>& rules, const std::vector<std::string>& names, int depth) {
  if (depth > 8) return true;
  for (const CssRule* rule : rules) {
    if (rule->style && rule->style->items.Pending()) {
      // (Kept as text: a name in it is in the text, whether it is set or read. A plain one has none.)
      if (!rule->style->items.Lazy()) {
        const std::string& text = *rule->style->items.PendingText();
        for (const std::string& name : names) {
          if (text.find(name) != std::string::npos) return true;
        }
      }
    } else if (rule->style) {
      for (const DeclarationEntry& entry : rule->style->items) {
        for (const std::string& name : names) {
          if (entry.name == name || entry.value.find(name) != std::string::npos) return true;
        }
      }
    }
    if (MentionsAny(rule->rules, names, depth + 1)) return true;
    if (rule->kind == RuleKind::Import && rule->importedSheet() && MentionsAny(rule->importedSheet()->rules, names, depth + 1)) return true;
  }
  return false;
}

// The styles of the elements the keys are for are made again (and kept where the same declarations win); the others are kept as they are.
void MarkDirtyByKeys(const std::unordered_set<uint64_t>& keys, bool everything) {
  // Whether the element is in a document, with what was found for the nodes above kept: asked of every element there is a style of, each climbed to the top (a sheet added to a page of
  // twenty thousand elements was a hundred and sixty thousand steps up the tree).
  struct Seen {
    const dom::Node* node = nullptr;
    bool connected = false;
  };
  std::vector<Seen> seen(4096);
  const auto slot = [&](const dom::Node* n) -> Seen& { return seen[(reinterpret_cast<uintptr_t>(n) >> 4) & 4095]; };
  const auto connected = [&](const dom::Element* e) {
    const dom::Node* parent = dom::ParentOf(const_cast<dom::Element*>(e));
    if (parent && slot(parent).node == parent) return slot(parent).connected;
    const dom::Node* top = dom::ShadowIncludingRoot(const_cast<dom::Element*>(e));
    const bool answer = top && top->IsDocument();
    for (const dom::Node* n = parent; n && slot(n).node != n; n = dom::ParentOf(const_cast<dom::Node*>(n))) slot(n) = {n, answer};
    return answer;
  };
  const uint64_t rootKey = KeyHash(6, "root", false);
  // (The elements that were freed since the cache was last cleaned are still in it: a style is asked for after they are, and only then are they erased. They are not looked at: the memory is gone.)
  const std::vector<dom::Element*>& deadList = dom::DeadElements();
  const std::unordered_set<dom::Element*> dead(deadList.begin(), deadList.end());
  for (auto& [element, entry] : Cache()) {
    if (!dead.empty() && dead.count(element)) continue;
    if (entry.dirty) continue;  // (to be made again as it is: a page that puts one sheet after another into itself had every element looked at for each)
    bool touched = everything || !connected(element);
    if (!touched && element == element->nodeDocument->DocumentElement()) touched = keys.count(rootKey) > 0;
    if (!touched) touched = keys.count(KeyHash(3, element->localName, true)) > 0;
    if (!touched) {
      for (const dom::Attr* attribute : element->AttributesInView()) {
        if (keys.count(KeyHash(5, attribute->localName, true))) { touched = true; break; }
        if (attribute->localName == "id" && attribute->namespaceUri.empty() && keys.count(KeyHash(1, attribute->Value(), false))) { touched = true; break; }
        if (attribute->localName == "class") {
          const std::string& v = attribute->Value();
          size_t i = 0;
          while (i < v.size() && !touched) {
            while (i < v.size() && (v[i] == ' ' || v[i] == '\t' || v[i] == '\n' || v[i] == '\r' || v[i] == '\f')) ++i;
            size_t j = i;
            while (j < v.size() && !(v[j] == ' ' || v[j] == '\t' || v[j] == '\n' || v[j] == '\r' || v[j] == '\f')) ++j;
            if (j > i) touched = keys.count(KeyHash(2, std::string_view(v).substr(i, j - i), false)) > 0;
            i = j;
          }
        }
      }
    }
    if (touched) entry.dirty = true;
  }
}

// A sheet that was parsed into a document as new rules: the styles of the elements it can be for are made again, the others are kept. False (nothing done) when
// that cannot be told.
bool NoteSheetAdded(CssStyleSheet* sheet) {
  static const bool off = std::getenv("SOLAR_NO_ADDITIVE") != nullptr;
  if (off || !sheet || sheet->disabled || !sheet->ownerNode || sheet->constructed) return false;
  const dom::Element* owner = dom::AsElement(sheet->ownerNode);
  dom::Document* document = owner ? owner->nodeDocument : nullptr;
  const auto connected = [](const dom::Element* e) { const dom::Node* top = dom::ShadowIncludingRoot(const_cast<dom::Element*>(e)); return top && top->IsDocument(); };
  if (!document || document->mode == dom::Document::Mode::Quirks || !connected(owner)) return false;
  std::unordered_set<uint64_t> keys;
  bool everything = false;
  bool usesLayers = false;
  std::vector<std::string> registered;
  if (!DirtyKeysOfRules(sheet->rules, keys, everything, usesLayers, registered, 0, false)) return false;
  const std::vector<CssStyleSheet*> sheets = SheetsOfTree(document, document->context);
  if (usesLayers && !(sheets.size() > 0 && sheets.back() == sheet && !sheet->parentSheet)) {
    // The layers are ranked by where they are first named: the ones there are keep their ranks (and so the styles made from them stay good) when the sheet only adds
    // layers after them. That is looked at by ranking them with the sheet and without it.
    const auto ranks = [&](bool withSheet) {
      Cascade none;
      MatchContext context;
      Gatherer g{const_cast<dom::Element*>(owner), context, none};
      g.collecting = true;
      for (CssStyleSheet* s : sheets) {
        if ((!withSheet && s == sheet) || s->disabled || !MediaListMatches(s->media ? s->media->queries : std::vector<std::string>(), g.media)) continue;
        g.Rules(s->rules, kUnlayered);
      }
      g.RankLayers();
      return g.layerRank;
    };
    const std::map<std::string, int> before = ranks(false), after = ranks(true);
    for (const auto& [path, rank] : before) {
      const auto now = after.find(path);
      if (now == after.end() || now->second != rank || path.find('\x01') != std::string::npos) return false;
    }
    for (const auto& entry : after) if (entry.first.find('\x01') != std::string::npos) return false;  // (the layers with no name are numbered by where they come)
  }
  ++g_styleVersion;
  ++g_authorVersion;
  // (A sheet of a shadow tree styles its host and what is in it by more than the keys of its rules: what layout read of those is read again.)
  {
    const dom::Node* top = owner;
    while (dom::ParentOf(top)) top = dom::ParentOf(top);
    if (!top->IsDocument()) ++g_layoutSheetsVersion;
  }
  sheet->additiveAnnounced = true;
  if (!registered.empty()) {
    // A registration changes what the custom property is for every element: what is worked out of a style with a var() in it is made again, and what was worked out for the
    // custom properties of the others (which the elements under them follow by their own epochs).
    for (auto& [element, entry] : Cache()) {
      if (!entry.plain.built) continue;
      bool uses = UsesVar(entry.plain);
      for (const auto& other : entry.others) uses = uses || UsesVar(other.second);
      if (uses) {
        entry.plain.memo = std::make_shared<Memo>();
        entry.plain.resolving.clear();
        entry.plain.resolvingProps.clear();
        for (auto& other : entry.others) {
          other.second.memo = std::make_shared<Memo>();
          other.second.resolving.clear();
        }
        entry.epoch = ++g_styleEpoch;
        entry.customEpoch = entry.epoch;
        entry.inheritEpoch = entry.epoch;
      } else {
        entry.plain.memo->custom.clear();
        for (auto& other : entry.others) other.second.memo->custom.clear();
        entry.customEpoch = ++g_styleEpoch;
      }
    }
  }
  MarkDirtyByKeys(keys, everything);
  return true;
}

// A rule that script put in a sheet of the document (insertRule): the styles of the elements it can be for are made again, the others are kept (the styled-components
// of a page put a thousand of them in one by one, and each was the styles of every element made again). False (nothing done) when that cannot be told.
bool NoteRuleAdded(CssStyleSheet* sheet, CssRule* rule, CssRule* parent) {
  static const bool off = std::getenv("SOLAR_NO_ADDITIVE") != nullptr;
  if (off || !sheet || !rule || parent || sheet->disabled || !sheet->ownerNode || sheet->constructed || sheet->parentSheet || sheet->pendingAttach) return false;
  const dom::Element* owner = dom::AsElement(sheet->ownerNode);
  dom::Document* document = owner ? owner->nodeDocument : nullptr;
  const dom::Node* top = owner ? dom::ShadowIncludingRoot(const_cast<dom::Element*>(owner)) : nullptr;
  if (!document || document->mode == dom::Document::Mode::Quirks || !top || !top->IsDocument()) return false;
  if (StyleReuseFor(document).shadows) return false;
  std::unordered_set<uint64_t> keys;
  bool everything = false, usesLayers = false;
  std::vector<std::string> registered;
  const std::vector<CssRule*> one = {rule};
  if (!DirtyKeysOfRules(one, keys, everything, usesLayers, registered, 0, false) || usesLayers || !registered.empty()) return false;
  ++g_styleVersion;
  ++g_authorVersion;
  g_authorNonAdditive = g_authorVersion;  // (a rule in a sheet that was there: the sheets are not what they were, and what was found in them is found again)
  MarkDirtyByKeys(keys, everything);
  return true;
}

}  // namespace

bool NoteRuleInserted(CssStyleSheet* sheet, CssRule* rule, CssRule* parent) { return NoteRuleAdded(sheet, rule, parent); }

// Whether everything in the rules is a rule that styles the elements its selectors are for (and not what is looked up by name: keyframes, position-try, fonts, counter styles; these are of the
// elements that name them, which no key tells of).
bool OnlyKeyedRules(const std::vector<CssRule*>& rules, int depth) {
  if (depth > 8) return false;
  for (const CssRule* rule : rules) {
    switch (rule->kind) {
      case RuleKind::Style: if (!rule->rules.empty()) return false; break;
      case RuleKind::Media: case RuleKind::Supports: case RuleKind::Container:
        if (!OnlyKeyedRules(rule->rules, depth + 1)) return false;
        break;
      default: return false;
    }
  }
  return true;
}

void NoteSheetRemoved(CssStyleSheet* sheet) {
  static const bool off = std::getenv("SOLAR_NO_ADDITIVE") != nullptr;
  const auto fallback = [] { NoteStyleChange(); };
  if (off || !sheet || sheet->disabled || sheet->constructed || sheet->pendingAttach || !sheet->ownerNode) return fallback();
  const dom::Element* owner = dom::AsElement(sheet->ownerNode);
  dom::Document* document = owner ? owner->nodeDocument : nullptr;
  // (Its element is out of the document by now, or on its way: it had a sheet only while it was in one, and it is the sheets of the document that are looked at.)
  if (!document || document->mode == dom::Document::Mode::Quirks) return fallback();
  std::unordered_set<uint64_t> keys;
  bool everything = false, usesLayers = false;
  std::vector<std::string> registered;
  if (!OnlyKeyedRules(sheet->rules, 0) || !DirtyKeysOfRules(sheet->rules, keys, everything, usesLayers, registered, 0, false) || usesLayers || !registered.empty()) return fallback();
  // (The sheet is where it was in the list until its element lets go of it: what is made again is made from the sheets that are left, at the next look.)
  ++g_styleVersion;
  ++g_authorVersion;
  g_authorNonAdditive = g_authorVersion;
  g_removedSheets.insert(sheet);
  MarkDirtyByKeys(keys, everything);
}

void NoteSheetAttached(CssStyleSheet* sheet) {
  sheet->pendingAttach = false;
  const bool kept = NoteSheetAdded(sheet);
  if (!kept) NoteStyleChange();
}

void BeginSheetParse(CssStyleSheet* added) {
  if (g_sheetParsing++ == 0) g_additiveSheet = added;
  else g_additiveSheet = nullptr;  // (a sheet made while one is: nothing is told of what it changes)
}
// Script does not run in the middle of parsing a sheet (what is half made is not safe to collect): the call waits for the end of it.
void EndSheetParse() {
  if (--g_sheetParsing == 0) {
    CssStyleSheet* added = g_additiveSheet;
    g_additiveSheet = nullptr;
    if (g_styleChangedInParse) {
      g_styleChangedInParse = false;
      // A sheet that is made for an element is told of when the element has it (NoteSheetAttached): until then it is of nothing.
      if (!(added && added->pendingAttach)) NoteStyleChange();
    }
  }
  if (g_sheetParsing == 0 && g_wakeAfterParse) {
    g_wakeAfterParse = false;
    WakeAnimations();
  }
}

void NoteAnimationMention() {
  ++g_animationMentions;
  if (g_sheetParsing > 0) g_wakeAfterParse = true;
  else WakeAnimations();
}
uint64_t AnimationMentions() { return g_animationMentions; }
void SetOverlayScrollbars(bool overlay) {
  if (g_overlayScrollbars == overlay) return;
  g_overlayScrollbars = overlay;
  NoteStyleChange();
}
void NoteStyleChange() {
  // (While a sheet is being made, what it changes is told once, when it is done.)
  if (g_sheetParsing > 0) {
    g_styleChangedInParse = true;
    return;
  }
  ++g_styleVersion;
  ++g_cacheVersion;
  ++g_authorVersion;
  g_authorNonAdditive = g_authorVersion;
  ++g_layoutSheetsVersion;
}
void NoteContainerSizesChanged() {
  g_sharedStale = true;
  ++g_containerEpoch;  // (the styles that asked of a container are others than they should be: they are made again when they are asked for)
  ++g_styleVersion;    // (the styles are looked at again: all the others are good as they were)
}
// The boxes of the elements whose styles asked of a container that came to be of another size (they are below one of those), and of those above them, are not taken over as they were by the next build of the same layout (a container that came to be of
// another size: what is below it may be styled otherwise now, and the walk takes a box whole when nothing in the document under it changed).
void MarkContainerUsersForRebuild(const std::vector<dom::Element*>& changed) {
  const std::unordered_set<const dom::Node*> containers(changed.begin(), changed.end());
  for (auto& [element, entry] : Cache()) {
    if (!entry.usesContainer) continue;
    bool below = false;
    for (const dom::Node* n = dom::ParentOf(element); n && !below; n = dom::ParentOf(n)) below = containers.count(n) != 0;
    if (!below) continue;
    for (dom::Element* e = element; e; ) {
      if (e->subtreeBuilt == UINT32_MAX) break;
      e->subtreeBuilt = UINT32_MAX;
      const dom::Node* parent = dom::ParentOf(e);
      e = parent && parent->IsElement() ? const_cast<dom::Element*>(static_cast<const dom::Element*>(parent)) : nullptr;
    }
  }
}
void NoteStyleChangeForRegistry() { NoteStyleChange(); }
void NoteSizingEffect(bool containersChanged) {
  g_sizingMatters = containersChanged;
  NoteSizingVerdict(containersChanged);
}
// A new animation of sizes: layout has not looked at what it does yet, and the styles are made again until it has. (What the animations that are waiting for a verdict are is kept for it.)
void NoteSizingUnknown() { g_sizingMatters = true; }
uint64_t StyleEnvironmentStamp(dom::Document* document) {
  uint64_t h = g_authorVersion;
  h = h * 1000003 + g_styleVersion;
  h = h * 1000003 + g_cacheVersion;
  h = h * 1000003 + g_containerEpoch;
  if (document) {
    const MediaEnvironment e = EnvironmentFor(document);
    h = h * 1000003 + static_cast<uint64_t>(e.width * 8);
    h = h * 1000003 + static_cast<uint64_t>(e.height * 8);
  }
  return h | 1;
}

// Whether the element, or one above it, is a container of a size that queries ask of.
bool ElementInSizeContainer(dom::Element* element) {
  for (const dom::Node* n = element; n; n = dom::ParentOf(n)) {
    if (!n->IsElement()) continue;
    dom::Element* e = const_cast<dom::Element*>(static_cast<const dom::Element*>(n));
    const ElementStyle& style = StyleOf(e);
    const auto at = style.cascade.find("container-type");
    if (at != style.cascade.end() && at->second.entry && at->second.entry->value.find("normal") == std::string::npos && at->second.entry->value != "none") return true;
  }
  return false;
}
void NoteInheritKeyword(const std::string& name) { g_inheritKeywordProps.insert(name); }

uint64_t AnimationVersion() { return g_animationVersion; }
uint64_t LayoutAnimationVersion() { return g_layoutAnimationVersion; }
void NoteDrawAnimated() { ++g_animationVersion; }
void SetLoadThrottle(bool on) { g_loadThrottle = on; }
void NoteAnimatedStyleChange(bool affectsSizes, bool) {
  // What animations give is looked at element by element (the style of an element is made again when its animation changes, and so are those under it
  // when it is what they inherit): nothing that is kept for all of them is let go.
  ++g_animationVersion;
  ++g_layoutAnimationVersion;
  if (affectsSizes) ++g_sizingAnimation;
  // (The size of a container may be what an animation gives: layout finds the sizes, and the styles are made again by it when a container is not as large as they were made for -- and
  // while sizes are animated none is kept: see StyleReuseFor. The cache was let go of as well for each tick of an animation of sizes, which made the sheets known again, the lists of rules
  // that apply, and everything worked out, a hundred and fifty times in forty seconds on a page with a carousel.)
}
uint64_t AuthorStyleVersion() { return dom::StructureVersion() * 1000003 + g_authorVersion; }
uint64_t FlushVersion() { return AuthorStyleVersion() * 1000003 + dom::StateVersion(); }
uint64_t StyleVersion() { return g_styleVersion; }

namespace {

struct SelectorFeatures {
  bool dynamic = false;     // depends on the state of elements (hover, focus, checked...) that no change of the tree tells of
  bool has = false;         // :has(): an element depends on what is under it
  bool structural = false;  // depends on the place among the siblings
  bool sibling = false;     // + and ~
  bool stateAncestor = false;  // a state (hover, active, focus) is asked of an element that is not the subject: the elements under it depend on it
  std::vector<const CompoundSelector*> stateCompounds;  // the compounds of the elements whose state those rules ask for (the rest of such a rule is not looked at)
  bool stateUnknown = false;  // where it is asked is not known (a nested rule)
  bool nth = false;           // :nth-child() and the like: the place among the siblings by number
  bool language = false;      // :lang() or :dir()
  std::unordered_set<std::string> attributes;  // the names of the attributes that a selector looks at (in the subject or above it)
};


void ScanComplex(const ComplexSelector& selector, SelectorFeatures& f, bool inAncestor = false, const CompoundSelector* owner = nullptr);

void ScanList(const SelectorList& list, SelectorFeatures& f, bool inAncestor = false, const CompoundSelector* owner = nullptr) {
  for (const ComplexSelector& s : list) ScanComplex(s, f, inAncestor, owner);
}

bool IsStatePseudo(PseudoClass p) { return p == PseudoClass::Hover || p == PseudoClass::Active || p == PseudoClass::Focus || p == PseudoClass::FocusVisible || p == PseudoClass::FocusWithin || p == PseudoClass::Defined; }

bool HasStateIn(const SelectorList& list) {
  for (const ComplexSelector& s : list) {
    for (const CompoundSelector& c : s.compounds) {
      for (const SimpleSelector& simple : c.simples) {
        if (simple.kind == SimpleSelector::Kind::Pseudo && IsStatePseudo(simple.pseudo)) return true;
        if (simple.list && HasStateIn(*simple.list)) return true;
      }
    }
  }
  return false;
}

void ScanComplex(const ComplexSelector& selector, SelectorFeatures& f, bool inAncestor, const CompoundSelector* owner) {
  for (const Combinator c : selector.combinators) if (c == Combinator::NextSibling || c == Combinator::SubsequentSibling) f.sibling = true;
  if (selector.leading == Combinator::NextSibling || selector.leading == Combinator::SubsequentSibling) f.sibling = true;
  for (size_t compoundIndex = 0; compoundIndex < selector.compounds.size(); ++compoundIndex) {
    const CompoundSelector& compound = selector.compounds[compoundIndex];
    const bool ancestor = inAncestor || compoundIndex + 1 < selector.compounds.size();
    for (const SimpleSelector& simple : compound.simples) {
      if (simple.kind == SimpleSelector::Kind::Attribute) f.attributes.insert(Lower(simple.name));
      if (simple.kind == SimpleSelector::Kind::Lang || simple.kind == SimpleSelector::Kind::Dir) f.language = true;
      switch (simple.kind) {
        case SimpleSelector::Kind::Pseudo:
          if (ancestor && IsStatePseudo(simple.pseudo)) {
            f.stateAncestor = true;
            f.stateCompounds.push_back(owner ? owner : &compound);
          }
          switch (simple.pseudo) {
            case PseudoClass::Empty: case PseudoClass::FirstChild: case PseudoClass::LastChild: case PseudoClass::OnlyChild:
            case PseudoClass::FirstOfType: case PseudoClass::LastOfType: case PseudoClass::OnlyOfType: f.structural = true; break;
            // An upgrade of a custom element tells of nothing.
            case PseudoClass::Defined: break;
            // The rest depend on attributes (the element's and those above it), on a state that tells of its changes (hover, active and focus:
            // NoteStateChange; target: the address of the document, which is in the signature of it), or are not matched by anything yet.
            default: break;
          }
          break;
        case SimpleSelector::Kind::Has: f.has = true; if (simple.list) { ScanList(*simple.list, f, true, owner ? owner : &compound); if (HasStateIn(*simple.list)) { f.stateAncestor = true; f.stateCompounds.push_back(owner ? owner : &compound); } } break;
        case SimpleSelector::Kind::Nth: f.structural = true; f.nth = true; if (simple.list) { f.sibling = true; ScanList(*simple.list, f); } break;  // ("of S": the siblings' own attributes count)
        case SimpleSelector::Kind::Not: case SimpleSelector::Kind::Is: case SimpleSelector::Kind::Where: case SimpleSelector::Kind::Nesting:
          if (simple.list) ScanList(*simple.list, f, ancestor, owner ? owner : &compound);
          break;
        // (:host is for a shadow host and what a shadow tree gives it: those elements are not reused by their styles in any case -- `shadowed` in Validate -- and nothing else can be matched by it.)
        case SimpleSelector::Kind::Host: break;
        default: break;
      }
    }
  }
}

void ScanRules(const std::vector<CssRule*>& rules, SelectorFeatures& f, int depth) {
  if (depth > 12) { f.dynamic = true; return; }
  for (const CssRule* rule : rules) {
    if (rule->selectors) {
      ScanList(*rule->selectors, f);
      if (!rule->rules.empty() && HasStateIn(*rule->selectors)) {
        f.stateAncestor = true;  // (what is nested in it is of it)
        f.stateUnknown = true;
      }
    }
    if (rule->scopeStart()) ScanList(*rule->scopeStart(), f);
    if (rule->scopeEnd()) ScanList(*rule->scopeEnd(), f);
    ScanRules(rule->rules, f, depth + 1);
    if (rule->kind == RuleKind::Import && rule->importedSheet()) ScanRules(rule->importedSheet()->rules, f, depth + 1);
  }
}

// Whether the selectors in a list have a place by number or a sibling before in them anywhere.
bool ListAsksPlace(const SelectorList& list) {
  for (const ComplexSelector& selector : list) {
    for (const Combinator c : selector.combinators) if (c == Combinator::NextSibling || c == Combinator::SubsequentSibling) return true;
    for (const CompoundSelector& compound : selector.compounds) {
      for (const SimpleSelector& simple : compound.simples) {
        if (simple.kind == SimpleSelector::Kind::Nth || simple.kind == SimpleSelector::Kind::Has) return true;
        if (simple.list && ListAsksPlace(*simple.list)) return true;
      }
    }
  }
  return false;
}

// The elements that the selectors of a list that ask the place of the subject by number, or its siblings before it, can be for.
void NotePositionKeys(const SelectorList& list, ShareFeatures& out) {
  for (const ComplexSelector& selector : list) {
    if (selector.compounds.empty()) {
      if (std::getenv("SOLAR_STYLE_DEBUG") && !out.positionAny) std::fprintf(stderr, "a selector without compounds\n");
      out.positionAny = true;
      return;
    }
    bool asks = false;
    if (!selector.combinators.empty() && selector.combinators.size() + 1 == selector.compounds.size()) {
      const Combinator before = selector.combinators.back();
      asks = before == Combinator::NextSibling || before == Combinator::SubsequentSibling;
    }
    if (selector.leading == Combinator::NextSibling || selector.leading == Combinator::SubsequentSibling) asks = true;
    const CompoundSelector& subject = selector.compounds.back();
    for (const SimpleSelector& simple : subject.simples) {
      if (simple.kind == SimpleSelector::Kind::Nth || simple.kind == SimpleSelector::Kind::Has) asks = true;
      if (simple.list && ListAsksPlace(*simple.list)) asks = true;
    }
    if (!asks) continue;
    bool found = false;
    for (const SimpleSelector& simple : subject.simples) {
      if (simple.kind == SimpleSelector::Kind::Id) { out.positionKeys.insert(KeyHash(1, simple.name, false)); found = true; break; }
    }
    if (!found) for (const SimpleSelector& simple : subject.simples) {
      if (simple.kind == SimpleSelector::Kind::Class) { out.positionKeys.insert(KeyHash(2, simple.name, false)); found = true; break; }
    }
    if (!found) for (const SimpleSelector& simple : subject.simples) {
      if (simple.kind == SimpleSelector::Kind::Type && !simple.name.empty() && simple.name != "*") { out.positionKeys.insert(KeyHash(3, simple.name, true)); found = true; break; }
    }
    if (!found) {
      if (out.positionSelectors.size() > 64) { out.positionAny = true; return; }
      out.positionSelectors.push_back(selector);
    }
  }
}

bool ComplexAsksStructure(const ComplexSelector& selector);

bool SimpleAsksStructure(const SimpleSelector& simple) {
  if (simple.kind == SimpleSelector::Kind::Nth || simple.kind == SimpleSelector::Kind::Has) return true;
  if (simple.kind == SimpleSelector::Kind::Pseudo) {
    switch (simple.pseudo) {
      case PseudoClass::Empty: case PseudoClass::FirstChild: case PseudoClass::LastChild: case PseudoClass::OnlyChild:
      case PseudoClass::FirstOfType: case PseudoClass::LastOfType: case PseudoClass::OnlyOfType: return true;
      default: break;
    }
  }
  if (simple.list) for (const ComplexSelector& inner : *simple.list) if (ComplexAsksStructure(inner)) return true;
  return false;
}

bool ComplexAsksStructure(const ComplexSelector& selector) {
  for (const Combinator c : selector.combinators) if (c == Combinator::NextSibling || c == Combinator::SubsequentSibling) return true;
  if (selector.leading == Combinator::NextSibling || selector.leading == Combinator::SubsequentSibling) return true;
  for (const CompoundSelector& compound : selector.compounds) for (const SimpleSelector& simple : compound.simples) if (SimpleAsksStructure(simple)) return true;
  return false;
}

bool SimpleIsNested(const SimpleSelector& simple) {
  if (simple.kind == SimpleSelector::Kind::Nesting) return true;
  if (simple.list) for (const ComplexSelector& inner : *simple.list) for (const CompoundSelector& compound : inner.compounds) for (const SimpleSelector& s : compound.simples) if (SimpleIsNested(s)) return true;
  return false;
}

// The elements that the selectors that ask of the tree around an element (its place, its siblings before it, what is under it) can be for: the keys of each compound of a selector
// that asks it -- not only the subject, an element above it that has a sibling before it styles what is under it. A compound that has no key of its own is looked at by what it matches.
bool KeysOfCompound(const CompoundSelector& compound, std::unordered_set<uint64_t>& out, int depth);

bool SimpleAsksPlace(const SimpleSelector& simple);
void NoteStructureKeys(const SelectorList& list, ShareFeatures& out) {
  for (const ComplexSelector& selector : list) {
    if (selector.compounds.empty()) { out.structureAny = true; return; }
    if (!ComplexAsksStructure(selector)) continue;
    for (const CompoundSelector& compound : selector.compounds) for (const SimpleSelector& simple : compound.simples) if (SimpleIsNested(simple)) { out.structureAny = true; return; }  // (what a nested rule is for is its parent's)
    for (size_t at = 0; at < selector.compounds.size(); ++at) {
      const CompoundSelector& compound = selector.compounds[at];
      const Combinator before = at == 0 ? selector.leading : selector.combinators[at - 1];
      bool asks = before == Combinator::NextSibling || before == Combinator::SubsequentSibling;
      for (const SimpleSelector& simple : compound.simples) if (SimpleAsksStructure(simple)) asks = true;
      if (!asks) continue;
      bool found = false;
      for (const SimpleSelector& simple : compound.simples) {
        if (simple.kind == SimpleSelector::Kind::Id) { out.structureKeys.insert(KeyHash(1, simple.name, false)); found = true; break; }
      }
      if (!found) for (const SimpleSelector& simple : compound.simples) {
        if (simple.kind == SimpleSelector::Kind::Class) { out.structureKeys.insert(KeyHash(2, simple.name, false)); found = true; break; }
      }
      if (!found) for (const SimpleSelector& simple : compound.simples) {
        if (simple.kind == SimpleSelector::Kind::Type && !simple.name.empty() && simple.name != "*") { out.structureKeys.insert(KeyHash(3, simple.name, true)); found = true; break; }
      }
      if (!found) {
        // (What it asks of the tree is left out: whether the element has it now is what changes. What is left of it is what the element must be.)
        CompoundSelector stripped;
        for (const SimpleSelector& simple : compound.simples) if (!SimpleAsksStructure(simple)) stripped.simples.push_back(simple);
        if (stripped.simples.empty() || out.structureSelectors.size() >= 64) {
          // Nothing of its own to go by: a compound to the left that is of an element above it (the combinator after it goes down) and has a key.
          bool keyed = false;
          // (Only a :has() in it asks: that is asked again of the tree by itself, see Validate.)
          bool place = before == Combinator::NextSibling || before == Combinator::SubsequentSibling;
          for (const SimpleSelector& simple : compound.simples) place = place || SimpleAsksPlace(simple);
          if (!place) continue;
          bool nearest = true;  // (the first compound to the left that is above: with a child combinator it is the parent)
          for (size_t up = at; !keyed && up-- > 0;) {
            const Combinator c = selector.combinators[up];
            if (c != Combinator::Descendant && c != Combinator::Child) continue;
            keyed = KeysOfCompound(selector.compounds[up], nearest && c == Combinator::Child ? out.structureParentKeys : out.structureAncestorKeys, 0);
            nearest = false;
          }
          if (!keyed) { out.structureAny = true; return; }
          continue;
        }
        ComplexSelector single;
        single.compounds.push_back(std::move(stripped));
        out.structureSelectors.push_back(std::move(single));
      }
    }
  }
}

bool IsSiblingCombinator(Combinator c) { return c == Combinator::NextSibling || c == Combinator::SubsequentSibling; }

// Whether what a simple selector says depends on where the element is among its siblings or on it being empty. (:has() is not: each element a rule with one is for asks it again itself.)
bool SimpleAsksPlace(const SimpleSelector& simple) {
  if (simple.kind == SimpleSelector::Kind::Has) return false;
  if (simple.kind == SimpleSelector::Kind::Nth) return true;
  if (simple.kind == SimpleSelector::Kind::Pseudo && SimpleAsksStructure(simple)) return true;
  if (simple.list) {
    for (const ComplexSelector& inner : *simple.list) {
      for (const Combinator c : inner.combinators) if (IsSiblingCombinator(c)) return true;
      if (IsSiblingCombinator(inner.leading)) return true;
      for (const CompoundSelector& compound : inner.compounds) for (const SimpleSelector& nested : compound.simples) if (SimpleAsksPlace(nested)) return true;
    }
  }
  return false;
}

// The keys (id, class, type) one of which an element that matches the compound has, through & and :is() where the compound has none of its own. False where there is none to go by.
bool KeysOfCompound(const CompoundSelector& compound, std::unordered_set<uint64_t>& out, int depth) {
  for (const auto& [kind, type, bucket] : {std::tuple{SimpleSelector::Kind::Id, 1, false}, std::tuple{SimpleSelector::Kind::Class, 2, false}, std::tuple{SimpleSelector::Kind::Type, 3, true}}) {
    for (const SimpleSelector& simple : compound.simples) {
      if (simple.kind != kind || simple.name.empty() || simple.name == "*") continue;
      out.insert(KeyHash(type, simple.name, bucket));
      return true;
    }
  }
  for (const SimpleSelector& simple : compound.simples) {
    if ((simple.kind != SimpleSelector::Kind::Nesting && simple.kind != SimpleSelector::Kind::Is && simple.kind != SimpleSelector::Kind::Where) || !simple.list || depth > 6) continue;
    std::unordered_set<uint64_t> keys;
    bool all = true;
    for (const ComplexSelector& inner : *simple.list) all = all && !inner.compounds.empty() && KeysOfCompound(inner.compounds.back(), keys, depth + 1);
    if (!all || keys.empty()) continue;
    out.insert(keys.begin(), keys.end());
    return true;
  }
  return false;
}

// Notes the compounds of a selector that are of elements above the subject (all of them where `above`) and ask their place.
void NoteAboveKeys(const ComplexSelector& selector, bool above, ShareFeatures& out) {
  size_t upTo = above ? selector.compounds.size() : 0;  // the compounds before this one are of elements above the subject
  for (size_t at = 0; !above && at < selector.combinators.size(); ++at) if (!IsSiblingCombinator(selector.combinators[at])) upTo = at + 1;
  for (size_t at = 0; at < selector.compounds.size() && !out.aboveAny; ++at) {
    const CompoundSelector& compound = selector.compounds[at];
    if (at >= upTo) {
      for (const SimpleSelector& simple : compound.simples) {
        if (simple.list && simple.kind != SimpleSelector::Kind::Has) for (const ComplexSelector& inner : *simple.list) NoteAboveKeys(inner, false, out);
      }
      continue;
    }
    bool asks = IsSiblingCombinator(at == 0 ? selector.leading : selector.combinators[at - 1]) || (at < selector.combinators.size() && IsSiblingCombinator(selector.combinators[at]));
    for (const SimpleSelector& simple : compound.simples) if (SimpleAsksPlace(simple)) asks = true;
    if (!asks || KeysOfCompound(compound, out.aboveKeys, 0)) continue;
    CompoundSelector stripped;
    for (const SimpleSelector& simple : compound.simples) {
      if (SimpleIsNested(simple)) out.aboveAny = true;  // (what a nested rule is for is its parent's)
      if (!SimpleAsksPlace(simple)) stripped.simples.push_back(simple);
    }
    if (stripped.simples.empty() || out.aboveSelectors.size() >= 64) { out.aboveAny = true; return; }
    ComplexSelector single;
    single.compounds.push_back(std::move(stripped));
    out.aboveSelectors.push_back(std::move(single));
  }
}

void NoteAboveKeysOfRules(const std::vector<CssRule*>& rules, ShareFeatures& out, int depth) {
  if (depth > 12) { out.aboveAny = true; return; }
  for (const CssRule* rule : rules) {
    if (rule->selectors) {
      // (What a rule with rules nested in it is for is above what they are for.)
      const bool above = !rule->rules.empty() && rule->kind != RuleKind::Media;
      for (const ComplexSelector& selector : *rule->selectors) NoteAboveKeys(selector, above, out);
    }
    if (rule->kind == RuleKind::Scope) out.aboveAny = true;
    if (out.aboveAny) return;
    NoteAboveKeysOfRules(rule->rules, out, depth + 1);
    if (rule->kind == RuleKind::Import && rule->importedSheet()) NoteAboveKeysOfRules(rule->importedSheet()->rules, out, depth + 1);
  }
}

void NoteStructureKeysOfRules(const std::vector<CssRule*>& rules, ShareFeatures& out, int depth) {
  if (depth > 12) { out.structureAny = true; return; }
  for (const CssRule* rule : rules) {
    if (rule->selectors) {
      NoteStructureKeys(*rule->selectors, out);
      if (!rule->rules.empty() && rule->kind != RuleKind::Media) {
        // (A style rule with rules inside it: they are nested in it, and what they are for is told by it as well.)
        for (const ComplexSelector& selector : *rule->selectors) if (ComplexAsksStructure(selector)) { out.structureAny = true; return; }
      }
    }
    if (rule->kind == RuleKind::Scope) { out.structureAny = true; return; }
    NoteStructureKeysOfRules(rule->rules, out, depth + 1);
    if (rule->kind == RuleKind::Import && rule->importedSheet()) NoteStructureKeysOfRules(rule->importedSheet()->rules, out, depth + 1);
  }
}

void NotePositionKeysOfRules(const std::vector<CssRule*>& rules, ShareFeatures& out, int depth) {
  if (depth > 12) {
    if (std::getenv("SOLAR_STYLE_DEBUG") && !out.positionAny) std::fprintf(stderr, "rules nested too deep\n");
    out.positionAny = true;
    return;
  }
  for (const CssRule* rule : rules) {
    if (rule->selectors) {
      NotePositionKeys(*rule->selectors, out);
    }
    if (rule->kind == RuleKind::Scope) {
      if (std::getenv("SOLAR_STYLE_DEBUG") && !out.positionAny) std::fprintf(stderr, "a scope rule\n");
      out.positionAny = true;
    }
    NotePositionKeysOfRules(rule->rules, out, depth + 1);
    if (rule->kind == RuleKind::Import && rule->importedSheet()) NotePositionKeysOfRules(rule->importedSheet()->rules, out, depth + 1);
  }
}

}  // namespace

uint64_t SheetsVersion() { return g_authorVersion; }
uint64_t LayoutSheetsVersion() { return g_layoutSheetsVersion; }
uint64_t StyleCacheVersion() { return g_cacheVersion; }

uint64_t StyleEpochOf(dom::Element* element) {
  if (NewEngine() && InDocumentTree(element)) return DocumentEngine(element).EpochOf(element);
  StyleOf(element);
  return EntryOf(element).epoch;
}

void WatchStyle(dom::Element* element) {
  if (NewEngine() && InDocumentTree(element)) DocumentEngine(element).Watch(element);
}

uint64_t StyleEpochOfConnected(dom::Element* element) {
  if (NewEngine()) return DocumentEngine(element).EpochOf(element);
  return StyleEpochOf(element);
}

uint64_t KnownStyleEpochOfConnected(dom::Element* element) {
  if (!NewEngine()) return 0;
  return DocumentEngine(element).KnownEpochOf(element);
}

std::optional<bool> DisplayNoneOfConnected(dom::Element* element) {
  static const style::PropertyId displayId = style::PropertyIdOf("display");
  dom::Document* document = element->nodeDocument;
  // (Only where reading the computed value would come to the engine's style as it is: no container to bring layout up to date for, no starting style, nothing held back.)
  if (!NewEngine() || g_engineAsking || !document || document->containerQueriesSeen || AnimatedValuesSuppressed() || StartingStyleFor(element, "")) return std::nullopt;
  g_engineAsking = true;
  const std::shared_ptr<const style::ComputedStyle> mine = DocumentEngine(element).StyleOf(element);
  g_engineAsking = false;
  if (!mine) return std::nullopt;
  const std::optional<style::Value> display = mine->Get(displayId);
  if (!display) return std::nullopt;
  return display->Text() == "none";
}

bool LonghandTextsOfConnected(dom::Element* element, const uint16_t* ids, size_t count, std::string* out) {
  static const bool off = std::getenv("SOLAR_ANIM_MASK_EACH") != nullptr;
  if (off) return false;
  return LonghandTextsOfConnected(element, std::string(), ids, count, out);
}

std::shared_ptr<const style::ComputedStyle> ReadableStyleOfConnected(dom::Element* element, const std::string& pseudo) {
  const bool own = pseudo.empty();
  if (!own && pseudo != "before" && pseudo != "after" && pseudo != "marker") return nullptr;
  dom::Document* document = element->nodeDocument;
  // (Where EngineValue reads the element's own style as it is, and nothing before it brings layout up to date: as DisplayNoneOfConnected.)
  if (!NewEngine() || g_engineAsking || !document || document->containerQueriesSeen || !InDocumentTree(element) || StartingStyleFor(element, pseudo)) return nullptr;
  // (And where ComputedValue would neither bring what animations give up to date first nor note that the document has some: its flush has nothing to do, and the
  // document is known to declare them.)
  if (!document->animationStyleSeen || (document->styleFlush && !StyleFlushSuppressed() && document->styleFlushedVersion != FlushVersion())) return nullptr;
  dom::CommittedViewScope view;
  g_engineAsking = true;
  std::shared_ptr<const style::ComputedStyle> mine = own ? DocumentEngine(element).StyleOf(element) : DocumentEngine(element).PseudoStyleOf(element, pseudo);
  g_engineAsking = false;
  if (mine && AnimatedValuesSuppressed()) mine = style::ComputedStyle::Still(mine);
  return mine;
}

bool LonghandTextsOfConnected(dom::Element* element, const std::string& pseudo, const uint16_t* ids, size_t count, std::string* out) {
  const std::shared_ptr<const style::ComputedStyle> mine = ReadableStyleOfConnected(element, pseudo);
  if (!mine) return false;
  return LonghandTextsOfStyle(*mine, ids, count, out);
}

bool LonghandTextsOfStyle(const style::ComputedStyle& mine, const uint16_t* ids, size_t count, std::string* out) {
  for (size_t i = 0; i < count; ++i) {
    if (ids[i] == style::kNoProperty || IsShorthandProperty(style::Definition(ids[i]))) return false;
    const std::optional<style::Value> value = mine.Get(ids[i]);
    if (!value) return false;
    out[i] = value->Text();
  }
  return true;
}

uint64_t StyleEpochsOf(dom::Element* element, uint64_t& structEpoch) {
  if (NewEngine() && InDocumentTree(element)) return structEpoch = DocumentEngine(element).EpochOf(element);
  StyleOf(element);
  const auto& entry = EntryOf(element);
  structEpoch = entry.structEpoch;
  return entry.epoch;
}

uint64_t StructEpochOf(dom::Element* element) {
  if (NewEngine() && InDocumentTree(element)) return DocumentEngine(element).EpochOf(element);
  StyleOf(element);
  return EntryOf(element).structEpoch;
}

std::shared_ptr<void> SharedStyleToken(Quanta::Context&, dom::Element* element, const std::string& pseudo) {
  if (NewEngine()) {
    // (Elements made of the same share the style itself.)
    if (AnimatedValuesSuppressed() || StartingStyleFor(element, pseudo) || !InDocumentTree(element) || (!pseudo.empty() && pseudo != "before" && pseudo != "after" && pseudo != "marker")) return nullptr;
    style::Engine& engine = DocumentEngine(element);
    const std::shared_ptr<const style::ComputedStyle> mine = pseudo.empty() ? engine.StyleOf(element) : engine.PseudoStyleOf(element, pseudo);
    return mine->Moving() || !mine->Shareable() ? nullptr : std::const_pointer_cast<style::ComputedStyle>(mine);
  }
  if (AnimatedValuesSuppressed() || StartingStyleFor(element, pseudo)) return nullptr;
  dom::Node* tree = dom::ShadowIncludingRoot(element);
  if (!tree || !tree->IsDocument()) return nullptr;
  ElementStyle& style = StyleOf(element, pseudo);
  if (!style.built) return nullptr;  // (the style is made by asking for a value, as ever)
  return style.memo;
}

std::vector<ComplexSelector>& StateCompounds() {
  static std::vector<ComplexSelector> compounds;
  return compounds;
}
bool& StateUnknown() {
  static bool unknown = false;
  return unknown;
}

StyleReuse StyleReuseFor(dom::Document* document) {
  // (The new engine's numbers change with whatever the element's style is made from: nothing else is to be asked.)
  if (NewEngine()) return StyleReuse{true, false, false, dom::HasShadowTrees(), false, false};
  struct Entry {
    dom::Document* document = nullptr;
    uint64_t author = 0;
    std::shared_ptr<const std::vector<CssStyleSheet*>> sheets;
    StyleReuse reuse;
    SelectorFeatures features;  // of the sheets above (not of the user agent's)
  };
  static Entry entry;
  StyleReuse none;
  // (Adopted style sheets are in the sheets: the array tells of every change of it. A container query is of a size that layout finds, not of the elements.)
  // (A container query is of a size that layout finds: when sizes are being animated, the styles are made anew.)
  // (Only while the animations of sizes are the reason for containers to be of other sizes: when layout has looked and found none, as with a carousel whose items grow, the styles are kept
  // as they are for any other reason to keep them. A container that comes to be of another size has every style made again, at that moment, whatever this says.)
  if (!document || (document->containerQueriesSeen && AnyAnimationAffectsSizes() && g_sizingMatters)) return none;
  // (The list that is kept for the tree, not a copy of it for each element that asks: with a hundred style sheets that was most of what this did when nothing had changed.)
  const std::shared_ptr<const std::vector<CssStyleSheet*>> sheetsShared = SheetsOfTreeShared(document, document->context);
  const std::vector<CssStyleSheet*>& sheets = *sheetsShared;
  if (entry.document == document && entry.author == g_authorVersion && (entry.sheets == sheetsShared || (entry.sheets && *entry.sheets == sheets)) && entry.reuse.shadows == dom::HasShadowTrees()) return entry.reuse;
  // The user agent's rules are the same each time: looked at once.
  static const SelectorFeatures ua = [] {
    SelectorFeatures found;
    for (const UserAgentRule& rule : UserAgentRules()) ScanList(rule.selectors, found);
    return found;
  }();
  // Sheets that came to the document as they were (a page that puts one style element after another into itself, a hundred and more of them) are looked at alone, and what they have is
  // added to what the sheets there were have: every sheet that came was a look at every rule of every sheet of the page, and a page of tens of thousands of rules did that a hundred times.
  bool incremental = entry.document == document && entry.author >= g_authorNonAdditive && entry.sheets && entry.reuse.shadows == dom::HasShadowTrees() && !std::getenv("SOLAR_NO_INCREMENTAL_SHEETS");
  std::vector<const CssStyleSheet*> extra;
  if (incremental) {
    std::unordered_set<const CssStyleSheet*> before(entry.sheets->begin(), entry.sheets->end());
    size_t kept = 0;
    for (const CssStyleSheet* sheet : sheets) {
      if (before.count(sheet)) ++kept;
      else extra.push_back(sheet);
    }
    if (kept != before.size()) incremental = false;  // (a sheet went)
  }
  SelectorFeatures f = incremental ? entry.features : SelectorFeatures();
  const std::vector<const CssStyleSheet*> looked = incremental ? extra : std::vector<const CssStyleSheet*>(sheets.begin(), sheets.end());
  for (const CssStyleSheet* sheet : looked) ScanRules(sheet->rules, f, 0);
  {
    ShareFeatures share = incremental ? g_shareFeatures : ShareFeatures();
    share.nth = f.nth || ua.nth;
    share.language = f.language || ua.language;
    share.attributes = f.attributes;
    share.attributes.insert(ua.attributes.begin(), ua.attributes.end());
    for (const CssStyleSheet* sheet : looked) NotePositionKeysOfRules(const_cast<CssStyleSheet*>(sheet)->rules, share, 0);
    for (const CssStyleSheet* sheet : looked) NoteStructureKeysOfRules(const_cast<CssStyleSheet*>(sheet)->rules, share, 0);
    for (const CssStyleSheet* sheet : looked) NoteAboveKeysOfRules(const_cast<CssStyleSheet*>(sheet)->rules, share, 0);
    if (!incremental) {
      for (const UserAgentRule& rule : UserAgentRules()) for (const ComplexSelector& selector : rule.selectors) NoteAboveKeys(selector, false, share);
      for (const UserAgentRule& rule : UserAgentRules()) NoteStructureKeys(rule.selectors, share);
      for (const UserAgentRule& rule : UserAgentRules()) NotePositionKeys(rule.selectors, share);
    }
    g_shareFeatures = std::move(share);
  }
  entry.document = document;
  entry.author = g_authorVersion;
  entry.sheets = sheetsShared;
  entry.features = f;
  entry.reuse = {!f.dynamic, f.structural, f.sibling, dom::HasShadowTrees(), f.has, f.stateAncestor};
  StateCompounds().clear();
  StateUnknown() = f.stateUnknown;
  for (const CompoundSelector* compound : f.stateCompounds) {
    // (What is looked for is the element that has the state, whether it has it now or not: the compound without what asks for the state.)
    ComplexSelector single;
    CompoundSelector stripped;
    for (const SimpleSelector& simple : compound->simples) {
      if (simple.kind == SimpleSelector::Kind::Pseudo && IsStatePseudo(simple.pseudo)) continue;
      if (simple.list && HasStateIn(*simple.list)) continue;
      stripped.simples.push_back(simple);
    }
    single.compounds.push_back(std::move(stripped));
    StateCompounds().push_back(std::move(single));
  }
  return entry.reuse;
}

namespace {

void NotePseudoNames(const SelectorList& list, std::unordered_set<std::string>& names) {
  for (const ComplexSelector& selector : list) {
    for (const CompoundSelector& compound : selector.compounds) {
      for (const SimpleSelector& simple : compound.simples) {
        if (simple.kind == SimpleSelector::Kind::PseudoElement) names.insert(simple.name);
        if (simple.list) NotePseudoNames(*simple.list, names);
      }
    }
  }
}

void NotePseudoNamesOfRules(const std::vector<CssRule*>& rules, std::unordered_set<std::string>& names, int depth) {
  if (depth > 40) return;
  for (const CssRule* rule : rules) {
    if (rule->selectors) NotePseudoNames(*rule->selectors, names);
    if (rule->scopeStart()) NotePseudoNames(*rule->scopeStart(), names);
    if (rule->scopeEnd()) NotePseudoNames(*rule->scopeEnd(), names);
    NotePseudoNamesOfRules(rule->rules, names, depth + 1);
    if (rule->importedSheet()) NotePseudoNamesOfRules(rule->importedSheet()->rules, names, depth + 1);
  }
}

// The keys (id, class, type) of the elements that the rules for each pseudo-element are for; or that they could be for any element (a selector with no key).
struct PseudoKeys {
  std::unordered_set<uint64_t> keys;
  std::vector<ComplexSelector> matchers;  // the selectors with no key, without their pseudo-element: what they match is what they are for
  bool any = false;
};

// `contentDeclared` says whether the rule gives a content (or `all`): without one a ::before or ::after is not a box, so the rule is for no such element.
void NotePseudoKeys(const SelectorList& list, std::unordered_map<std::string, PseudoKeys>& out, bool contentDeclared = true) {
  for (const ComplexSelector& selector : list) {
    if (selector.compounds.empty()) continue;
    const CompoundSelector& subject = selector.compounds.back();
    std::vector<const std::string*> names;
    bool awkward = false;
    for (const SimpleSelector& simple : subject.simples) {
      if (simple.kind == SimpleSelector::Kind::PseudoElement) names.push_back(&simple.name.str());
      if (simple.kind == SimpleSelector::Kind::Host || simple.kind == SimpleSelector::Kind::Unknown || simple.kind == SimpleSelector::Kind::Nesting) awkward = true;
    }
    // (A pseudo-element in a compound that is not the last of a selector, or in an argument, is for no element by itself: the names are noted by the first function.)
    if (names.empty()) continue;
    bool found = false;
    uint64_t key = 0;
    if (!awkward) {
      for (const SimpleSelector& simple : subject.simples) {
        if (simple.kind == SimpleSelector::Kind::Id) { key = KeyHash(1, simple.name, false); found = true; break; }
      }
      if (!found) for (const SimpleSelector& simple : subject.simples) {
        if (simple.kind == SimpleSelector::Kind::Class) { key = KeyHash(2, simple.name, false); found = true; break; }
      }
      if (!found) for (const SimpleSelector& simple : subject.simples) {
        if (simple.kind == SimpleSelector::Kind::Type && !simple.name.empty() && simple.name != "*") { key = KeyHash(3, simple.name, true); found = true; break; }
      }
    }
    for (const std::string* name : names) {
      if (!contentDeclared && (*name == "before" || *name == "after")) continue;
      PseudoKeys& entry = out[*name];
      if (found) {
        entry.keys.insert(key);
        continue;
      }
      // No key: what the selector matches, with the pseudo-element taken off, is what it is for (not what reaches into other trees, or looks at what is below).
      bool simple = !awkward && entry.matchers.size() < 256;
      for (const CompoundSelector& compound : selector.compounds) {
        for (const SimpleSelector& s : compound.simples) {
          if (s.kind == SimpleSelector::Kind::Has || s.kind == SimpleSelector::Kind::Host || s.kind == SimpleSelector::Kind::Unknown || s.kind == SimpleSelector::Kind::Nesting) simple = false;
          if (s.kind == SimpleSelector::Kind::Pseudo && s.pseudo == PseudoClass::Scope) simple = false;
          if (s.kind == SimpleSelector::Kind::PseudoElement && (s.name == "part" || s.name == "slotted")) simple = false;
        }
      }
      if (!simple) {
        entry.any = true;
        continue;
      }
      ComplexSelector copy = selector;
      std::vector<SimpleSelector>& simples = copy.compounds.back().simples;
      for (auto it = simples.begin(); it != simples.end();) {
        if (it->kind == SimpleSelector::Kind::PseudoElement) it = simples.erase(it);
        else ++it;
      }
      entry.matchers.push_back(std::move(copy));
    }
  }
}

void NotePseudoKeysOfRules(const std::vector<CssRule*>& rules, std::unordered_map<std::string, PseudoKeys>& out, int depth) {
  if (depth > 40) return;
  for (const CssRule* rule : rules) {
    if (rule->selectors) {
      bool declares = !rule->rules.empty() || !rule->style;  // (what is nested may give one)
      if (rule->style && rule->style->items.Pending()) declares = declares || (rule->style->items.PendingFlags() & DeclarationItems::kForPseudo);  // (kept as text: see PendingKind)
      else if (rule->style) for (const DeclarationEntry& entry : rule->style->items) if (entry.name == "content" || entry.name == "all" || !entry.pendingShorthand.empty()) { declares = true; break; }
      NotePseudoKeys(*rule->selectors, out, declares);
    }
    NotePseudoKeysOfRules(rule->rules, out, depth + 1);
    if (rule->importedSheet()) NotePseudoKeysOfRules(rule->importedSheet()->rules, out, depth + 1);
  }
}

// Whether a rule of the document's sheets or of the user agent's could be for a pseudo-element of that name, and for the element (a document with no shadow trees only).
// A number that changes with the rules of the sheets of a tree (not with each change of the tree: what is made of the rules is kept while they are the same).
uint64_t RulesVersionOf(dom::Node* tree, Quanta::Context* ctx) {
  return (static_cast<uint64_t>(g_authorVersion) * 1000003 + g_styleVersion) * 1000003 + SheetsSignature(*SheetsOfTreeShared(tree, ctx));
}

bool PseudoMayHaveRulesFor(dom::Element* element, const std::string& pseudo, dom::Node* tree) {
  static const std::unordered_map<std::string, PseudoKeys> ua = [] {
    std::unordered_map<std::string, PseudoKeys> keys;
    for (const UserAgentRule& rule : UserAgentRules()) {
      bool declares = false;
      for (const DeclarationEntry& entry : rule.declarations) if (entry.name == "content" || entry.name == "all" || !entry.pendingShorthand.empty()) { declares = true; break; }
      NotePseudoKeys(rule.selectors, keys, declares);
    }
    return keys;
  }();
  static std::unordered_map<const dom::Node*, std::pair<uint64_t, std::unordered_map<std::string, PseudoKeys>>> cache;
  const uint64_t version = RulesVersionOf(tree, element->nodeDocument->context);
  auto found = cache.find(tree);
  if (found == cache.end() || found->second.first != version) {
    std::unordered_map<std::string, PseudoKeys> keys;
    for (CssStyleSheet* sheet : SheetsOfTree(tree, element->nodeDocument->context)) NotePseudoKeysOfRules(sheet->rules, keys, 0);
    if (cache.size() > 64) cache.clear();
    found = cache.insert_or_assign(tree, std::make_pair(version, std::move(keys))).first;
  }
  const ElementKeys own(element);
  if (!own.usable) return true;
  const std::unordered_map<std::string, PseudoKeys>* const tables[] = {&ua, &found->second.second};
  for (const auto* table : tables) {
    const auto entry = table->find(pseudo);
    if (entry == table->end()) continue;
    if (entry->second.any) return true;
    for (uint64_t key : own.keys) {
      if (entry->second.keys.count(key)) return true;
    }
    if (!entry->second.matchers.empty()) {
      MatchContext context;
      for (const ComplexSelector& selector : entry->second.matchers) {
        if (MatchesComplex(selector, element, context)) return true;
      }
    }
  }
  return false;
}

// Whether a rule of the document's sheets or of the user agent's could be for a pseudo-element of that name (a document with no shadow trees only).
bool PseudoNameMayHaveRules(dom::Element* element, const std::string& pseudo) {
  if (!element->nodeDocument) return true;
  // (An element that has a shadow tree or is assigned to a slot has the rules of other trees too; one in a shadow tree is of a tree that is not the document: below.)
  if (dom::HasShadowTrees() && (element->ShadowRootInView() || dom::AssignedSlotOf(element))) return true;
  // (The root is the same for the children of one parent, which come one after the other.)
  static const dom::Node* lastParent = nullptr;
  static dom::Node* lastTree = nullptr;
  static uint64_t lastVersion = 0;
  dom::Node* tree = nullptr;
  if (dom::ParentOf(element) && dom::ParentOf(element) == lastParent && lastVersion == dom::DocumentVersion()) {
    tree = lastTree;
  } else {
    tree = dom::ShadowIncludingRoot(element);
    lastParent = dom::ParentOf(element);
    lastTree = tree;
    lastVersion = dom::DocumentVersion();
  }
  if (!tree || !tree->IsDocument()) return true;
  static const std::unordered_set<std::string> ua = [] {
    std::unordered_set<std::string> names;
    for (const UserAgentRule& rule : UserAgentRules()) NotePseudoNames(rule.selectors, names);
    return names;
  }();
  const bool inUserAgent = ua.count(pseudo) > 0;  // (which elements the rules of the user agent are for is looked at below, with the author's)
  static std::unordered_map<const dom::Node*, std::pair<uint64_t, std::unordered_set<std::string>>> cache;
  const uint64_t version = RulesVersionOf(tree, element->nodeDocument->context);
  auto found = cache.find(tree);
  if (found == cache.end() || found->second.first != version) {
    std::unordered_set<std::string> names;
    for (CssStyleSheet* sheet : SheetsOfTree(tree, element->nodeDocument->context)) NotePseudoNamesOfRules(sheet->rules, names, 0);
    if (cache.size() > 64) cache.clear();
    found = cache.insert_or_assign(tree, std::make_pair(version, std::move(names))).first;
  }
  if (found->second.second.count(pseudo) == 0 && !inUserAgent) return false;
  return PseudoMayHaveRulesFor(element, pseudo, tree);
}

}  // namespace

bool HasPseudoStyle(dom::Element* element, const std::string& pseudo) {
  const bool typed = NewEngine() && InDocumentTree(element) && (pseudo == "before" || pseudo == "after" || pseudo == "marker");
  // (The engine says of ::before and ::after from the indexes of its rules, which is closer and cheaper.)
  if (!(typed && pseudo != "marker") && !PseudoNameMayHaveRules(element, pseudo)) return false;
  if (typed) {
    if (pseudo != "marker" && !DocumentEngine(element).MayGiveContent(element, true)) return false;
    const std::shared_ptr<const style::ComputedStyle> mine = DocumentEngine(element).PseudoStyleOf(element, pseudo);
    if (mine->Winners().empty() && mine->CustomWinners().empty()) return false;
    static const style::PropertyId content = style::PropertyIdOf("content");
    return pseudo == "marker" || std::any_of(mine->Winners().begin(), mine->Winners().end(), [](const style::Won& w) { return w.property == content; });
  }
  ElementStyle& style = StyleOf(element, pseudo);
  if (!style.built) {
    Build(element, style, pseudo);
    if (!style.cascade.empty() || pseudo == "marker") Share(element, style, pseudo);
  }
  if (style.cascade.empty()) return false;
  // ::before and ::after are only there with a content: where no rule gives one (a reset that is for every element says box-sizing of both) there is nothing to make a
  // box of, and the style of it is not worth working out.
  if ((pseudo == "before" || pseudo == "after") && !style.cascade.count("content") && !style.cascade.count("all")) return false;
  return true;
}

int PseudoStylesPossible(dom::Element* element) {
  // (HasPseudoStyle's first looks, which are cheap: where one says no, it says no.)
  static const std::string names[] = {"before", "after", "marker"};
  const bool typed = NewEngine() && InDocumentTree(element);
  int mask = 0;
  for (int i = 0; i < 3; ++i) {
    bool possible;
    if (typed && i < 2) possible = DocumentEngine(element).MayGiveContent(element, true);
    else possible = PseudoNameMayHaveRules(element, names[i]);
    if (possible) mask |= 2 << i;
  }
  return mask;
}

bool HasBeforeOrAfterStyle(dom::Element* element) {
  static const std::string before = "before", after = "after";
  if (NewEngine() && InDocumentTree(element) && !DocumentEngine(element).MayGiveContent(element, true)) return false;
  return HasPseudoStyle(element, before) || HasPseudoStyle(element, after);
}

void ViewportScrollbars(Quanta::Context& ctx, dom::Document* document, double& vertical, double& horizontal, ViewportAuto* autos) {
  vertical = ViewportScrollbarsWith(document, [&](dom::Element* e, const char* p) { return ComputedValue(ctx, e, p); }, horizontal, autos);
}

namespace {

bool DeclaresAnimationProperty(const CssDeclarations& declarations) {
  if (declarations.items.Pending()) return declarations.items.PendingFlags() & DeclarationItems::kStartsAnimation;  // (a rule left as text says from its text: see PendingKind)
  for (const DeclarationEntry& entry : declarations.items) {
    // (Only what can start something counts: a name of an animation, a time that is not nothing. A rule that says `none` or 0s starts nothing, and what it
    // overrides is another rule that is looked at.)
    if (entry.name == "animation-name") {
      if (entry.value != "none" && !entry.value.empty()) return true;
    } else if (entry.name == "transition-duration" || entry.name == "transition-delay") {
      if (entry.value.find("var(") != std::string::npos || entry.value.find_first_of("123456789") != std::string::npos) return true;
    } else if ((entry.name.rfind("animation", 0) == 0 || entry.name.rfind("transition", 0) == 0) && (entry.name.size() <= 10 || !entry.pendingShorthand.empty())) {
      if (entry.name == "animation" || entry.name == "transition" || !entry.pendingShorthand.empty()) return true;  // (a shorthand that is not worked out yet)
    }
  }
  return false;
}

// The rules of the sheets that declare anything about animations or transitions: a rule that does not is none of the matter of what starts them. (Conditions are
// not looked at: a rule that may apply is one that is looked at.) Not usable where a rule nested in another, or one of a scope, does.
void CollectAnimationRules(const std::vector<CssRule*>& rules, std::vector<const CssRule*>& out, bool& usable, bool nested, int depth) {
  if (depth > 12) {
    usable = false;
    return;
  }
  for (const CssRule* rule : rules) {
    switch (rule->kind) {
      case RuleKind::Style:
        if (rule->style && DeclaresAnimationProperty(*rule->style)) {
          if (nested) usable = false;
          else out.push_back(rule);
        }
        CollectAnimationRules(rule->rules, out, usable, true, depth + 1);
        break;
      case RuleKind::NestedDeclarations:
        if (rule->style && DeclaresAnimationProperty(*rule->style)) usable = false;
        break;
      case RuleKind::Media: case RuleKind::Supports: case RuleKind::Container: case RuleKind::LayerBlock: case RuleKind::StartingStyle:
        CollectAnimationRules(rule->rules, out, usable, nested, depth + 1);
        break;
      case RuleKind::Scope: {
        std::vector<const CssRule*> inside;
        bool ok = true;
        CollectAnimationRules(rule->rules, inside, ok, true, depth + 1);
        if (!inside.empty() || !ok) usable = false;
        break;
      }
      case RuleKind::Import:
        if (rule->importedSheet() && !rule->importedSheet()->disabled) CollectAnimationRules(rule->importedSheet()->rules, out, usable, nested, depth + 1);
        break;
      default: break;
    }
  }
}

}  // namespace

// Whether `now` is `before` and sheets that came as they were, and which those are (what was looked at in the sheets that were there need not be looked at again).
bool OnlyMoreSheets(const std::vector<CssStyleSheet*>& before, const std::vector<CssStyleSheet*>& now, std::vector<CssStyleSheet*>& extra) {
  extra.clear();
  std::unordered_set<const CssStyleSheet*> was(before.begin(), before.end());
  size_t kept = 0;
  for (CssStyleSheet* sheet : now) {
    if (was.count(sheet)) ++kept;
    else extra.push_back(sheet);
  }
  return kept == was.size();
}

bool AuthorSheetsHavePseudoElements(dom::Document* document) {
  if (!document) return false;
  if (dom::HasShadowTrees()) return true;
  static dom::Document* keptDocument = nullptr;
  static uint64_t keptAuthor = 0;
  static size_t keptSheets = 0;
  static bool answer = false;
  static std::vector<CssStyleSheet*> keptList;
  static std::unordered_set<std::string> keptNames;
  const std::vector<CssStyleSheet*> sheets = SheetsOfTree(document, document->context);
  if (keptDocument == document && keptAuthor == g_authorVersion && keptSheets == sheets.size()) return answer;
  // (A sheet that came as it was adds its names to the ones there are: the sheets before it are not looked at again.)
  std::vector<CssStyleSheet*> extra;
  const bool more = keptDocument == document && keptAuthor >= g_authorNonAdditive && OnlyMoreSheets(keptList, sheets, extra);
  if (!more) {
    keptNames.clear();
    extra = sheets;
  }
  for (CssStyleSheet* sheet : extra) NotePseudoNamesOfRules(sheet->rules, keptNames, 0);
  keptList = sheets;
  keptDocument = document;
  keptAuthor = g_authorVersion;
  keptSheets = sheets.size();
  answer = keptNames.count("before") || keptNames.count("after") || keptNames.count("marker");
  return answer;
}

namespace {
bool MayDeclareAnimationWith(dom::Element* element, const std::string& pseudo, const ElementKeys* given, std::optional<ElementKeys>* lazy = nullptr) {
  dom::Document* document = element->nodeDocument;
  if (!document || dom::HasShadowTrees()) return true;
  struct Kept {
    dom::Document* document = nullptr;
    uint64_t author = 0;
    uint64_t version = 0;
    std::vector<CssStyleSheet*> sheets;
    std::vector<const CssRule*> rules;
    bool usable = false;
    // The rules by the key an element must have for them to be possible (its tag, a class, an id), with the pseudo-element marker each is for, so that an element looks at
    // the rules of its own keys and not at every rule there is; `anyKey` are those that ask no key of it.
    struct Entry { const CssRule* rule; uint64_t marker; };
    std::unordered_map<uint64_t, std::vector<Entry>> byKey;
    std::vector<Entry> anyKey;
    bool indexed = false;
    // The pseudo-element markers that any entry is for (an element asked for one that none is for has nothing to look at), and whether one is for every marker.
    std::vector<uint64_t> markers;
    bool everyMarker = false;
    void Note(uint64_t marker) {
      if (marker == ~uint64_t(0)) everyMarker = true;
      else if (std::find(markers.begin(), markers.end(), marker) == markers.end()) markers.push_back(marker);
    }
  };
  static Kept kept;
  // What the sheets of the tree are is told by the version the style flush is told by (the structure of the tree and everything that changes an author style): the
  // list of them is not made, and compared, for every element that asks.
  const uint64_t version = AuthorStyleVersion();
  if (kept.document != document || kept.author != g_authorVersion || kept.version != version) {
    const std::vector<CssStyleSheet*> sheets = SheetsOfTree(document, document->context);
    kept.version = version;
    if (kept.document != document || kept.author != g_authorVersion || kept.sheets != sheets) {
      // (Sheets that came as they were: their rules are added to the ones kept, and to the index of them: the rules of the sheets before them are not looked at again.)
      std::vector<CssStyleSheet*> extra;
      if (kept.document == document && kept.usable && kept.author >= g_authorNonAdditive && OnlyMoreSheets(kept.sheets, sheets, extra)) {
        const size_t from = kept.rules.size();
        kept.author = g_authorVersion;
        kept.version = version;
        kept.sheets = sheets;
        for (const CssStyleSheet* sheet : extra) {
          if (!sheet->disabled) CollectAnimationRules(sheet->rules, kept.rules, kept.usable, false, 0);
        }
        if (kept.indexed) {
          for (size_t i = from; i < kept.rules.size(); ++i) {
            const CssRule* rule = kept.rules[i];
            if (!rule->selectors) continue;
            if (rule->quickState() == 0) WorkOutQuickKeys(*const_cast<CssRule*>(rule));
            if (rule->quickState() != 1) {
              kept.anyKey.push_back({rule, ~uint64_t(0)}), kept.Note(~uint64_t(0));
              continue;
            }
            for (size_t j = 0; j < rule->quickKeys().size(); ++j) {
              const uint64_t base = rule->quickKeys()[j] ^ rule->quickMarkers()[j];
              kept.Note(rule->quickMarkers()[j]);
if (base == 0) kept.anyKey.push_back({rule, rule->quickMarkers()[j]});
              else kept.byKey[base].push_back({rule, rule->quickMarkers()[j]});
            }
          }
        }
      } else {
        kept = Kept();
        kept.document = document;
        kept.author = g_authorVersion;
        kept.version = version;
        kept.sheets = sheets;
        kept.usable = true;
        for (const CssStyleSheet* sheet : sheets) {
          if (!sheet->disabled) CollectAnimationRules(sheet->rules, kept.rules, kept.usable, false, 0);
        }
      }
    }
  }
  if (!kept.usable) return true;
  if (const dom::Attr* inlineStyle = element->FindAttribute("", "style")) {
    if (inlineStyle->Value().find("transition") != std::string::npos || inlineStyle->Value().find("animation") != std::string::npos) return true;
  }
  MatchContext context;
  context.quirks = document->mode == dom::Document::Mode::Quirks;
  context.pseudoElement = pseudo.empty() ? nullptr : &pseudo;
  // (A rule is looked at only when the element has what its selector asks of the subject: its tag, a class, an id.)
  const uint64_t marker = PseudoMarker(context.pseudoElement);
  if (!kept.indexed) {
    kept.indexed = true;
    for (const CssRule* rule : kept.rules) {
      if (!rule->selectors) continue;
      if (rule->quickState() == 0) WorkOutQuickKeys(*const_cast<CssRule*>(rule));
      if (rule->quickState() != 1) {
        kept.anyKey.push_back({rule, ~uint64_t(0)}), kept.Note(~uint64_t(0));     // (a marker that no element asks for says "every marker")
        continue;
      }
      for (size_t j = 0; j < rule->quickKeys().size(); ++j) {
        const uint64_t base = rule->quickKeys()[j] ^ rule->quickMarkers()[j];
        kept.Note(rule->quickMarkers()[j]);
if (base == 0) kept.anyKey.push_back({rule, rule->quickMarkers()[j]});
        else kept.byKey[base].push_back({rule, rule->quickMarkers()[j]});
      }
    }
  }
  // (An element asked for a pseudo-element that no rule with animations is for has nothing to look at: its keys are not made. Keys are usable wherever the
  // document is not in quirks mode.)
  static const bool noMarkerSkipEarly = std::getenv("SOLAR_ANIM_NO_MARKER_SKIP") != nullptr;
  if (!noMarkerSkipEarly && element->nodeDocument && element->nodeDocument->mode != dom::Document::Mode::Quirks && !kept.everyMarker &&
      std::find(kept.markers.begin(), kept.markers.end(), marker) == kept.markers.end()) return false;
  std::optional<ElementKeys> own;
  if (!given && lazy) {
    if (!*lazy) lazy->emplace(element);
    given = &**lazy;
  }
  if (!given) own.emplace(element);
  const ElementKeys& keys = given ? *given : *own;
  if (keys.usable) {
    static const bool noMarkerSkip = std::getenv("SOLAR_ANIM_NO_MARKER_SKIP") != nullptr;
    if (!noMarkerSkip && !kept.everyMarker && std::find(kept.markers.begin(), kept.markers.end(), marker) == kept.markers.end()) return false;
    for (const Kept::Entry& entry : kept.anyKey) {
      if (entry.marker != ~uint64_t(0) && entry.marker != marker) continue;
      if (MatchesAny(*entry.rule->selectors, element, context)) return true;
    }
    for (uint64_t key : keys.keys) {
      const auto at = kept.byKey.find(key);
      if (at == kept.byKey.end()) continue;
      for (const Kept::Entry& entry : at->second) {
        if (entry.marker != marker) continue;
        if (MatchesAny(*entry.rule->selectors, element, context)) return true;
      }
    }
    return false;
  }
  for (const CssRule* rule : kept.rules) {
    if (!rule->selectors) continue;
    if (rule->quickState() == 0) WorkOutQuickKeys(*const_cast<CssRule*>(rule));
    if (keys.usable && rule->quickState() == 1) {
      bool possible = false;
      for (size_t j = 0; j < rule->quickKeys().size() && !possible; ++j) {
        if (rule->quickMarkers()[j] != marker) continue;
        const uint64_t base = rule->quickKeys()[j] ^ marker;
        possible = base == 0 || keys.Has(base);
      }
      if (!possible) continue;
    }
    if (MatchesAny(*rule->selectors, element, context)) return true;
  }
  return false;
}
}  // namespace

bool MayDeclareAnimation(dom::Element* element, const std::string& pseudo) { return MayDeclareAnimationWith(element, pseudo, nullptr); }

// (The keys of the element made once for its three pseudo-elements: they were made again for each, most of the cost of asking.)
int MayDeclarePseudoAnimations(dom::Element* element) {
  static const std::string names[] = {"before", "after", "marker"};
  // (Made when the first of them needs them: most elements are asked for pseudo-elements no rule with animations is for.)
  std::optional<ElementKeys> keys;
  const bool keyed = element->nodeDocument && !dom::HasShadowTrees();
  int mask = 0;
  for (int i = 0; i < 3; ++i) {
    if (MayDeclareAnimationWith(element, names[i], nullptr, keyed ? &keys : nullptr)) mask |= 2 << i;
  }
  return mask;
}

bool DeclaresAnimation(dom::Element* element, const std::string& pseudo) {
  if (NewEngine() && InDocumentTree(element) && (pseudo.empty() || pseudo == "before" || pseudo == "after" || pseudo == "marker")) {
    style::Engine& engine = DocumentEngine(element);
    if ((pseudo == "before" || pseudo == "after") && !engine.MayGiveContent(element, true)) return false;  // (no box, nothing to animate)
    const std::shared_ptr<const style::ComputedStyle> mine = pseudo.empty() ? engine.StyleOf(element) : engine.PseudoStyleOf(element, pseudo);
    // (Found once for the winners, which many styles share: the winners of every element were looked through.)
    return mine->DeclaresAnimating();
  }
  // (What a container's size makes of the rules is not in the styles yet: all are looked at.)
  if (element->nodeDocument && element->nodeDocument->containerQueriesSeen) return true;
  if (!MayDeclareAnimation(element, pseudo)) return false;
  ElementStyle& style = StyleOf(element, pseudo);
  if (!style.built) {
    Build(element, style, pseudo);
    if (!style.cascade.empty() || pseudo == "marker") Share(element, style, pseudo);
  }
  return style.cascade.count("animation-name") || style.cascade.count("transition-duration") || style.cascade.count("transition-delay");
}

namespace {
// Counted for looking at where the time of a page goes (SOLAR_TASK_DEBUG): what script asks of style, and how long that takes.
struct AskedStats {
  uint64_t calls = 0, slow = 0, fromLayout = 0, nested = 0;
  double ms = 0, layoutMs = 0;
  std::map<std::string, std::pair<uint64_t, double>> byProperty;
  ~AskedStats() {
    if (!std::getenv("SOLAR_TASK_DEBUG")) return;
    std::fprintf(stderr, "cascades built %llu (shared from a sibling %llu)\n", (unsigned long long)g_buildCount, (unsigned long long)g_shareCount);
    std::fprintf(stderr, "style asked for %llu times (%llu over 1 ms), %.0f ms in all; %llu of them from layout and painting (%.0f ms), %llu inside another ask\n", (unsigned long long)calls, (unsigned long long)slow, ms, (unsigned long long)fromLayout, layoutMs, (unsigned long long)nested);
    std::vector<std::pair<double, std::string>> top;
    for (const auto& [name, v] : byProperty) top.push_back({v.second, name + " x" + std::to_string(v.first)});
    std::sort(top.rbegin(), top.rend());
    for (size_t i = 0; i < top.size() && i < 8; ++i) std::fprintf(stderr, "    %-40s %.0f ms\n", top[i].second.c_str(), top[i].first);
  }
};
AskedStats g_asked;
}  // namespace

namespace {
// Whether the element or one above it is a container of a size. Looked at from the top down and left at the first one: the style of nothing under a container is made here, as that
// would be made before layout has its size, and kept as it was made.
bool UnderSizeContainer(dom::Element* element) {
  if (NewEngine()) return element && InDocumentTree(element) && DocumentEngine(element).InSizeContainer(element);
  std::vector<dom::Element*> path;
  for (dom::Element* e = element; e; e = FlatParent(e)) path.push_back(e);
  for (size_t i = path.size(); i-- > 0;) {
    ElementStyle& style = StyleOf(path[i]);
    if (!style.built) {  // (which rules are the element's is found when a value of it is first asked for)
      Build(path[i], style, "");
      if (!style.cascade.empty()) Share(path[i], style, "");
    }
    const auto at = style.cascade.find("container-type");
    if (at != style.cascade.end() && at->second.entry && at->second.entry->value.find("normal") == std::string::npos && at->second.entry->value != "none") return true;
  }
  return false;
}
}  // namespace

std::string ComputedValue(Quanta::Context& ctx, dom::Element* element, const std::string& property, const std::string& pseudo) {
  static const bool debug = std::getenv("SOLAR_TASK_DEBUG") != nullptr;
  const auto askedAt = debug ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
  struct Counted {
    bool on;
    std::chrono::steady_clock::time_point at;
    const std::string& property;
    bool inLayout = dom::InCommittedView();
    ~Counted() {
      if (!on) return;
      static int depthNow = 0;
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - at).count();
      ++g_asked.calls;
      if (inLayout) {
        ++g_asked.fromLayout;
        g_asked.layoutMs += ms;
      }
      if (ms > 1) ++g_asked.slow;
      g_asked.ms += ms;
      auto& entry = g_asked.byProperty[property];
      ++entry.first;
      entry.second += ms;
    }
  } counted{debug, askedAt, property};
  static int depth = 0;
  // What animations give is brought up to date first, when what it depends on has changed.
  static bool flushing = false;
  dom::Document* document = element ? element->nodeDocument : nullptr;
  const auto flush = [&]() {
    if (!document || !document->styleFlush || !document->animationStyleSeen || flushing || StyleFlushSuppressed()) return;
    const uint64_t version = FlushVersion();
    if (document->styleFlushedVersion == version) return;
    flushing = true;
    dom::CommittedViewSuspend suspend;
    Quanta::Embed::Call(ctx, Quanta::Embed::FromObject(document->styleFlush), Quanta::Embed::Undefined());
    flushing = false;
    document->styleFlushedVersion = FlushVersion();
  };
  if (depth == 0) flush();
  struct Depth {
    Depth() { ++depth; }
    ~Depth() { --depth; }
  } guard;
  struct Active {
    Quanta::Context* saved;
    explicit Active(Quanta::Context& c) : saved(g_activeContext) { g_activeContext = &c; }
    ~Active() { g_activeContext = saved; }
  } active(ctx);
  // A style that depends on the size of a container is made from the sizes layout found: layout is brought up to date first.
  static bool inLayoutHook = false;
  const auto bringLayout = [&]() {
    if (!document || !document->containerQueriesSeen || !g_layoutHook || inLayoutHook || depth != 1) return;
    // What the sizes of containers are made from: the tree, the styles (an animation of a size counts as one), the states and the window. While none of it has
    // changed since layout was last brought up to date, it has nothing new to give (what animations give that only changes how things are drawn is a new version
    // of the layout, but not a new size for a container): a walk that reads the style of each element, setting what animations give as it goes, is not a layout for each.
    struct Made {
      uint64_t document = 0, style = 0, cache = 0, state = 0, sizing = 0;
      double width = 0, height = 0;
      bool operator==(const Made& o) const { return document == o.document && style == o.style && cache == o.cache && state == o.state && sizing == o.sizing && width == o.width && height == o.height; }
    };
    static std::unordered_map<const dom::Document*, Made> brought;
    const MediaEnvironment& media = CurrentMediaEnvironment();
    const Made now{dom::DocumentVersion(), g_styleVersion, g_cacheVersion, dom::StateVersion(), g_sizingAnimation, media.width, media.height};
    const auto at = brought.find(document);
    if (at != brought.end() && at->second == now && document->layoutTree) return;
    // A query is of the containers above an element (a pseudo-element's, of its element too): the style of one under none, which never asked of one, is made of no size that layout
    // finds, and layout is not made for it. Not the first time: what the containers are is not known yet, and making styles before layout has looked is not the same as making them in
    // it. For what the animation engine reads (StyleFlushSuppressed) the element itself counts too: the layouts brought about for an animated container are what starts the transitions
    // its new size asks for. (The engine's scans forced 377 of the 379 layouts of fifty seconds of a video page, and not one found a container of another size.)
    if (element && document->layoutTree && at != brought.end() && !(NewEngine() ? InDocumentTree(element) && DocumentEngine(element).AsksContainers(element) : EntryOf(element).usesContainer) &&
        !UnderSizeContainer(pseudo.empty() && !StyleFlushSuppressed() ? FlatParent(element) : element)) return;
    // A page that is still loading and takes long to lay out (a layout at every step, for the sizes of containers, would be most of the time it takes to load) has its layout
    // brought up to date not more often than four times the time it took lets be: what is asked of its styles meanwhile is made from the sizes of the last layout.
    static std::chrono::steady_clock::time_point lastEnd;
    static double lastCostMs = 0;
    const auto began = std::chrono::steady_clock::now();
    if (g_loadThrottle && document->readyState != "complete" && lastCostMs > 100 && began < lastEnd + std::chrono::milliseconds(static_cast<long>(4 * lastCostMs))) return;
    inLayoutHook = true;
    layout::SetLayoutCause("style-hook");
    g_layoutHook(ctx, document);
    inLayoutHook = false;
    lastEnd = std::chrono::steady_clock::now();
    lastCostMs = std::chrono::duration<double, std::milli>(lastEnd - began).count();
    const MediaEnvironment& after = CurrentMediaEnvironment();
    // (Layout that changed the styles itself, because container sizes it found were not what they were made from, is not done: it asks again.)
    const Made done{dom::DocumentVersion(), g_styleVersion, g_cacheVersion, dom::StateVersion(), g_sizingAnimation, after.width, after.height};
    if (done == now) brought[document] = done;
    else brought.erase(document);
  };
  bringLayout();
  // (The style is made from the tree as it was committed, however script changes it meanwhile.)
  dom::CommittedViewScope view;
  Resolver resolver(ctx);
  // (Only the style made, with what goes with it, and no value: see PrepareStyle. The engine's style of an element of the document is made by asking for it.)
  const bool prepareOnly = &property == &PrepareProperty();
  std::string result;
  if (prepareOnly && NewEngine() && element && InDocumentTree(element) && (pseudo.empty() || pseudo == "before" || pseudo == "after" || pseudo == "marker")) {
    style::Engine& engine = DocumentEngine(element);
    if (pseudo.empty()) engine.StyleOf(element);
    else engine.PseudoStyleOf(element, pseudo);
  } else {
    result = resolver.Compute(element, prepareOnly ? std::string("display") : property, pseudo);
  }
  if (document && document->containerQueriesSeen && g_layoutHook && !inLayoutHook && depth == 1) {
    // (The first time a rule asks for a container's size, the size is not known yet: layout finds it and the style is made again.)
    static std::set<const dom::Document*> asked;
    if (asked.insert(document).second) {
      bringLayout();
      result = resolver.Compute(element, property, pseudo);
    }
  }
  if (depth == 1 && document && !document->animationStyleSeen && element) {
    bool declares = false;
    if (NewEngine() && InDocumentTree(element)) {
      declares = DeclaresAnimation(element, pseudo);
    } else {
      const ElementStyle& style = StyleOf(element, pseudo);
      declares = style.cascade.count("animation-name") || style.cascade.count("transition-property") || style.cascade.count("transition-duration");
    }
    if (declares) {
      document->animationStyleSeen = true;
      document->styleFlushedVersion = 0;
      depth = 0;
      {
        dom::CommittedViewSuspend suspend;
        flush();
      }
      depth = 1;
    }
  }
  return result;
}

const std::string& PrepareProperty() {
  static const std::string name = "display";
  return name;
}

void PrepareStyle(Quanta::Context& ctx, dom::Element* element, const std::string& pseudo) { ComputedValue(ctx, element, PrepareProperty(), pseudo); }

std::string UsedColorScheme(Quanta::Context& ctx, dom::Element* element) {
  ComputedValue(ctx, element, "color-scheme");  // (what a style flush has to do is done)
  Quanta::Context* saved = g_activeContext;
  g_activeContext = &ctx;
  dom::CommittedViewScope view;
  std::string used = Resolver(ctx).UsedScheme(element, "");
  g_activeContext = saved;
  return used;
}

namespace {
ResolvedValueHook g_resolvedHook = nullptr;
}

void SetResolvedValueHook(ResolvedValueHook hook) { g_resolvedHook = hook; }

StyleReader::StyleReader(Quanta::Context& ctx, dom::Element* element, const std::string& pseudo) : ctx_(ctx), element_(element), pseudo_(pseudo) {}
StyleReader::~StyleReader() = default;

// The style the values after the first are read from. Not one that is made for the asking (a starting style, one without animations), nor that of
// ::first-line and ::first-letter, whose values are not all the cascade's.
void StyleReader::Hold() {
  typedTried_ = true;
  if (AnimatedValuesSuppressed() || StartingStyleFor(element_, pseudo_) || pseudo_ == "first-line" || pseudo_ == "first-letter" || !element_->nodeDocument || !InDocumentTree(element_)) return;
  style::Engine& engine = DocumentEngine(element_);
  typed_ = pseudo_.empty() ? engine.StyleOf(element_) : engine.PseudoStyleOf(element_, pseudo_);
}

std::shared_ptr<const style::ComputedStyle> StyleReader::Whole() {
  if (!NewEngine()) return nullptr;
  if (!typedTried_) (void)Get("display");
  return typed_;
}

std::string StyleReader::Get(const char* property) {
  if (NewEngine()) {
    if (typed_) {
      static const std::vector<char> shorthand = [] {
        std::vector<char> out(kPropertyDefinitionCount);
        for (size_t i = 0; i < kPropertyDefinitionCount; ++i) out[i] = IsShorthandProperty(kPropertyDefinitions[i]);
        return out;
      }();
      const style::PropertyId id = style::PropertyIdOf(property);
      if (id != style::kNoProperty && !shorthand[id]) {
        if (const std::optional<style::Value> value = typed_->Get(id)) return value->Text();
      }
    } else if (!typedTried_) {
      // (The first goes the whole way: animations are brought up to date and containers laid out for it.)
      std::string value = ComputedValue(ctx_, element_, property, pseudo_);
      Hold();
      return value;
    }
    return ComputedValue(ctx_, element_, property, pseudo_);
  }
  const uint64_t now = (((dom::DocumentVersion() * 1000003 + g_styleVersion) * 1000003 + g_cacheVersion) * 1000003 + g_animationVersion) * 1000003 + dom::StateVersion();
  static const bool useNew = NewEngine();
  if (!useNew && memo_ && version_ == now && !AnimatedValuesSuppressed() && !StartingStyleFor(element_, pseudo_) &&
      (!element_->nodeDocument->animationStyleSeen || element_->nodeDocument->styleFlushedVersion == FlushVersion())) {
    const Memo& memo = *static_cast<const Memo*>(memo_.get());
    if (const auto found = memo.computed.Find(std::string_view(property))) return std::string(*found);
  }
  {
    std::string fast;
    if (pseudo_.empty() && FastUndeclared(property, now, fast)) return fast;
  }
  std::string value = ComputedValue(ctx_, element_, property, pseudo_);
  // After a first answer the style of the element is made, and what is asked next is found in it (unless the document asks for more: containers, animations).
  if (!NewEngine() && !memo_ && element_->nodeDocument && !AnimatedValuesSuppressed() && !StartingStyleFor(element_, pseudo_)) {
    dom::Node* tree = dom::ShadowIncludingRoot(element_);
    if (tree && tree->IsDocument()) {
      memo_ = StyleOf(element_, pseudo_).memo;
      version_ = (((dom::DocumentVersion() * 1000003 + g_styleVersion) * 1000003 + g_cacheVersion) * 1000003 + g_animationVersion) * 1000003 + dom::StateVersion();
    }
  }
  return value;
}

// A property that nothing declares for the element (no animation gives it, no logical property competes for it) is what the element above has when it is inherited, and its initial value when
// it is not: the answer is found in the memo of the element above (which has been read before, as styles are read from the top), without all that a declared property needs (and that the
// ones that are not declared went through for each of a hundred and thirty properties of each style).
bool StyleReader::FastUndeclared(const char* property, uint64_t now, std::string& out) {
  static const bool off = std::getenv("SOLAR_NO_FAST_UNDECLARED") != nullptr || NewEngine();
  if (off) return false;
  if (!FastInit(now)) return false;
  return FastUndeclaredFound(property, out);
}

bool StyleReader::FastInit(uint64_t now) {
  if (fastState_ == 2 && fastVersion_ == now) return false;
  if (fastState_ != 1 || fastVersion_ != now) {
    fastState_ = 2;
    fastVersion_ = now;
    cascade_ = nullptr;
    parentMemo_.reset();
    if (!element_->nodeDocument || AnimatedValuesSuppressed() || StartingStyleFor(element_, pseudo_)) return false;
    if (element_->nodeDocument->animationStyleSeen && element_->nodeDocument->styleFlushedVersion != FlushVersion()) return false;
    if (!InDocumentTree(element_)) return false;
    // (A pseudo-element inherits from the element it is of.)
    ElementStyle& style = StyleOf(element_, pseudo_);
    if (!style.built) return false;
    memo_ = style.memo;
    cascade_ = &style.cascade;
    hasLogical_ = style.hasLogical;
    dom::Element* up = pseudo_.empty() ? FlatParent(element_) : element_;
    if (up) {
      ElementStyle& above = StyleOf(up, "");
      if (above.built) parentMemo_ = above.memo;
    }
    // (StyleOf may have made the styles again: what it answered is of the version it was asked in.)
    version_ = now;
    fastState_ = 1;
    declared_.clear();
  }
  return true;
}

namespace {
// The tables by property: which are logical, which have logical ones for them.
struct LogicalTables {
  std::vector<char> logical, counterpart;
  LogicalTables() : logical(kPropertyDefinitionCount, 0), counterpart(kPropertyDefinitionCount, 0) {
    for (size_t i = 0; i < kPropertyDefinitionCount; ++i) {
      logical[i] = IsLogicalProperty(kPropertyDefinitions[i].name) ? 1 : 0;
      counterpart[i] = HasLogicalCounterparts(kPropertyDefinitions[i].name) ? 1 : 0;
    }
  }
};
const LogicalTables& Tables() {
  static const LogicalTables tables;
  return tables;
}
}  // namespace

dom::Element* StyleParentOf(dom::Element* element) { return FlatParent(element); }

std::vector<int> PropertyIndicesOf(std::initializer_list<const char*> names) {
  std::vector<int> out;
  for (const char* name : names) {
    const PropertyDefinition* definition = FindProperty(name);
    out.push_back(definition && name == std::string_view(definition->name) ? static_cast<int>(definition - kPropertyDefinitions) : -1);
  }
  return out;
}

bool DeltaPseudo(const std::string& pseudo) { return pseudo == "before" || pseudo == "after" || pseudo == "marker"; }

bool StyleReader::CanDelta() {
  static const bool off = std::getenv("SOLAR_NO_FAST_UNDECLARED") != nullptr;
  if (off || (!pseudo_.empty() && !DeltaPseudo(pseudo_))) return false;
  if (NewEngine()) {
    if (AnimatedValuesSuppressed() || StartingStyleFor(element_, pseudo_) || !InDocumentTree(element_)) return false;
    // (What the animations and the containers have to do is done first, as before.)
    ComputedValue(ctx_, element_, "display", pseudo_);
    if (!element_->AnimatedValuesInView().empty()) return false;
    Hold();
    if (!typed_) return false;
    declared_.assign(kPropertyDefinitionCount, 0);
    hasLogical_ = false;
    for (const style::Won& won : typed_->Winners()) {
      declared_[won.property] = 1;
      hasLogical_ = hasLogical_ || Tables().logical[won.property];
    }
    return true;
  }
  const uint64_t now = (((dom::DocumentVersion() * 1000003 + g_styleVersion) * 1000003 + g_cacheVersion) * 1000003 + g_animationVersion) * 1000003 + dom::StateVersion();
  // (A style is made of the values that are there for the element: it has to be made, and none of them given by an animation.)
  ComputedValue(ctx_, element_, "display", pseudo_);
  if (!FastInit(now)) return false;
  if (!element_->AnimatedValuesInView().empty()) return false;
  if (declared_.empty()) {
    declared_.assign(kPropertyDefinitionCount, 0);
    const Cascade& cascade = *static_cast<const Cascade*>(cascade_);
    for (const auto& [name, winner] : cascade) {
      (void)winner;
      const PropertyDefinition* definition = FindProperty(name);
      if (definition) declared_[static_cast<size_t>(definition - kPropertyDefinitions)] = 1;
    }
  }
  return true;
}

bool StyleReader::AnyDeclared(const std::vector<int>* properties) {
  const LogicalTables& tables = Tables();
  for (int index : *properties) {
    if (index < 0) return true;  // (not a property that is known: read)
    if (declared_[static_cast<size_t>(index)] || (hasLogical_ && tables.counterpart[static_cast<size_t>(index)])) return true;
  }
  return false;
}

bool StyleReader::DeclaredName(const char* name) {
  const PropertyDefinition* definition = FindProperty(name);
  if (!definition || name != std::string_view(definition->name)) return true;
  const size_t index = static_cast<size_t>(definition - kPropertyDefinitions);
  return declared_[index] || (hasLogical_ && Tables().counterpart[index]);
}

bool StyleReader::FastUndeclaredFound(const char* property, std::string& out) {
  // The tables by property: which are logical, which have logical ones for them.
  static const std::vector<char> logical = [] {
    std::vector<char> flags(kPropertyDefinitionCount, 0);
    for (size_t i = 0; i < kPropertyDefinitionCount; ++i) flags[i] = IsLogicalProperty(kPropertyDefinitions[i].name) ? 1 : 0;
    return flags;
  }();
  static const std::vector<char> counterpart = [] {
    std::vector<char> flags(kPropertyDefinitionCount, 0);
    for (size_t i = 0; i < kPropertyDefinitionCount; ++i) flags[i] = HasLogicalCounterparts(kPropertyDefinitions[i].name) ? 1 : 0;
    return flags;
  }();
  const std::string_view name(property);
  if (name.size() > 1 && name[0] == '-' && name[1] == '-') return false;
  const PropertyDefinition* definition = FindProperty(name);
  if (!definition) return false;
  if (name != definition->name) return false;  // (an alias is of the property it stands for: its declarations are of that name)
  const size_t index = static_cast<size_t>(definition - kPropertyDefinitions);
  if (index >= kPropertyDefinitionCount || logical[index]) return false;
  const Cascade& cascade = *static_cast<const Cascade*>(cascade_);
  if (cascade.find(name) != cascade.end()) return false;
  if (hasLogical_ && counterpart[index]) return false;
  if (!element_->AnimatedValuesInView().empty() && AnimatedValue(element_, "", std::string(name))) return false;
  Memo& own = *static_cast<Memo*>(memo_.get());
  if (definition->inherited) {
    if (!parentMemo_) return false;
    const auto found = static_cast<const Memo*>(parentMemo_.get())->computed.FindNumber(static_cast<uint16_t>(index));
    if (!found) return false;
    out.assign(found->data(), found->size());
    own.computed.SetNumber(static_cast<uint16_t>(index), out);  // (what the elements under it find in it)
  } else {
    // (Nothing inherits what is not inherited: the initial value is not kept for the element.)
    const std::string* initial = FastInitial(*definition);
    if (!initial) return false;
    out = *initial;
  }
  return true;
}

std::string ResolvedValue(Quanta::Context& ctx, dom::Element* element, const std::string& property, const std::string& pseudo) {
  std::string used;
  // The computed value is what a transition starts from the next time style changes: it is kept as far as it was read.
  const std::string computed = ComputedValue(ctx, element, property, pseudo);
  if (element && !computed.empty() && element->nodeDocument) {
    const PropertyDefinition* definition = FindProperty(property);
    if (definition && !IsShorthand(*definition)) {
      // An element with no box has no style to change from: what it has is a first style once it is rendered again. (Only styles already made are looked at.)
      bool rendered = true;
      if (property != "display") {
        const ElementStyle& made = StyleOf(element, pseudo);
        const auto display = made.memo->computed.Find("display");
        rendered = !display || *display != "none";
        if (rendered && !pseudo.empty()) {
          const ElementStyle& owner = StyleOf(element, "");
          const auto ownerDisplay = owner.memo->computed.Find("display");
          rendered = !ownerDisplay || *ownerDisplay != "none";
        }
      }
      if (rendered) element->MakeRare().lastRead[pseudo][property] = computed;
      else if (element->rare) element->rare->lastRead.erase(pseudo);
    }
  }
  if (g_resolvedHook && pseudo.empty() && element && element->nodeDocument && g_resolvedHook(ctx, element, property, pseudo, used)) return used;
  return computed;
}

const std::vector<std::string>& ComputedPropertyNames() {
  static const std::vector<std::string> names = [] {
    std::vector<std::string> list;
    for (size_t i = 0; i < kPropertyDefinitionCount; ++i) {
      const PropertyDefinition& p = kPropertyDefinitions[i];
      if (IsShorthandProperty(p) || std::string(p.name) == "all") continue;
      if (p.name[0] == '-' ) continue;
      list.push_back(p.name);
    }
    return list;
  }();
  return names;
}

std::vector<CssStyleSheet*> SheetsOfTreeRoot(dom::Node* root) {
  return SheetsOfTree(root, root->IsDocument() ? static_cast<dom::Document*>(root)->context : nullptr);
}

MediaEnvironment EnvironmentFor(const dom::Document* document) {
  MediaEnvironment environment = CurrentMediaEnvironment();
  dom::Element* frame = document ? document->frameElement : nullptr;
  if (!frame || !frame->nodeDocument || !frame->nodeDocument->context || frame->nodeDocument == document) return environment;
  if (document->frameViewportWidth >= 0) {
    environment.width = document->frameViewportWidth;
    environment.height = document->frameViewportHeight;
    return environment;
  }
  // Until it has been laid out, the size of the frame is its width and height as its style attribute gives them in px, or its attributes, or 300 by 150.
  // (Not through the cascade: this is asked while a style is being worked out.)
  std::vector<DeclarationEntry> inlineStyle;
  if (const dom::Attr* attribute = frame->FindAttribute("", "style")) inlineStyle = ParseDeclarationList(attribute->Value());
  const auto size = [&](const char* property, double fallback) {
    for (const DeclarationEntry& entry : inlineStyle) {
      if (entry.name == property && entry.value.size() > 2 && entry.value.compare(entry.value.size() - 2, 2, "px") == 0) return std::atof(entry.value.c_str());
    }
    if (const dom::Attr* attribute = frame->FindAttribute("", property)) {
      const int parsed = std::atoi(attribute->Value().c_str());
      if (parsed > 0) return static_cast<double>(parsed);
    }
    return fallback;
  };
  environment.width = size("width", 300);
  environment.height = size("height", 150);
  return environment;
}

}  // namespace solar::css

namespace solar::css {

bool StyleComputationActive() { return g_styleHolds > 0; }

void ForgetDocument(dom::Document* document) {
  if (g_lastEngineDocument == document) g_lastEngineDocument = nullptr, g_lastEngine = nullptr;
  DocumentEngines().erase(document);
  DocumentStates().erase(document);
  ForgetDocumentFonts(document);
  ForgetDocumentRegistrations(document);
  // What was kept of its elements: their styles are of nothing now.
  ClearShared();
  Cache().clear();
  ++g_cacheGeneration;
  ++g_cacheVersion;
}

}  // namespace solar::css

namespace solar::css {
namespace {

// A change of state is of the element and the ones above it alone when no rule asks for a state of an element other than its own subject, the document has no
// shadow trees, and style is kept from one change to the next.
const bool g_stateHookInstalled = [] {
  dom::g_stateIsLocalHook = [](dom::Document* document, dom::Element* element) {
    const StyleReuse reuse = StyleReuseFor(document);
    if (!reuse.allowed || reuse.shadows) return false;
    if (!reuse.stateAncestor) return true;
    if (StateUnknown()) return false;
    // The elements whose state changes are this one and the ones above it: if none is what a rule asks the state of, the elements under them are as they were.
    MatchContext context;
    context.quirks = document->mode == dom::Document::Mode::Quirks;
    for (const dom::Element* chain = element; chain; chain = dom::ParentOf(chain) ? dom::AsElement(dom::ParentOf(chain)) : nullptr) {
      for (const ComplexSelector& compound : StateCompounds()) {
        if (MatchesComplex(compound, chain, context)) {
          return false;
        }
      }
    }
    return true;
  };
  return true;
}();

}  // namespace
}  // namespace solar::css

namespace solar::css {

std::shared_ptr<const style::ComputedStyle> StillStyleOf(dom::Element* element, const std::string& pseudo) {
  if (!NewEngine() || g_engineAsking || !element->nodeDocument || !InDocumentTree(element) || StartingStyleFor(element, pseudo)) return nullptr;
  g_engineAsking = true;
  style::Engine& engine = DocumentEngine(element);
  std::shared_ptr<const style::ComputedStyle> mine = pseudo.empty() ? engine.StyleOf(element) : engine.PseudoStyleOf(element, pseudo);
  g_engineAsking = false;
  return style::ComputedStyle::Still(mine);
}

const CssRule* KeyframesRuleOf(dom::Node* tree, const std::string& name, bool& found) {
  found = false;
  if (!NewEngine() || g_engineAsking || !tree) return nullptr;
  dom::Document* document = tree->IsDocument() ? static_cast<dom::Document*>(tree) : tree->nodeDocument;
  if (!document || !document->context) return nullptr;
  found = true;
  const style::RuleSet* set = EngineRules(tree, false, document->context, EnvironmentFor(document));
  return set ? set->Keyframes(name) : nullptr;
}

std::shared_ptr<const style::ComputedStyle> ElementStyleOf(dom::Element* element) {
  if (!NewEngine() || g_engineAsking || !element->nodeDocument || !InDocumentTree(element)) return nullptr;
  g_engineAsking = true;
  std::shared_ptr<const style::ComputedStyle> mine = DocumentEngine(element).StyleOf(element);
  g_engineAsking = false;
  return mine;
}

StyleBatch::StyleBatch(dom::Document* document) {
  static const bool off = std::getenv("SOLAR_NO_STYLE_BATCH") != nullptr;
  if (off || !NewEngine() || !document) return;
  dom::Element* root = document->DocumentElement();
  if (!root) return;
  style::Engine& found = DocumentEngine(root);
  found.BeginBatch();
  engine = &found;
}

StyleBatch::~StyleBatch() {
  if (engine) static_cast<style::Engine*>(engine)->EndBatch();
}

}  // namespace solar::css

