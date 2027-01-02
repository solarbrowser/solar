/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <optional>
#include <memory>

#include <initializer_list>
#include <string>
#include <vector>

#include "solar/dom/Node.h"

// Style (https://drafts.csswg.org/css-cascade/, css-values): which declarations apply to an element, which of them wins,
// and the computed value each property comes to.
namespace solar::style {
class ComputedStyle;
}

namespace solar::css {
struct CssRule;

// The computed value of a longhand property for an element, as getComputedStyle answers: empty for an element that is not
// in a document, or a property that has no such value.
// Whether a declaration of content-visibility: auto has been read: then layout has the work of finding which elements are skipped.
extern bool g_contentVisibilityAutoMentioned;
// Whether what layout made of an element's style can be kept while the element, its parent and its sheets are not changed, and what else it depends on:
// the position among siblings (structural pseudo-classes) and attributes of the siblings before it (sibling combinators).
struct StyleReuse {
  bool allowed = false;
  bool structural = false;
  bool sibling = false;
  bool shadows = false;  // the document has shadow trees: the boxes are of the flat tree, which these stamps do not follow
  bool has = false;  // :has(): an element depends on what is under it (and beside it), which the stamps of the styles kept say
  bool stateAncestor = false;  // a state (hover, focus) is asked of an element that is not the subject of a rule: the ones under it depend on it
};
StyleReuse StyleReuseFor(dom::Document* document);
// A number that changes when the styles kept of the element are made anew (see Validate): what was read of them is good while it is the same.
uint64_t StyleEpochOf(dom::Element* element);
// The same, for an element known to be in a document's tree (shadow trees included): a walk down from the document does not ask each element to look up to the top.
uint64_t StyleEpochOfConnected(dom::Element* element);
// The same, where it is known without bringing styles up to date (see style::Engine::KnownEpochOf); 0 otherwise.
uint64_t KnownStyleEpochOfConnected(dom::Element* element);
// The style of the element is watched by the animation engine from now on (style::Engine::Watch), where it is the engine's.
void WatchStyle(dom::Element* element);
// Whether its computed display is none, for such an element, where that is the engine's style as it is (nullopt: ask ComputedValue).
std::optional<bool> DisplayNoneOfConnected(dom::Element* element);
// The computed values of these longhands of such an element itself (no pseudo-element), as ComputedValue gives them, read from one look at the engine's style where that is
// what ComputedValue would read: false where it is not (ask ComputedValue then). `ids` are property numbers (style::PropertyIdOf), `out` holds as many strings.
bool LonghandTextsOfConnected(dom::Element* element, const uint16_t* ids, size_t count, std::string* out);
// The same for ::before, ::after or ::marker of the element (`pseudo` empty: the element itself).
bool LonghandTextsOfConnected(dom::Element* element, const std::string& pseudo, const uint16_t* ids, size_t count, std::string* out);
// The style LonghandTextsOfConnected reads the texts from, or null where it would read none; and the texts of a style so found.
std::shared_ptr<const style::ComputedStyle> ReadableStyleOfConnected(dom::Element* element, const std::string& pseudo);
bool LonghandTextsOfStyle(const style::ComputedStyle& style, const uint16_t* ids, size_t count, std::string* out);
// A number that changes when what the boxes of what is under the element are made from does (not for its padding, its size, its background: see StructureDiffers).
uint64_t StructEpochOf(dom::Element* element);
// Both of the above, for what asks for both: the style is found once.
uint64_t StyleEpochsOf(dom::Element* element, uint64_t& structEpoch);
// For the build of a box tree: the styles of the document's elements are asked for while nothing they are made from outside the elements changes (see style::Engine).
struct StyleBatch {
  explicit StyleBatch(dom::Document* document);
  ~StyleBatch();
  StyleBatch(const StyleBatch&) = delete;
  StyleBatch& operator=(const StyleBatch&) = delete;
  void* engine = nullptr;
};
// Changes when a style sheet or what the cascade depends on besides the elements does.
uint64_t SheetsVersion();
// The same, but a sheet that was added and told which elements it is for does not change it (what layout made of the styles of the others stays good).
uint64_t LayoutSheetsVersion();
uint64_t BuildCountForDebug();
std::string ValidateStatsForDebug();
// Changes when what was kept of the styles is no longer good (animations count).
uint64_t StyleCacheVersion();
// The version that animations and transitions look at: changes with the tree, the sheets and the states of elements.
uint64_t FlushVersion();
// Changes when what an animation gives changes (for what is made again from it, as a layout).
uint64_t AnimationVersion();
// Changes when an animation changed only how an element is drawn (layout is not made again for it).
uint64_t DrawAnimationVersion();
// Something is drawn another way and nothing of the tree, the styles or the sizes is (a canvas has a new picture): a new frame, and no more.
void NoteDrawChange();
// AnimationVersion without the changes that are only of how things are drawn: what a layout is made for.
uint64_t LayoutAnimationVersion();
// An animation gave an element something that is only drawn (the styles that were kept are made again for it, a layout is not).
void NoteDrawAnimated();
// The program shows pages while they load (the window): a page that takes long to lay out is not laid out for the sizes of containers at every step of loading.
void SetLoadThrottle(bool on);
// Whether any rule gives the pseudo-element of the element a style.
// Which of ::before, ::after and ::marker (2, 4, 8) HasPseudoStyle may say yes of: where a bit is not set, it says no.
int PseudoStylesPossible(dom::Element* element);
bool HasPseudoStyle(dom::Element* element, const std::string& pseudo);
// Whether the element has a ::before or an ::after (as HasPseudoStyle says of each): the rules that could give either content are looked at once for both.
bool HasBeforeOrAfterStyle(dom::Element* element);
// The width the vertical scrollbar or gutter of the viewport takes, and the height of the horizontal one.
// Whether the overflow of the viewport is auto on each axis (a scrollbar of that thickness comes when the contents overflow).
struct ViewportAuto {
  bool x = false, y = false;
  double thickness = 0;
};
void ViewportScrollbars(Quanta::Context& ctx, dom::Document* document, double& vertical, double& horizontal, ViewportAuto* autos = nullptr);
std::string ComputedValue(Quanta::Context& ctx, dom::Element* element, const std::string& property, const std::string& pseudo = "");
// What ComputedValue does before it reads a value (animations brought up to date, the sizes of containers found, the style made), without reading one.
void PrepareStyle(Quanta::Context& ctx, dom::Element* element, const std::string& pseudo = "");
const std::string& PrepareProperty();
// With the new engine (the default): the style the element (or its pseudo-element) has without what animations give; null where the engine has none to say.
std::shared_ptr<const style::ComputedStyle> StillStyleOf(dom::Element* element, const std::string& pseudo);
// ... and the style it has, what animations give included; null where the engine has none to say.
std::shared_ptr<const style::ComputedStyle> ElementStyleOf(dom::Element* element);
// The @keyframes rule of the name in the style sheets of the tree (a document, or a shadow root): null where there is none, and `found` false where the new engine is not the one asked.
const CssRule* KeyframesRuleOf(dom::Node* tree, const std::string& name, bool& found);
// "light" or "dark": what the system colors of the element come to.
std::string UsedColorScheme(Quanta::Context& ctx, dom::Element* element);

// Many computed values of one element (or one of its pseudo-elements) in a row: the same as ComputedValue, without what each call does around the lookup.
// The element a style is inherited from (the parent in the flat tree), or none.
// The pseudo-elements whose styles can be made from the style they inherit from and what is declared for them (see StyleReader::CanDelta): those with a box of their own under their element.
bool DeltaPseudo(const std::string& pseudo);
dom::Element* StyleParentOf(dom::Element* element);
// The numbers of properties (their places in the list of them), for asking about them without the name.
std::vector<int> PropertyIndicesOf(std::initializer_list<const char*> names);

class StyleReader {
 public:
  StyleReader(Quanta::Context& ctx, dom::Element* element, const std::string& pseudo = "");
  ~StyleReader();
  std::string Get(const char* property);
  // The element's computed style itself, for what is made from the whole of it: null where there is none to be had. What has to be done before
  // a first value is read is done.
  std::shared_ptr<const style::ComputedStyle> Whole();
  std::string Get(const std::string& property) { return Get(property.c_str()); }
  // Whether a style can be made from the style of the element above and what is declared for this element: no animation, nothing that makes the values other than the declarations.
  bool CanDelta();
  // Whether something is declared for the element for one of the properties (a logical one that is declared counts for the physical ones it may stand for).
  bool AnyDeclared(const std::vector<int>* properties);
  bool DeclaredName(const char* name);

