/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "solar/style/Collect.h"
#include "solar/style/Computed.h"

// The style of the elements of a document, kept with each and made again when something it was made from changed. A change only stamps what it can reach; what is
// stale is found when a style is asked for, and a style that comes out as it was leaves what inherits from it alone.
namespace solar::style {

struct ElementStyleSlot {
  uint64_t self = 0;     // when what the element matches may last have changed
  uint64_t below = 0;    // ... and what those under it match
  uint64_t children = 0;    // ... its children
  uint64_t childTrees = 0;  // ... its children and what is under them
  struct Stamped {
    std::shared_ptr<const Invalidation::Keys> keys;
    uint64_t at;
  };
  uint64_t matched = 0;  // when it was matched
  uint64_t checked = 0;  // when it was last found to be good
  uint64_t reaches = 0;  // ... and the latest of the stamps that reach what is under it, as found then
  uint64_t outside = 0;  // which of what came from outside the style was made with
  uint64_t forChildren = 0;  // another number each time what children take from the style is another
  // The same two, for the style without what animations give: they are what the animation engine goes by, as the style of an animated element is another at every frame.
  uint64_t stillEpoch = 0, stillForChildren = 0, stillTaken = 0;
  uint64_t taken = 0;        // the parent's, as the style was made
  uint64_t stamped = 0;  // when something under it, or its children, was last stamped
  uint64_t dirty = 0;    // when something in it was last stamped: where the pass before layout has to go
  uint64_t upBound = 0;  // the latest of the stamps of those above it that its matching asks (found when it was last checked): none later than its matching is nothing to it
  bool uncommitted = false;  // stamped since the last commit, and on the engine's list of those
  bool inSizeContainer = false;  // it, or one above it in the flat tree, is a size container
  bool always = false;   // a rule asked something that changes without a word (a container's size)
  // The animation engine keeps what the element's transitions change from: a change of its style is put on the document's list of them (Document::styleWatchedChanged),
  // once until the list is taken (see Engine::Watch).
  bool watched = false, watchQueued = false;
  // The engine saw to the element's first look itself and kept what its transitions change from, and script has not taken it among the elements it has seen yet (it
  // does when the element's style is made again: see Document::animationKept).
  bool engineKept = false;
  uint32_t animations = 0;  // the version of what animations give it that the computed style has
  std::shared_ptr<const ComputedStyle> computed;
  uint64_t epoch = 0;  // another number each time the element was matched or its style made again: what was made from the style is good while it is the same
  // What few elements have (stamps for some keys only, pseudo-elements that were asked for, the rules of a root or a host): apart, so that the slot of
  // every other element is 168 bytes and not 272. Read through Few() (empty where there is none), write through MakeFew().
  struct Pseudo {
    std::string name;
    uint64_t epoch;  // of the element's style when it was made
    bool always;     // it asked a container: made again each time it is asked for
    std::shared_ptr<const ComputedStyle> computed;
  };
  struct Seldom {
    // The last three stamps again for those only that have one of some keys (for the trees: those children that do, with what is under them).
    std::vector<Stamped> belowOf, childrenOf, childTreesOf;
    std::vector<Pseudo> pseudos;
    // Of the root, and of a shadow host: the rules of the document, or of the shadow tree, as they last were.
    std::shared_ptr<const std::vector<RuleSet::Entry>> rules;
    uint64_t rulesAt = 0;  // the version they are of
  };
  std::unique_ptr<Seldom> seldom;
  const Seldom& Few() const {
    static const Seldom none;
    return seldom ? *seldom : none;
  }
  Seldom& MakeFew() {
    if (!seldom) seldom = std::make_unique<Seldom>();
    return *seldom;
  }
};

// What the engine is given of the page.
struct Sources {
  TreeRules rules;
  // The user agent's rules (and what it hides) that are for the element.
  std::function<void(const dom::Element*, const css::MatchContext&, const std::function<void(const Block&, css::Specificity)>&)> agent;
  std::function<bool(dom::Element*, const css::CssRule&, bool pseudoElement)> container;
  // The element an element inherits from.
  std::function<dom::Element*(dom::Element*)> styleParent;
  std::function<void(Environment&)> environment;
  // Whether one of the user agent's rules for a pseudo-element of the element declares content.
  std::function<bool(const dom::Element*)> agentGivesContent;
  // What of the user agent's answer for the element is not settled by the names and attributes of the element and those above it: what each such selector of
  // the rules that may be for it came to, in order, and whether it is hidden. Two elements alike in those, and alike in this, have the same rules of the agent.
  std::function<void(const dom::Element*, std::vector<uint8_t>& out)> agentState;
  // Whether a selector of the user agent's rules looks at the attribute of that name (in lower case), by its value or by whether it is there.
  std::function<bool(std::string_view)> agentLooksAt;
  // The size of the nearest size container of the element (or of the pseudo-element of it); false where there is none.
  std::function<bool(dom::Element*, bool pseudoElement, double& width, double& height, bool& vertical)> containerSize;
  // Another number whenever the rules, or what their conditions ask, may be others.
  std::function<uint64_t()> version;
  // What changes that no rule says and any element may hang on: the address, for :target.
  std::function<const std::string&()> page;
  bool quirks = false;
};

class Engine {
 public:
  explicit Engine(Sources sources) : sources_(std::move(sources)) {}