 private:
  Quanta::Context& ctx_;
  dom::Element* element_;
  const std::string& pseudo_;
  std::shared_ptr<void> memo_;
  uint64_t version_ = 0;
  // What a property that nothing declares for the element is, found without the way a declared one is worked out (see FastUndeclared).
  bool FastUndeclared(const char* property, uint64_t now, std::string& out);
  bool FastInit(uint64_t now);
  bool FastUndeclaredFound(const char* property, std::string& out);
  std::vector<char> declared_;  // by the number of the property: something is declared for the element (see CanDelta)
  // The element's style, taken once: the values after the first are read from it and not asked for one by one.
  std::shared_ptr<const style::ComputedStyle> typed_;
  bool typedTried_ = false;
  void Hold();
  int fastState_ = 0;  // 0 not looked at, 1 it can be, 2 it cannot
  uint64_t fastVersion_ = 0;
  std::shared_ptr<void> parentMemo_;
  const void* cascade_ = nullptr;
  bool hasLogical_ = false;
};

// What getComputedStyle answers: the used value where the property has one that layout works out (the width of a box, margins in px),
// the computed value otherwise. Layout installs the hook that knows the used values.
using ResolvedValueHook = bool (*)(Quanta::Context& ctx, dom::Element* element, const std::string& property, const std::string& pseudo, std::string& out);
void SetResolvedValueHook(ResolvedValueHook hook);
std::string ResolvedValue(Quanta::Context& ctx, dom::Element* element, const std::string& property, const std::string& pseudo = "");

// The longhand properties getComputedStyle lists, in the order it lists them.
const std::vector<std::string>& ComputedPropertyNames();

// The style sheets that apply to the tree the node is the root of (a document or a shadow root), in the order of the cascade.
struct CssStyleSheet;
struct CssRule;
std::vector<CssStyleSheet*> SheetsOfTreeRoot(dom::Node* root);

// Something a style depends on changed (a sheet, a declaration): computed values are made again.
void NoteStyleChange();
// The sizes of the containers that container queries are asked of are others than the styles were made with: the styles that asked of a container are made again, and only they.
void NoteContainerSizesChanged();
void MarkContainerUsersForRebuild(const std::vector<dom::Element*>& changed);
// A style sheet is being parsed: script must not run until it is done (what is half made is not safe to collect).
double SheetParseMillis();
// `added` is a sheet that had no rules before this parse: what it adds can be told of the elements it is for, and the styles of the others are kept.
void BeginSheetParse(CssStyleSheet* added = nullptr);
void EndSheetParse();
// A sheet made for an element has been given to it: the styles of the elements it can be for are made again, and the others are kept.
void NoteSheetAttached(CssStyleSheet* sheet);
// A sheet that is about to leave the document (its element goes or its text is made again): the styles of the elements it can be for are made again, the others are kept; else all.
void NoteSheetRemoved(CssStyleSheet* sheet);
// A rule put in a sheet of the document by script: the styles of the elements it can be for are made again. False when that cannot be told (the caller tells of a change).
bool NoteRuleInserted(CssStyleSheet* sheet, CssRule* rule, CssRule* parent);
// Whether any declaration for the element (or its pseudo-element) is about animations or transitions: what has none has nothing to start.
bool DeclaresAnimation(dom::Element* element, const std::string& pseudo);
// Whether a rule that could apply to the element (or its pseudo-element) is about animations or transitions, worked out without making the style: false is sure.
// Whether a rule of the sheets of the document is for ::before, ::after or ::marker.
bool AuthorSheetsHavePseudoElements(dom::Document* document);
bool MayDeclareAnimation(dom::Element* element, const std::string& pseudo);
// MayDeclareAnimation for ::before, ::after and ::marker at once: a bit for each that may (2, 4, 8).
int MayDeclarePseudoAnimations(dom::Element* element);
// Scrollbars of the viewport that float over the page and take no room (a window; the tests have the ones that do).
void SetOverlayScrollbars(bool overlay);
// A document that is gone (a page that was left): what style kept for it is let go.
void ForgetDocument(dom::Document* document);
// Whether a computed style is being worked out (and holds references into what is kept of the styles): nothing that may run script or change the tree may run meanwhile, a font
// that is waited for in the middle of it is waited for by the network's loop alone.
bool StyleComputationActive();
uint64_t StyleVersion();
// An animation changed the values it gives: computed values are made again, but nothing that was declared is different.
void NoteAnimatedStyleChange(bool affectsSizes = true, bool onlyItself = false);
// A layout was made: whether the containers were found to be of other sizes than the styles were made with (while animations of sizes are running: see StyleReuseFor).
void NoteSizingEffect(bool containersChanged);
void NoteSizingUnknown();
// A number that is another when anything that styles every element changes (the sheets, a cache that was let go of, the size of a container, the window the queries are of): what a pass over
// the elements looks at again when it is not the same.
uint64_t StyleEnvironmentStamp(dom::Document* document);
bool ElementInSizeContainer(dom::Element* element);
// Keeps the computed values the element has now (of the properties that can be animated), as the style that a change of style that
// follows is compared with, which a transition starts from.
void SnapshotComputedValues(Quanta::Context& ctx, dom::Element* element);
// Layout, for the styles that depend on it (container queries): called before a computed style is read when the sizes of containers may have changed.
using LayoutHook = void (*)(Quanta::Context& ctx, dom::Document* document);
void SetLayoutHook(LayoutHook hook);
// Something declared animation-* or transition-* was parsed: how many times, so that whatever watches for animations can know
// whether there is a reason to.
void NoteAnimationMention();
// A declaration gave the property inherit, unset or revert: a change of that property of an element is one the elements under it may have from it.
void NoteInheritKeyword(const std::string& name);
// The document whose animationWake is called when there is one.
void SetAnimationWake(Quanta::Context& ctx, dom::Document* document);
uint64_t AnimationMentions();
// A number that changes with the tree and with what is declared, not with what animations give.
uint64_t AuthorStyleVersion();

// A token that elements with the same computed style have in common (they share what was worked out of them), or none: what is read of the style
// of one of them is the same for the others.
std::shared_ptr<void> SharedStyleToken(Quanta::Context& ctx, dom::Element* element, const std::string& pseudo = "");

}  // namespace solar::css