  // (Good until the engine is told of a change, or asked again.)
  const std::shared_ptr<const ComputedStyle>& StyleOf(dom::Element* element);
  // While a batch is open (the build of a box tree), what styles are made from outside the elements (the rules, the page, the environment) is not asked again at each
  // style asked for: it does not change while the boxes are made, and it was a fifth of a style that was made already.
  void BeginBatch() { ++batch_; }
  void EndBatch() {
    if (--batch_ == 0) batchChecked_ = false;
  }
  uint64_t EpochOf(dom::Element* element);
  // The element's epoch as it is, without bringing its style up to date, where that is known to be its epoch now: every style was brought up to date since the last
  // stamp (Recalc), and its style is not one made again at every ask (a container's). 0 otherwise.
  uint64_t KnownEpochOf(const dom::Element* element) const;
  // The element's style is watched from now on: each time it is made again, the element is put on its document's list (Document::styleWatchedChanged), which
  // TakeWatched empties. (The transitions of script looked at the epoch of every element they had seen at each flush: eight thousand cells of a page of code, at every hover.)
  void Watch(dom::Element* element);
  static void TakeWatched(dom::Document* document, std::vector<dom::Element*>& out);
  // The element was seen to by the engine alone (see ElementStyleSlot::engineKept), and whether it still is.
  static void NoteEngineKept(dom::Element* element);
  static bool EngineKept(const dom::Element* element);
  static void ClearEngineKept(dom::Element* element);
  // The number the style of the element has without what animations give: another only when the declared style, what it comes from outside, or what it inherits is.
  uint64_t StillEpochOf(dom::Element* element);
  // Told, for each element (and its pseudo-element, named; "" for the element itself) whose style without animations came out another: the first style counts. Null: nobody is told.
  using ChangeSink = std::function<void(dom::Element*, const std::string& pseudo)>;
  void SetChangeSink(ChangeSink sink) { sink_ = std::move(sink); }
  // Brings every style there is up to date: what layout looks at before it goes by the numbers, as it does not go where nothing says to.
  void Recalc(dom::Element* root);
  // False where no rule can give ::before or ::after of the element a content: it has no box, and nothing is matched to find that out.
  bool MayGiveContent(dom::Element* element, bool inDocument = false);  // (inDocument: the caller knows the element is in the document's tree)
  // The style of a pseudo-element of the element ("before"), on the element's.
  std::shared_ptr<const ComputedStyle> PseudoStyleOf(dom::Element* element, const std::string& pseudo);
  // The winners for the element, or for the pseudo-element of it in `context`, as a style on `parent`. `starting`: the style it comes from (@starting-style counts).
  std::shared_ptr<const ComputedStyle> Match(dom::Element* element, const css::MatchContext& context, std::shared_ptr<const ComputedStyle> parent, bool* askedContainers = nullptr, bool starting = false);

  // An attribute, a state, the children or the text of the node changed (dom::DamageFlag).
  void Changed(dom::Node* node, uint8_t flags);
  // The node was put in a tree.
  void Inserted(dom::Node* node);
  // What changed is now what a committed view reads too: what was made from the view since the change is stale.
  void Committed(bool viewChanged = true);
  // While one is held, a commit that changed nothing of the view (what the styles made marked) is not taken for a change (see Committed): for a walk that reads
  // the styles of a whole page and changes nothing.
  struct QuietCommits {
    QuietCommits() { ++quietCommits_; }
    ~QuietCommits() { --quietCommits_; }
  };
  static inline int quietCommits_ = 0;
  // How many times an element was matched, and how many times everything was made stale: how much the changes cost, for the compare mode to say.
  uint64_t matches = 0, everything = 0;

 private:
  uint64_t Ensure(dom::Element* element);
  [[gnu::noinline]] uint64_t EnsureAgain(dom::Element* element);
  // The element's style came out another: it and those above it say so.
  void Changed(dom::Element* element, ElementStyleSlot& slot);
  // What comes from outside the document, asked for once after each change.
  const Environment& Outside();
  // ... with the sizes of the element's container, for a style of these that has a unit of them; `asked` told when it has.
  Environment OutsideOf(dom::Element* element, const Winners& winners, const ComputedStyle* parent, bool pseudoElement, bool* asked);
  // Whether the element's style was made from a size of a container, or a rule's question of one; and whether it or one above it is a size container.
 public:
  bool AsksContainers(const dom::Element* element) const;
  bool InSizeContainer(dom::Element* element);

 private:
  std::shared_ptr<const ComputedStyle> Make(const dom::Element* element, std::shared_ptr<const Winners> winners, std::shared_ptr<const ComputedStyle> parent, const std::string& pseudo, bool* asked = nullptr);
  // The one there is of winners alike, or these.
  std::shared_ptr<const Winners> Interned(Winners&& winners);
  std::unordered_multimap<size_t, std::weak_ptr<const Winners>> winners_;
  size_t sweepWinnersAt_ = 1024;
  // The environment there is that says the same, or one that says this.
  std::shared_ptr<const Environment> Kept(Environment&& environment);
  std::shared_ptr<const Environment> kept_[4];
  unsigned keptNext_ = 0;
  // The stamps of a slot: of itself, of what is under it, of its children; the last two for all of them (key 0) or for those with a key.
  enum class Which : uint8_t { Self, Below, Children, ChildTrees };
  struct Uncommitted {
    std::weak_ptr<ElementStyleSlot> slot;
    const dom::Element* element;  // (good while the slot is: it is the element's)
  };
  void Apply(dom::Element* element, const Invalidation::Effect& effect);
  // The :has() that may have changed their answer for a change at `element` (`inside`: among its children).
  void ApplyHas(dom::Element* element, bool inside);
  void Everything();
  bool AnyContentRule(dom::Element* element, bool inDocument = false);
  // Stamps what the rules of a tree that came, went or changed since last time can be for. `of` is the root, or the host of the tree.
  void CheckRules(dom::Element* of, ElementStyleSlot& slot, dom::Node* tree);
  // (`keys`: null for the element itself, whose stamp asks for none.)
  void Stamp(const dom::Element* element, Which which, const std::shared_ptr<const Invalidation::Keys>& keys, uint64_t now);
  static void Put(ElementStyleSlot& slot, Which which, const std::shared_ptr<const Invalidation::Keys>& keys, uint64_t now);
  const RuleSet* Rules(dom::Node* tree, bool host);

  Sources sources_;
  ChangeSink sink_;
  // The filters of an element and those above it, one for each step of the way last gone down; good while nothing has changed.
  const AncestorFilter& FilterAbove(const dom::Element* element);
  std::vector<std::pair<const dom::Element*, AncestorFilter>> filters_;
  uint64_t filtersAt_ = 0;
  bool filtersView_ = false;
  const RuleSet* documentRules_ = nullptr;
  const dom::Node* documentRulesTree_ = nullptr;
  uint64_t documentRulesAt_ = 0;  // the version they were asked for in; 0: not asked
  bool documentRulesView_ = false;
  Invalidation features_;  // of all the rule sets asked for since they last changed
  std::vector<uint64_t> merged_;  // the serials of those already in it
  uint64_t version_ = 0;
  int batch_ = 0;
  bool batchChecked_ = false;
  std::string page_;
  uint64_t clock_ = 1;
  uint64_t all_ = 1;  // when everything may last have changed
  uint64_t epochs_ = 0;
  uint64_t stamps_ = 1;    // moved by what can make a style stale, and by nothing else (the clock moves for more)
  uint64_t recalced_ = 0;  // what it was when every style was last brought up to date
  uint64_t everything_ = 1;  // what it was when anything anywhere was last to be looked at
  void MarkDirty(const dom::Element* element, bool underneath);
  bool recalcing_ = false;
  // The keys of the elements last asked about in a pass (those above an element are asked again for each element under them): the element, its attributes' count of changes,
  // the pass, and the keys.
  struct KeyMemo {
    const dom::Element* of = nullptr;
    uint32_t version = 0;
    uint64_t pass = 0;
    std::vector<uint32_t> keys;
  };
  KeyMemo keyMemo_[8];
  uint64_t keyPass_ = 0;
  const std::vector<uint32_t>& KeysOf(const dom::Element* element, std::vector<uint32_t>& into);
  // The styles there are, by a hash of what they are made of: elements made of the same share one, and what was worked out of it.
  std::unordered_multimap<size_t, std::weak_ptr<const ComputedStyle>> shared_;
  size_t sweepAt_ = 4096;
  Environment outside_;
  uint64_t outsideAt_ = 0;  // the version it was asked for in
  bool outsideStale_ = false;  // a <meta> changed
  uint64_t outsideNumber_ = 1;  // another when what comes from outside is
  // Stamped since the last commit, each once: no longer than the elements are many.
  std::vector<Uncommitted> uncommitted_;
  bool allUncommitted_ = false;
  uint64_t committed_ = 0;  // the clock at the last commit
  bool matchedInView_ = false;  // something was matched from a committed view since then

  // Elements that are alike match alike: the names and attributes of an element and of each element above it (`Identity`, one for all the elements that have
  // the same, so that two are compared by their address), with the style of the parent, settle what every rule that is CompiledSelector::Pure says of it. What
  // the others say is asked again of the element, and where it comes out the same as for the element that was matched, its style is the one made for that.
  // (A page has the same few kinds of item many times over: a list of comments, of videos, of links. Each was matched against every rule that could be for it.)
  struct Identity {
    const Identity* parent;
    size_t hash;
    bool inDocument;  // its tree is the document's
    // The names and attributes, as two hashes of their text made by two unrelated functions (128 bits: two that differ coming out the same is not a thing to
    // plan for; the text itself was most of what a page's identities took, the attribute values of tens of thousands of elements over again).
    uint64_t first, second;
    const Identity* next;  // the next with the same hash
  };
  struct SharedMatch {
    const Identity* identity;
    std::shared_ptr<const ComputedStyle> parent, style;
    const RuleSet* rules;
    std::vector<std::pair<uint32_t, bool>> impure;
    std::vector<uint8_t> agent;
    // Of the element and those above it, the first the pointer is over or pressed on or the focus is in (null for none), when the paths of the pointer and
    // the focus were those numbered `anchorSerial`: an element alike with the same one gets the same answers from the selectors that are pure but for those.
    const dom::Element* anchor = nullptr;
    uint64_t anchorSerial = 0;
    bool anchorSelf = true;  // the element itself was on one of the paths (nothing is taken from it)
  };
  // The elements on the paths of the pointer (hovered, pressed) and of the focus, worked out again when those or the tree change, numbered.
  struct PointerPaths {
    const void* hover = nullptr;
    const void* pressed = nullptr;
    const void* focused = nullptr;
    uint64_t structure = 0, removals = 0;
    bool view = false;
    uint64_t serial = 0;
    std::vector<const void*> nodes;  // sorted
  } pointerPaths_;
  // The anchor of `element` (see SharedMatch::anchor), and whether it is the element itself.
  const dom::Element* PointerAnchor(const dom::Element* element, bool& self);
  const Identity* IdentityOf(const dom::Element* element);
  const Identity* IdentityIn(const dom::Element* element, const RuleSet* rules, bool byClock);
  void SharingFresh();
  std::unordered_map<size_t, const Identity*> identities_;
  std::deque<Identity> identityStore_;
  size_t identityCount_ = 0;
  std::unordered_map<const dom::Element*, const Identity*> identityOf_;  // (good for a clock; with SOLAR_IDENTITY_BY_CLOCK only)
  uint64_t identityClock_ = 0;
  bool identityView_ = false;
  const RuleSet* identityRules_ = nullptr;  // the document's rules the identities were made for (what their selectors look at)
  uint64_t identityVersion_ = 0;  // ... and their version
  uint32_t identityEpoch_ = 0;  // what the identities kept with the elements are good for (ElementAtoms::identityEpoch): another number for each change of the above
  std::unordered_multimap<size_t, SharedMatch> sharing_;
  size_t sharingImpure_ = 0;
  // The classes the document's rules name, as bits of their hashes (as ElementAtoms hashes a class): a class whose bit is clear is named by none (IdentityOf).
  std::vector<uint64_t> namedClasses_;
  const RuleSet* namedClassesRules_ = nullptr;
  uint64_t namedClassesVersion_ = 0;  // the selectors to be asked again, of all that sharing_ holds
  uint64_t sharingVersion_ = 0, sharingOutside_ = 0;
  bool sharingView_ = false;
 public:
  uint64_t sharedHits = 0, sharedMisses = 0;
};

}  // namespace solar::style
