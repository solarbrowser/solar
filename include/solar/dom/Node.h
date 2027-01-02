/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <map>
#include <ostream>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "quanta/Embed.h"
#include "solar/web/DomBindingsInternal.h"

// The document tree of the DOM Standard (https://dom.spec.whatwg.org/).
//
// A node is a cell of the collector, a host object like any other, with its tree links as plain C++
// pointers: style and layout walk them without calling into script, and script gets the node itself,
// so a node is the same object each time it is reached. The types are not polymorphic (a cell has no
// vtable); a node's kind is its `nodeType`, and a subtype is reached by casting once that is known.
//
// What the standard raises as an exception is returned as a DomError instead, so that the tree
// operations can be used by native code (the HTML parser) as well as by script.
namespace solar::style {
struct ElementAtoms;
}

namespace solar::dom {

enum class NodeType : uint16_t {
  Element = 1,
  Attribute = 2,
  Text = 3,
  CdataSection = 4,
  ProcessingInstruction = 7,
  Comment = 8,
  Document = 9,
  DocumentType = 10,
  DocumentFragment = 11,
};

// What a MutationObserver was asked to watch for, and a registration of one on a node.
struct MutationOptions {
  bool childList = false;
  bool attributes = false;
  bool characterData = false;
  bool subtree = false;
  bool attributeOldValue = false;
  bool characterDataOldValue = false;
  bool hasAttributeFilter = false;
  std::vector<std::string> attributeFilter;
};

struct Registration {
  Quanta::Object* observer = nullptr;
  MutationOptions options;
  bool transient = false;  // left on a removed node, for the observers of the subtree it came from
  uint64_t id = 0;
  uint64_t source = 0;     // the registration a transient one stands for
};

struct Node;
struct Document;
struct Element;
struct ShadowRoot;
struct Attr;
struct AttrNode;
struct CustomDefinition;
class DamageTracker;
}  // namespace solar::dom
namespace solar::layout {
struct Tree;
}
namespace solar::dom {

// An element's custom element state (https://html.spec.whatwg.org/#custom-element-state): Uncustomized is the one of
// every element that cannot be a custom one.
enum class CustomState : uint8_t { Uncustomized, Undefined, Failed, Precustomized, Custom };

// A reaction in an element's queue: calling one of the callbacks of its definition, or upgrading it.
struct CustomReaction {
  bool upgrade = false;
  CustomDefinition* definition = nullptr;  // for an upgrade
  Quanta::Value callback;
  std::vector<Quanta::Value> args;
};

// An exception the standard names: a DOMException's name and the message that goes with it.
struct DomError {
  std::string name;
  std::string message;
};

// The namespaces the standard and the HTML parser name.
inline constexpr std::string_view kHtmlNamespace = "http://www.w3.org/1999/xhtml";
inline constexpr std::string_view kSvgNamespace = "http://www.w3.org/2000/svg";
inline constexpr std::string_view kMathMlNamespace = "http://www.w3.org/1998/Math/MathML";
inline constexpr std::string_view kXmlNamespace = "http://www.w3.org/XML/1998/namespace";
// A name the tree keeps (a tag, an attribute's name, a namespace, a prefix): one copy of each text for the whole process, and 8 bytes in the node that has it, where a string is 32
// (and an element has three of them, an attribute three too). Two of them are equal when their pointers are, which is also what makes comparing them quick.
class Name {
 public:
  Name() : text_(&Empty()) {}
  explicit Name(std::string_view text) : text_(&Interned(text)) {}
  explicit Name(const std::string& text) : text_(&Interned(text)) {}
  explicit Name(const char* text) : text_(&Interned(text)) {}
  Name& operator=(std::string_view text) {
    text_ = &Interned(text);
    return *this;
  }
  Name& operator=(const std::string& text) { return *this = std::string_view(text); }
  Name& operator=(const char* text) { return *this = std::string_view(text); }
  operator const std::string&() const { return *text_; }
  operator std::string_view() const { return *text_; }
  const std::string& str() const { return *text_; }
  const char* c_str() const { return text_->c_str(); }
  bool empty() const { return text_->empty(); }
  size_t size() const { return text_->size(); }
  const std::string* operator->() const { return text_; }
  char operator[](size_t i) const { return (*text_)[i]; }
  template <class... A> size_t find(A&&... a) const { return text_->find(std::forward<A>(a)...); }
  template <class... A> size_t rfind(A&&... a) const { return text_->rfind(std::forward<A>(a)...); }
  template <class... A> std::string substr(A&&... a) const { return text_->substr(std::forward<A>(a)...); }
  template <class... A> int compare(A&&... a) const { return text_->compare(std::forward<A>(a)...); }
  auto begin() const { return text_->begin(); }
  auto end() const { return text_->end(); }
  friend std::ostream& operator<<(std::ostream& out, const Name& n) { return out << *n.text_; }
  const std::string& operator*() const { return *text_; }
  friend bool operator==(const Name& a, const Name& b) { return a.text_ == b.text_; }
  friend bool operator==(const Name& a, std::string_view b) { return *a.text_ == b; }
  friend bool operator==(const Name& a, const std::string& b) { return *a.text_ == b; }
  friend bool operator==(const Name& a, const char* b) { return *a.text_ == b; }
  friend std::string operator+(const std::string& a, const Name& b) { return a + *b.text_; }
  friend std::string operator+(const Name& a, const std::string& b) { return *a.text_ + b; }
  friend std::string operator+(const char* a, const Name& b) { return a + *b.text_; }
  friend std::string operator+(const Name& a, const char* b) { return *a.text_ + b; }
  friend bool operator<(const Name& a, const Name& b) { return *a.text_ < *b.text_; }

 private:
  static const std::string& Interned(std::string_view text);
  // (Every node, attribute and box starts with one: it is looked up once.)
  static const std::string& Empty() {
    static const std::string& empty = Interned(std::string_view());
    return empty;
  }
  const std::string* text_;
};

inline constexpr std::string_view kXmlnsNamespace = "http://www.w3.org/2000/xmlns/";

struct Node : web::JsEventTarget {
  using Parent = web::JsEventTarget;

  Node();
  ~Node();

  NodeType nodeType = NodeType::Element;
  bool committedOnce = false;  // a commit has taken the node over: until then nothing in the committed view is of it (it is not in the committed tree), and what is changed is not kept
  bool controlDirty = false;  // a form control: what it shows may have changed, and the script of the window is asked for it again before the next frame
  uint32_t dirtyIndex = 0;  // where it is in that list (while pendingMask is set), so that a node that dies before it is committed leaves it at once
  Node* parentNode = nullptr;
  Node* firstChild = nullptr;
  Node* lastChild = nullptr;
  Node* previousSibling = nullptr;
  Node* nextSibling = nullptr;
  // The places of the node in the tree as style and layout see them: the committed ones. Script changes the fields above (the pending ones);
  // CommitPending takes them over into these, for the nodes that changed, when a frame is begun (see CommittedView). For nearly every node they are the
  // same as the fields above, and there is nothing here (null: they are the same); a node that is about to change gets the ones it has, made by MarkPending
  // before the change (what a change of these fields has to be told of first), and loses them at the commit.
  struct Links {
    Node* parent = nullptr;
    Node* first = nullptr;
    Node* last = nullptr;
    Node* previous = nullptr;
    Node* next = nullptr;
    Element* assignedSlot = nullptr;  // the slot a slottable is assigned to
  };
  Links* committedLinks = nullptr;
  // The document the node belongs to; null only for a Document itself.
  Document* nodeDocument = nullptr;
  // What only some nodes have: what script got from childNodes and children (the same object each time), the slot a slottable (an element or a text) is assigned
  // to and the one a script assigned it to by hand, and the mutation observers that watch it. Apart, so that a text node is 192 bytes and not 224, and an element
  // 432 and not 496 (the heap's size classes).
  struct Lists {
    Quanta::Object* childNodesList = nullptr;
    Quanta::Object* childrenList = nullptr;
    Element* manualSlot = nullptr;
    Element* assignedSlot = nullptr;
    std::unique_ptr<std::vector<Registration>> registrations;
    // An element's: its shadow root, and as style and layout see it (see CommitPending); its attributes as they see them, when they are not the element's own.
    ShadowRoot* shadowRoot = nullptr;
    ShadowRoot* committedShadowRoot = nullptr;
    std::unique_ptr<std::vector<Attr*>> committedAttributes;
    // An element's attributes that were taken off while committedAttributes still has them: let go at the commit.
    std::vector<Attr*> attributesGone;
  };
  std::unique_ptr<Lists> lists;
  Lists& MakeLists() {
    if (!lists) lists = std::make_unique<Lists>();
    return *lists;
  }
  Element* ManualSlot() const { return lists ? lists->manualSlot : nullptr; }
  Element* AssignedSlot() const { return lists ? lists->assignedSlot : nullptr; }
  void SetAssignedSlot(Element* slot) {
    if (slot || lists) MakeLists().assignedSlot = slot;
  }
  // The mutation observers that watch this node; none for nearly every node.
  std::vector<Registration>* Registrations() const { return lists ? lists->registrations.get() : nullptr; }
  std::vector<Registration>& MakeRegistrations() {
    Lists& made = MakeLists();
    if (!made.registrations) made.registrations = std::make_unique<std::vector<Registration>>();
    return *made.registrations;
  }
  // (Last, so that the fields of an element can sit in the room after it.)
  uint8_t pendingMask = 0;  // what of it changed since it was committed (kPending...: it is in the list of CommitPending)

  void Visit(Quanta::Visitor& visitor);

  bool IsElement() const { return nodeType == NodeType::Element; }
  bool IsText() const { return nodeType == NodeType::Text || nodeType == NodeType::CdataSection; }
  bool IsCharacterData() const { return IsText() || nodeType == NodeType::ProcessingInstruction || nodeType == NodeType::Comment; }
  bool IsDocument() const { return nodeType == NodeType::Document; }
  bool IsDocumentType() const { return nodeType == NodeType::DocumentType; }
  bool IsFragment() const { return nodeType == NodeType::DocumentFragment; }

  bool HasChildNodes() const { return firstChild != nullptr; }
  size_t ChildCount() const;
  // The root: the last of this node and its ancestors.
  Node* Root();
  // `other` is this node or one of its descendants.
  bool Contains(const Node* other) const;
  // The index of the node among its parent's children.
  size_t IndexInParent() const;

  // The next node after this one in tree order, within `root`; null at the end of it.
  Node* NextInTree(const Node* root);
  // The descendant text, concatenated: the textContent of an element or a fragment.
  bool HasDescendantText() const;  // whether DescendantText() is not empty, without making it
  std::string DescendantText() const;
};

// Pending and committed. Script reads and writes the fields of a node as they are (pending). Style and layout work from what was committed at the
// start of the frame, so that what script does while they work does not reach them half way. They read through these, which give the committed
// links inside a CommittedViewScope and the pending ones outside it (so that the same code can serve script, as the selector matcher does).
enum PendingKind : uint8_t { kPendingLinks = 1, kPendingAttributes = 2, kPendingText = 4, kPendingShadow = 8, kPendingDocumentState = 16, kPendingVersions = 32, kPendingAnimated = 64, kPendingControl = 128 };
// What a form control shows, as the script of the window works it out (JsForms.cpp) and hands over; painting reads it, in the committed form.
struct ControlState {
  std::string kind, type, value, placeholder, label;
  bool checked = false, indeterminate = false, disabled = false, readOnly = false;
  size_t start = 0, end = 0;  // the caret and the selection, in UTF-16 units of the value
  // A select: its options (the label, whether it is selected, disabled, or a group's heading), how many rows a list shows, and the first one it shows.
  struct Option {
    std::string label;
    bool selected = false, disabled = false, group = false, indented = false;
  };
  std::vector<Option> options;
  size_t rows = 1, top = 0;
  bool multiple = false;
  double fraction = 0;  // a range: where the thumb is, from 0 to 1
};
// Notes that the node changed in the way, to be committed. Called BEFORE the change of links or of the slot it is assigned to: it keeps what the node has as the committed ones.
void MarkPendingSlow(Node* node, uint8_t kinds);
// (The node that is in the list already, and keeps what it had of its links or needs none kept, is only given the kinds: most are, and the call was most of it.)
inline void MarkPending(Node* node, uint8_t kinds) {
  if (node && node->pendingMask && (!(kinds & (kPendingLinks | kPendingShadow)) || !node->committedOnce || node->committedLinks)) {
    node->pendingMask |= kinds;
    return;
  }
  MarkPendingSlow(node, kinds);
}
// The elements that have been destroyed since style last looked: it keeps what it worked out by the address of an element, and drops it for these (an element dies when the collector finds it
// unreachable, which is not when it left the tree). Taken by style at a point where nothing holds a reference into what it keeps.
std::vector<Element*>& DeadElements();
// Told of each element as it is destroyed, when set (by css, for what it keeps of elements by their address).
inline void (*g_elementGone)(const void* element) = nullptr;
// How many nodes have been moved by moveBefore, which runs neither the removing steps nor the insertion ones.
uint64_t MoveCount();
extern thread_local int g_committedViewDepth;
inline bool InCommittedView() { return g_committedViewDepth > 0; }
inline Node* ParentOf(const Node* n) { return g_committedViewDepth && n->committedLinks ? n->committedLinks->parent : n->parentNode; }
inline Node* FirstChildOf(const Node* n) { return g_committedViewDepth && n->committedLinks ? n->committedLinks->first : n->firstChild; }
inline Node* LastChildOf(const Node* n) { return g_committedViewDepth && n->committedLinks ? n->committedLinks->last : n->lastChild; }
inline Node* PreviousSiblingOf(const Node* n) { return g_committedViewDepth && n->committedLinks ? n->committedLinks->previous : n->previousSibling; }
inline Node* NextSiblingOf(const Node* n) { return g_committedViewDepth && n->committedLinks ? n->committedLinks->next : n->nextSibling; }
inline Element* AssignedSlotOf(const Node* n) { return g_committedViewDepth && n->committedLinks ? n->committedLinks->assignedSlot : n->AssignedSlot(); }
// The versions of the documents (see DocumentVersion): in a committed view, as they were when it was committed.
// Takes what script changed into the committed state. Nothing is lost by calling it again; it does nothing when nothing changed.
void CommitPending();
// The form controls that may show something else than they did: taken (and forgotten) by whoever asks the script of the window for their state.
void MarkControlDirty(Element* control);
// One of the controls of the document that is dirty, taken from the list (and those that left every document dropped), or null when none is left. One at a time,
// because asking the script runs it, and a collection can run with it: a control still waiting is in the list, which a control that dies leaves, and not in a
// copy that nothing marks (where it was freed, and given to the script all the same).
Element* TakeDirtyControl(const Document* document);
size_t DirtyControlCount();
// Begins a frame's work on the committed state (and commits what is pending, if this is the outermost one). Where script runs in the middle of
// it, CommittedViewSuspend puts the pending state back for as long as it lives.
struct CommittedViewScope {
  CommittedViewScope();
  ~CommittedViewScope();
};
struct CommittedViewSuspend {
  int saved;
  CommittedViewSuspend() : saved(g_committedViewDepth) { g_committedViewDepth = 0; }
  ~CommittedViewSuspend() { g_committedViewDepth = saved; }
};

// A node whose content is a string: Text, CDATASection, Comment and ProcessingInstruction.
// The data is WTF-8 here (UTF-8, with a lone surrogate as the three bytes its code point has); the standard's offsets and lengths count UTF-16 code units, which the
// operations on it convert.
struct CharacterData : Node {
  using Parent = Node;
  std::string data;
  // What style and layout read, when it is not the same as `data`: made by KeepCommitted before a change, and gone at the commit (nearly every text is not being changed,
  // and a copy of it for each would be the text twice).
  std::unique_ptr<std::string> committedData_;
  // The data as style and layout see it: the committed one in a committed view.
  const std::string& Data() const { return g_committedViewDepth && committedData_ ? *committedData_ : data; }
  void KeepCommitted();  // before data is changed
  Name target;  // a ProcessingInstruction's (interned: a text node is a size class smaller without a string of its own here)

  void Visit(Quanta::Visitor& visitor) { Node::Visit(visitor); }
};

struct DocumentType : Node {
  using Parent = Node;
  std::string name;
  std::string publicId;
  std::string systemId;

  void Visit(Quanta::Visitor& visitor) { Node::Visit(visitor); }
};

struct DocumentFragment : Node {
  using Parent = Node;
  Element* host = nullptr;  // for the content of a <template>, or the shadow host of a shadow root
  bool isShadowRoot = false;
  Quanta::Object* adoptedStyleSheets = nullptr;  // a shadow root's adoptedStyleSheets
  Quanta::Object* styleSheetList = nullptr;      // a shadow root's styleSheets

  void Visit(Quanta::Visitor& visitor);
};

enum class ShadowMode { Open, Closed };
enum class SlotAssignment { Named, Manual };

// A shadow root: the root of a tree of its own that an element, its host, carries beside its children.
struct ShadowRoot : DocumentFragment {
  using Parent = DocumentFragment;
  ShadowMode mode = ShadowMode::Open;
  SlotAssignment slotAssignment = SlotAssignment::Named;
  bool delegatesFocus = false;
  bool clonable = false;
  bool serializable = false;
  bool declarative = false;  // made by the parser, from a template
  bool availableToElementInternals = false;
  void Visit(Quanta::Visitor& visitor) { DocumentFragment::Visit(visitor); }
};

// An attribute: a node of its own, so that script can hold one and see it change.
// An attribute, as its element keeps it (or as an Attr node that is on no element keeps its own). It is not a node: the Attr node of it is made only when script asks
// for one (see NodeOfAttr), and from then on the two go together. (Every attribute of a page was a node in the script heap, of 216 bytes, which the collector
// went through: tens of thousands of them on a page, nearly none of which a script ever looks at as a node.)
struct Attr {
  Name namespaceUri;  // empty: none
  Name prefix;        // empty: none
  Name localName;
  std::string value;
  std::unique_ptr<std::string> committedValue_;  // what style and layout read, when it is not the value (see CharacterData::committedData_)
  Element* ownerElement = nullptr;
  AttrNode* node = nullptr;  // the Attr node of it, once one was asked for
  // The value as style and layout see it: the committed one in a committed view.
  const std::string& Value() const { return g_committedViewDepth && committedValue_ ? *committedValue_ : value; }
  void KeepCommitted();  // before value is changed

  // The qualified name: prefix:localName, or the local name alone.
  std::string QualifiedName() const { return prefix.empty() ? localName : prefix + ":" + localName; }
};

// The Attr node of an attribute: the attribute of an element while it is on one (which keeps the element), its own otherwise.
struct AttrNode : Node {
  using Parent = Node;
  Attr* attr = nullptr;
  std::unique_ptr<Attr> own;  // while it is on no element
  void Visit(Quanta::Visitor& visitor);
};

// A number no other element has had: what is kept of an element is not taken for another that has the same address.
inline uint64_t NextElementSerial() {
  static uint64_t last = 0;
  return ++last;
}

// A map that takes no room until something is put in it: a pointer, where the map is six times as much (an element's rare fields have several that most elements
// that have the rare fields at all never use).
template <typename M>
struct LazyMap {
  std::unique_ptr<M> held;
  static const M& Empty() {
    static const M empty;
    return empty;
  }
  static M& Spare() {  // (an empty one to give the iterators of when nothing is held: nothing is ever put in it)
    static M spare;
    return spare;
  }
  M& Made() {
    if (!held) held = std::make_unique<M>();
    return *held;
  }
  const M& Get() const { return held ? *held : Empty(); }
  LazyMap() = default;
  LazyMap(const LazyMap& other) : held(other.held && !other.held->empty() ? std::make_unique<M>(*other.held) : nullptr) {}
  LazyMap& operator=(const LazyMap& other) {
    if (this != &other) {
      if (other.held && !other.held->empty()) Made() = *other.held;
      else held.reset();
    }
    return *this;
  }
  LazyMap(LazyMap&&) noexcept = default;
  LazyMap& operator=(LazyMap&&) noexcept = default;
  operator const M&() const { return Get(); }
  bool empty() const { return !held || held->empty(); }
  size_t size() const { return held ? held->size() : 0; }
  template <typename K> auto find(const K& key) const { return Get().find(key); }
  template <typename K> auto find(const K& key) { return held ? held->find(key) : Spare().find(key); }
  auto begin() const { return Get().begin(); }
  auto end() const { return Get().end(); }
  auto begin() { return held ? held->begin() : Spare().begin(); }
  auto end() { return held ? held->end() : Spare().end(); }
  template <typename K> size_t count(const K& key) const { return Get().count(key); }
  template <typename K> auto& operator[](K&& key) { return Made()[std::forward<K>(key)]; }
  template <typename... A> auto emplace(A&&... args) { return Made().emplace(std::forward<A>(args)...); }
  template <typename K> auto erase(K&& what) { return Made().erase(std::forward<K>(what)); }
  void clear() { held.reset(); }
  bool operator==(const LazyMap& other) const { return Get() == other.Get(); }
};

struct Element : Node {
  using Parent = Node;
  // (The flags first: they sit in the room after the node's own fields, and the element is a size class smaller.)
  // What makes it a custom element, if it is: its definition, the value of is that went with it, and the callbacks
  // that are waiting to be called.
  CustomState customState = CustomState::Uncustomized;
  signed char contentVisibilityReported = -1;  // the state a contentvisibilityautostatechange event last told: 0 not skipped, 1 skipped, -1 none yet
  bool contentVisible = false;  // content-visibility: auto: its contents are relevant to the user (on screen, focused...), so they are not skipped
  bool scrollbarSeen[2] = {false, false};  // the scrollbars the last layout gave it: kept while container queries are settled, so they do not flicker
  bool layoutMemoStrictFresh : 1 = false;  // (set by the layout that left a box of it unsettled: the flag below stays through the next layout and is let go of after it, unless this is set again)
  bool layoutHiddenKept : 1 = false;  // layout keeps the boxes it had before it came to have none (display: none), for a while: they are let go of when it goes (see g_elementGoneHook)
  bool layoutMemoStrict : 1 = false;  // layout once left a box of it unsettled: its boxes are left as they were only in the way their contents are laid out as (see layout::LayoutBlockLevel)
  Name namespaceUri;  // empty: none
  Name prefix;        // empty: none
  Name localName;
  std::vector<Attr*> attributes;
  // The attributes as style and layout see them, when they are not `attributes` (see CharacterData::committedData_): with the node's rare lists.
  std::vector<Attr*>* CommittedAttributes() const { return lists ? lists->committedAttributes.get() : nullptr; }
  const std::vector<Attr*>& AttributesInView() const {
    if (g_committedViewDepth) {
      if (const std::vector<Attr*>* committed = CommittedAttributes()) return *committed;
    }
    return attributes;
  }
  void KeepCommittedAttributes();  // before an attribute is added or taken off
  // What only some elements have (a script asked for their attributes, classList, style or dataset; a style, link, template, iframe or script element; a size container):
  // kept apart, so that an element is 496 bytes and not 616 (the heap's size classes go 512, 640), on pages of tens of thousands of them. Read through X(), which
  // gives the defaults where there is none; write through MakeX().
  struct Extras {
    // attributes and classList, which are the same object each time.
    Quanta::Object* attributeMap = nullptr;
    Quanta::Object* tokenList = nullptr;
    // A style or link element's sheet, and the CSSStyleDeclaration of the style attribute: both the same object each time.
    Quanta::Object* styleSheet = nullptr;
    bool linkExplicitlyEnabled = false;  // a link that had its disabled attribute taken off: an alternate sheet it makes is on
    // A script element's "already started" and "parser document" flags.
    bool scriptStarted = false;
    bool scriptParserInserted = false;
    bool scriptForceAsync = true;  // a script a page makes is async until its async is set (the parser's is not)
    // A style element on the stack of open elements of a parser: what its children are changes nothing until it is popped off it (the HTML standard's "update a
    // style block": its text came in pieces, and the sheet was parsed for the first of them and again at the end).
    bool styleOpenInParser = false;
    Quanta::Object* inlineStyle = nullptr;
    Quanta::Object* dataset = nullptr;  // HTMLElement.dataset
    // A template element's contents, which are not its children.
    DocumentFragment* templateContents = nullptr;
    // An iframe's nested browsing context: the document in it, and the window (global object) of that document.
    Document* contentDocument = nullptr;
    Quanta::Object* contentWindow = nullptr;
    uint64_t frameLoad = 0;  // which load of the frame is the one that counts
    // The frame's initial about:blank document is not made yet: it is made when something asks for the frame's document or window before what the iframe loads
    // is there (most frames load something at once, and a window was most of the time and memory of a frame).
    bool frameBlankPending = false;
    // The content box of an element that is a size container, as layout found it (negative: not known), for container queries.
    double containerWidth = -1, containerHeight = -1;
    double lastRenderedWidth = -1, lastRenderedHeight = -1;  // the content box it had when its contents were last rendered (contain-intrinsic-size: auto)
    // The element's entry in the table of styles (Style.cpp), and the generation of the table it is of: a style is asked for property by property, and each time was a look into the table.
    void* styleEntry = nullptr;
    uint64_t styleEntryGeneration = 0;
  };
  std::unique_ptr<Extras> extras;
  const Extras& X() const {
    static const Extras none;
    return extras ? *extras : none;
  }
  Extras& MakeX() {
    if (!extras) extras = std::make_unique<Extras>();
    return *extras;
  }
  // Its shadow root (kept with the node's rare lists: few elements have one).
  ShadowRoot* Shadow() const { return lists ? lists->shadowRoot : nullptr; }
  void SetShadow(ShadowRoot* shadow) {
    if (shadow || lists) MakeLists().shadowRoot = shadow;
  }
  ShadowRoot* ShadowRootInView() const { return g_committedViewDepth ? (lists ? lists->committedShadowRoot : nullptr) : Shadow(); }
  // What changed in and around the element, counted: what layout keeps of its style is good while the counts are what they were.
  uint32_t attrVersion = 0;       // an attribute of it changed
  // Which attribute it was, and what it was and is, for the last few changes (each has the number attrVersion got with it): style looks at them to tell what the elements under
  // the element are not told by (a class that no selector asks of an element above).
  struct AttrChange {
    uint32_t version;
    std::string name, oldValue, newValue;
  };

  // What almost no element has, kept apart so that the elements that do not have it do not pay for it (an element is ~1 KB with all of it inline; most pages have tens of thousands).
  // Nothing in it is made until something needs it: read through the accessors below (they give the empty one when there is none), write through MakeRare().
  struct Rare {
    // A slot's: the slottables it has been given (and as committed), and those a script asked it to take in (slot assignment "manual").
    std::vector<Node*> assignedNodes, committedAssignedNodes, manuallyAssignedNodes;
    // The custom element it is: its definition, the value of is that went with it, and the callbacks that are waiting to be called.
    CustomDefinition* customDefinition = nullptr;
    std::optional<std::string> isValue;
    std::vector<CustomReaction> reactions;
    // What animations give to properties of the element (pseudo-element name → property → value), which the cascade takes over the declared ones; and as committed.
    LazyMap<std::map<std::string, std::map<std::string, std::string>>> animatedValues, committedAnimatedValues;
    // The computed values script last read (pseudo-element name → property → value): the style from before a change, for transitions.
    LazyMap<std::map<std::string, std::map<std::string, std::string>>> lastRead;
    // The values the transitions of the element were last seen to be at (pseudo-element name -> property -> value): what a change of style is a change from.
    LazyMap<std::map<std::string, std::map<std::string, std::string>>> transitionSeen;
    // What the animations of the element (pseudo-element name -> a text of what animation-* said and of the sheets) were last given, and what they are about to be.
    LazyMap<std::map<std::string, std::string>> animationSeen, animationPending;
    std::vector<AttrChange> attrLog;
    // A form control's state: what script's side made of it last (pending), and as committed.
    std::shared_ptr<const ControlState> control, committedControl;
  };
  Rare& MakeRare() {
    if (!rare) rare = std::make_unique<Rare>();
    return *rare;
  }
  static const Rare& NoRare() {
    static const Rare empty;
    return empty;
  }
  const Rare& RareOrEmpty() const { return rare ? *rare : NoRare(); }
  const std::vector<Node*>& AssignedNodes() const { return RareOrEmpty().assignedNodes; }
  const std::vector<Node*>& AssignedNodesInView() const { return g_committedViewDepth ? RareOrEmpty().committedAssignedNodes : RareOrEmpty().assignedNodes; }
  const std::vector<Node*>& ManuallyAssignedNodes() const { return RareOrEmpty().manuallyAssignedNodes; }
  CustomDefinition* CustomDefinitionOf() const { return rare ? rare->customDefinition : nullptr; }
  const std::optional<std::string>& IsValue() const { return RareOrEmpty().isValue; }
  const std::vector<AttrChange>& AttrLog() const { return RareOrEmpty().attrLog; }
  const std::map<std::string, std::map<std::string, std::string>>& AnimatedValuesInView() const { return g_committedViewDepth ? RareOrEmpty().committedAnimatedValues.Get() : RareOrEmpty().animatedValues.Get(); }
  uint32_t stateVersion = 0;      // a state of it (hover, focus, pressed), or of an element under it, changed
  uint32_t childrenVersion = 0;   // its children changed, or the text in them
  uint32_t childAttrVersion = 0;  // an attribute of a child of it changed
  uint32_t animVersion = 0;       // what animations give it changed
  uint32_t animInheritVersion = 0;  // ... in a way that is more than itself: a property that is inherited (or one that what is under it is made from) changed
  uint32_t subtreeVersion = 0;    // anything in it, or it, changed (counted on it and on every element above)
  uint32_t subtreeSelectorVersion = 0;  // the same, but not for what animations give: what a selector (:has()) can see of the tree
  uint32_t subtreeBuilt = UINT32_MAX;  // the count when layout last built its box (of the committed ones)
  uint32_t serial = static_cast<uint32_t>(NextElementSerial());  // (32 bits: billions of elements apart)
  // The counts above as they were committed (see CommitPending): what style and layout compare their stamps with.
  struct Versions {
    uint32_t attr = 0, state = 0, children = 0, childAttr = 0, anim = 0, animInherit = 0, subtree = 0, selectorSubtree = 0;
  } committedVersions;
  Versions VersionsInView() const {
    return g_committedViewDepth ? committedVersions : Versions{attrVersion, stateVersion, childrenVersion, childAttrVersion, animVersion, animInheritVersion, subtreeVersion, subtreeSelectorVersion};
  }
  const ControlState* ControlInView() const {
    if (!rare) return nullptr;
    return (g_committedViewDepth ? rare->committedControl : rare->control).get();
  }
  // Layout's style of the element (a BoxStyle) and what it was made from.
  std::unique_ptr<Rare> rare;
  std::shared_ptr<const void> layoutStyle;
  std::shared_ptr<style::ElementAtoms> styleAtoms;  // its id and classes taken apart (style/Selector.h)
  // What the style it is made from was (the token of the styles that share what was worked out, and the language): a style made from the same is the same one, not another that is equal.
  std::shared_ptr<void> layoutToken;
  Name layoutLang;
  // (The counts are kept in 32 bits, the low ones of what they count: equal is what is asked of them, and a count that went round to the same is billions of changes away.)
  struct LayoutStamp {
    const Node* parent = nullptr;
    uint64_t environment = 0;
    uint32_t author = 0;
    uint32_t attr = 0, anim = 0, children = 0, parentChildren = 0, parentChildAttr = 0;
    uint32_t epoch = 0;  // of the style it was made from (see css::StyleEpochOf)
    uint32_t structEpoch = 0;  // (see css::StructEpochOf)
  } layoutStamp;

  std::string QualifiedName() const { return prefix.empty() ? localName : prefix + ":" + localName; }
  // `name` is compared as the standard does for a name on an HTML element in an HTML document: after
  // lowering its case.
  Attr* FindAttribute(std::string_view name) const;
  Attr* FindAttribute(std::string_view namespaceUri, std::string_view localName) const;
  // The same with names the caller keeps (as selectors and style do for id and class): compared by their pointers, not by their texts.
  Attr* FindAttributeNamed(const Name& namespaceUri, const Name& localName) const;
  bool IsHtml() const { return namespaceUri == kHtmlNamespace; }
  bool IsHtml(std::string_view local) const { return IsHtml() && localName == local; }
  void Visit(Quanta::Visitor& visitor);
  ~Element();  // (its attributes)
};
// A page has tens of thousands of these, each in a cell of the script heap, whose size classes go 192, 208, 224, 232, 240, 256, 320, 384, 448, 512: a field more can cost a class.
static_assert(sizeof(Element) <= 384, "Element grew past its size class");
static_assert(sizeof(CharacterData) <= 192, "A text node grew past its size class");
static_assert(sizeof(CharacterData) <= 208, "CharacterData grew past its size class");
static_assert(sizeof(AttrNode) <= 160, "AttrNode grew past its size class");

struct Document : Node {
  using Parent = Node;
  std::string url = "about:blank";
  std::string contentType = "application/xml";
  std::string characterSet = "UTF-8";
  enum class Mode { NoQuirks, Quirks, LimitedQuirks };
  Mode mode = Mode::NoQuirks;
  bool isHtml = false;  // an HTML document and not an XML one
  bool isXmlDocument = false;  // one that implements XMLDocument
  Quanta::Object* implementation = nullptr;  // document.implementation, the same object each time
  // The inert document the contents of this one's template elements belong to.
  Document* templateContentsOwner = nullptr;
  // document.readyState, which the page loader moves along; a document made by script is complete.
  std::string readyState = "complete";
  // What has changed since the page was last put together, once something (layout) has asked for it to be kept.
  std::shared_ptr<DamageTracker> damage;
  // The boxes the document comes to, once something has asked for them.
  std::shared_ptr<layout::Tree> layoutTree;
  // The script element that is running, for document.currentScript.
  Element* currentScript = nullptr;
  bool focusByKeyboard = false;  // the last thing that moved the focus was a key (a focus ring is drawn for it on any element)
  // The focused area of the document, if an element is: what document.activeElement is, once it is retargeted.
  Element* focusedElement = nullptr;
  Element* committedFocused = nullptr;  // what style and layout read of the focus, the hover and the press (see CommitPending)
  Element* committedHover = nullptr;
  Element* committedPressed = nullptr;
  Element* FocusedInView() const { return g_committedViewDepth ? committedFocused : focusedElement; }
  Element* HoverInView() const { return g_committedViewDepth ? committedHover : hoverElement; }
  Element* PressedInView() const { return g_committedViewDepth ? committedPressed : pressedElement; }
  // The element the pointer is over (:hover is its, and its ancestors') and the one that is being pressed (:active): set by the input, never by script.
  Element* hoverElement = nullptr;
  Element* pressedElement = nullptr;
  // document.forms, images, links, anchors, embeds and scripts: each the same object every time.
  Quanta::Object* specialCollections[6] = {};
  // The context the document was made in, which the algorithms that must queue a microtask need.
  Quanta::Context* context = nullptr;
  // document.getSelection(): the same object each time.
  Quanta::Object* selection = nullptr;
  // The window this document is the document of, which an event on the document goes on to; null for any other.
  web::JsEventTarget* window = nullptr;
  // The global object of that window, and the iframe this document is the content of, if it is.
  Quanta::Object* globalObject = nullptr;
  Quanta::Object* styleSheetList = nullptr;  // document.styleSheets
  bool hasPreferredSheetSet = false;         // the first style sheet with a title that is on names the preferred set, for good
  std::string preferredSheetSet;
  Quanta::Object* adoptedStyleSheets = nullptr;
  // The function (script's, animations') that brings what animations give up to date before a computed style is read, and the style version it last ran for.
  Quanta::Object* styleFlush = nullptr;
  uint64_t styleFlushedVersion = 0;
  // Which of the last two layouts made a box strict (bit 0 the last, bit 1 the one before): the flags are let go of at the start of the two after (see layout::UpdateLayout),
  // and the tree is walked for that only then.
  uint8_t layoutStrictRecent = 0;
  // Whether style has been seen to ask for animations or transitions (or script made animations): only then is the function run.
  bool animationStyleSeen = false;
  // Whether a style has asked for the size of a container: only then is layout done before a computed style is read.
  bool containerQueriesSeen = false;
  // Whether a style has been read with content-visibility: auto: only then is the relevance of such elements worked out after layout.
  bool contentVisibilityAutoSeen = false;
  // The elements that were given a wheel listener which is not passive: over one of them the page is asked before anything is scrolled. (Looked up by,
  // not read through: one may be gone.)
  std::vector<const Node*> wheelBlockers;
  bool containIntrinsicAutoSeen = false;  // a box with contain-intrinsic-size: auto was made (it remembers the size it had)
  // The function that asks for a frame, which parsing something that declares animations or transitions calls.
  Quanta::Object* animationWake = nullptr;
  struct DrawAnimated {
    Element* element;
    std::string pseudo;  // empty: the element's own boxes; "before", "after": those of the pseudo-element
  };
  std::vector<DrawAnimated> drawAnimated;  // elements (and pseudo-elements) whose animation only changed how they are drawn since layout last looked (see css::SetAnimatedValues)
  std::vector<Element*> styleWatchedChanged;  // the elements whose style the animation engine watches that had it made again since it last looked (see style::Engine::Watch)
  std::vector<Element*> animationKept;  // the elements the animation engine saw to alone, not yet among those script has seen (see style::ElementStyleSlot::engineKept)
  // The function that asks for a frame to send the contentvisibilityautostatechange events in.
  Quanta::Object* contentVisibilityWake = nullptr;
  // For an about: document whose iframe is gone: the address it was resolving against, which is the origin it keeps.
  std::string inheritedBase;
  // The Content-Security-Policy values that apply to the document (the header's, and its meta elements').
  std::vector<std::string> policies;
  Quanta::Embed::Realm* realm = nullptr;  // the realm of the window, which scripts of the document run in
  // A document the fragment parser makes for a window's elements: it has no window, but its elements are made as the
  // window's are, which is as custom elements if they are defined.
  bool customElementsEnabled = false;
  Element* frameElement = nullptr;
  std::string referrer;  // document.referrer: what the request for it said it came from
  // The room its frame had when it was last laid out (less than 0: it has not been): what its media queries and innerWidth are of.
  double frameViewportWidth = -1, frameViewportHeight = -1;
  uint32_t historyMover = 0;  // the number of a frame's document among those that made entries of the window's history (0: none)
  // How many of the frames in it are still loading, and what to do when that has come to none after the
  // document is done being parsed: the load event waits for them.
  uint32_t pendingFrameLoads = 0;
  std::function<void()> whenFramesLoaded;
  // document.write while a script the parser runs is running: puts the markup in the parser's input.
  std::function<void(const std::string&)> parserInsert;
  // The parser document.open() made, which document.write feeds and document.close() ends.
  std::shared_ptr<void> scriptParser;
  // The import map of the page, which a <script type=importmap> adds to.
  std::shared_ptr<void> importMap;
  // The throw-on-dynamic-markup-insertion counter: above zero, document.open, write and close throw.
  uint32_t throwOnDynamicMarkup = 0;

  // document[name]: the embeds, forms, iframes, images and objects the document has under that name.
  static bool NamedGetter(Quanta::Context& ctx, Document& self, const std::string& name, Quanta::Value& out);
  static std::vector<std::string> NamedKeys(Quanta::Context& ctx, Document& self);
  static constexpr bool LegacyOverrideBuiltIns = true;
  static constexpr bool LegacyUnenumerableNamedProperties = true;

  Element* DocumentElement() const;
  DocumentType* Doctype() const;
  void Visit(Quanta::Visitor& visitor);
};

inline Element* AsElement(Node* node) { return node && node->IsElement() ? static_cast<Element*>(node) : nullptr; }
inline const Element* AsElement(const Node* node) { return node && node->IsElement() ? static_cast<const Element*>(node) : nullptr; }
inline Document* AsDocument(Node* node) { return node && node->IsDocument() ? static_cast<Document*>(node) : nullptr; }
inline CharacterData* AsCharacterData(Node* node) { return node && node->IsCharacterData() ? static_cast<CharacterData*>(node) : nullptr; }
inline const CharacterData* AsCharacterData(const Node* node) { return node && node->IsCharacterData() ? static_cast<const CharacterData*>(node) : nullptr; }

// ---- Making nodes ----

// The interfaces a node can have, for the prototype the realm's bindings give each.
enum class Interface { ShadowRoot, Document, Element, HtmlElement, Text, CdataSection, ProcessingInstruction, Comment, DocumentType, DocumentFragment, Attr, XmlDocument };
// What DefineClass made for `interface`; the DOM bindings record it, and a node made before they have
// has none.
void SetInterfacePrototype(Quanta::Context& ctx, Interface interface, Quanta::Object* prototype);
Quanta::Object* InterfacePrototype(Quanta::Context& ctx, Interface interface);

// Nodes are made in the realm of `ctx`, with the prototype that realm's DOM bindings gave the kind
// (none, if it has not any).
// A document; with `xmlInterface` one that is an XMLDocument, which is what the ones made as XML are.
Document* NewDocument(Quanta::Context& ctx, bool isHtml, bool xmlInterface = false);
// What the HTML module wants to know of the nodes that go into and come out of a tree (the iframes, mostly).
struct TreeHooks {
  void (*afterInsert)(Node* node) = nullptr;
  void (*afterRemove)(Node* node, bool parentWasConnected) = nullptr;
  void (*attributeChanged)(Element* element, const std::string& name) = nullptr;
  // The children of `parent`, or the text of one of them, changed (a style element's sheet is its text).
  void (*childrenChanged)(Node* parent) = nullptr;
};
void SetTreeHooks(const TreeHooks& hooks);
// Tells the hooks of an attribute an element was made with, as the parser makes them without going through the changes.
void NotifyParsedAttribute(Element* element, const std::string& name);
// The parser has finished the text of an element (a style's), which it appended to a character at a time.
void NotifyChildrenParsed(Node* parent);

Element* NewElement(Quanta::Context& ctx, Document* document, std::string_view localName, std::string_view namespaceUri = kHtmlNamespace, std::string_view prefix = "");
CharacterData* NewText(Quanta::Context& ctx, Document* document, std::string data);
CharacterData* NewComment(Quanta::Context& ctx, Document* document, std::string data);
CharacterData* NewCdataSection(Quanta::Context& ctx, Document* document, std::string data);
CharacterData* NewProcessingInstruction(Quanta::Context& ctx, Document* document, std::string target, std::string data);
DocumentType* NewDocumentType(Quanta::Context& ctx, Document* document, std::string name, std::string publicId, std::string systemId);
DocumentFragment* NewDocumentFragment(Quanta::Context& ctx, Document* document);
// The inert document that the contents of the template elements of `document` belong to.
Document* TemplateContentsOwner(Quanta::Context& ctx, Document* document);
// An attribute to put on an element (AppendAttr); the context and the document are not asked.
Attr* NewAttr(Quanta::Context& ctx, Document* document, std::string_view namespaceUri, std::string_view prefix, std::string_view localName, std::string value);
// An Attr node on no element, with an attribute of its own (createAttribute).
AttrNode* NewAttrNode(Quanta::Context& ctx, Document* document, std::string_view namespaceUri, std::string_view prefix, std::string_view localName, std::string value);
// The Attr node of an attribute: the one it has, or one made for it now.
AttrNode* NodeOfAttr(Quanta::Context& ctx, Attr* attribute);

// A number that changes whenever any tree does, which the live collections check to know whether what
// they have found is still so.
uint64_t TreeVersion();
// Moves when a name or an id can be found by something else (see WindowNamedElements).
uint64_t NameVersion();
// The elements of a document that are in its tree, found by their ids, kept as they come and go (not by walking the tree): the first in the order of the tree, or all of them.
Element* ElementById(Document* document, const std::string& id);
const std::vector<Element*>* ElementsById(Document* document, const std::string& id);
// The elements that may have a name that is not an id (a name attribute, an object that has an id): more than those that do, unordered.
const std::unordered_set<Element*>* NameCandidates(Document* document);
// The iframe elements in the tree of the document, kept as they come and go (unordered).
const std::unordered_set<Element*>* IframeElementsOf(Document* document);
void ForgetNamedElements(Document* document);
// Moves when the base of a document (its first base element, or that one's href) can have changed.
uint64_t BaseVersion();
// How many nodes are alive (made and not yet collected), for looking for what keeps a page after it was left.
// A document that will not be used again (a page that was left): what hangs from it is let go of, so that what keeps the document itself keeps no more than that.
void DisposeDocument(Document* document);
// Told of each document that goes (the one disposed and the documents of the frames in it), for whoever keeps a pointer to a document.
void SetDocumentGoneHook(void (*hook)(Document*));
size_t LiveNodes();
size_t LiveDocuments();
// The same, but for the changes of what is in a document: what happens to a node that is not in one does not change it.
uint64_t DocumentVersion();
// How many times a node was taken out of its parent: what the animation engine looks for elements gone by, only when it is another.
uint64_t RemovalCount();
// The same, but not for a change of the text of a node that stays text: what style and animations look at (the elements, their attributes) is as it was.
uint64_t StructureVersion();
// Which elements have a style sheet (a style or link element that has one made): a number that changes when an element gets one or loses one.
uint64_t SheetOwnersVersion();
void NoteSheetOwnersChanged();
void NoteTextChange(bool wasEmpty, bool isEmpty);
// Changes with the states of elements (hover, focus, pressed, defined): style is made anew for them, and what is kept of the tree is not let go.
uint64_t StateVersion();
void NoteTreeChangeAt(const Node* node);
// The elements whose :focus, :hover, :active or :focus-within may have changed with a change of state: the element and every element above it
// (through the hosts of shadow trees). Each is noted as if an attribute of it had changed, and the tree has changed.
void NoteStateChange(Element* element);
// A state that is of the element alone (:defined): not of the ones above it, as :hover and :focus-within are. Only the element is noted as changed; the ones above
// have a change in their subtree, as for any change of an element. (Each custom element defined was noted as a change of the attributes of every element above
// it, the root's too: the styles of the whole page were made again, and every box, at the next layout after custom elements came.)
void NoteOwnStateChange(Element* element);
void SetHoverElement(Document* document, Element* element);
void SetPressedElement(Document* document, Element* element);
// Called when the tree changes: layout asks for a frame, where the elements that came to be skipped are found.
extern void (*g_treeChangeHook)();
// Whether a change of state (hover, focus) of an element is of that element and the ones above it alone: set by style, which knows the rules.
extern bool (*g_stateIsLocalHook)(Document* document, Element* element);
// Set by layout: whether the element is being rendered (has a box, or is display: contents, and is not in contents that content-visibility: hidden skips). Null: the markup decides.
extern bool (*g_beingRenderedHook)(Element* element);
// Called with a node that was taken out of its tree.
extern void (*g_nodeRemovedHook)(Node* node);
// Called as an element whose layoutHiddenKept is set goes (on whatever thread frees it).
extern void (*g_elementGoneHook)(Element* element);
// The document base URL, which the html module works out (a base element, a frame's parent): the address by default.
std::string DocumentBaseUri(const Document* document);
void SetDocumentBaseUriProvider(std::string (*provider)(const Document*));
void NoteTreeChange();

// The prototype of the interface an HTML element of this name has: HTMLDivElement for "div", HTMLUnknownElement
// for a name the standard does not know, HTMLElement for a custom element's. The HTML bindings register them.
Quanta::Object* HtmlElementPrototype(Quanta::Context& ctx, std::string_view localName);
void RegisterHtmlElementInterface(Quanta::Context& ctx, std::string_view localName, Quanta::Object* prototype);
void SetUnknownHtmlElementInterface(Quanta::Context& ctx, Quanta::Object* prototype);
// The same for SVG elements: SVGPathElement for "path", SVGElement (an empty name) for the rest.
Quanta::Object* SvgElementPrototype(Quanta::Context& ctx, std::string_view localName);
void SetMathMlElementInterface(Quanta::Context& ctx, Quanta::Object* prototype);
Quanta::Object* MathMlElementPrototype(Quanta::Context& ctx);
void RegisterSvgElementInterface(Quanta::Context& ctx, std::string_view localName, Quanta::Object* prototype);
// HTMLUnknownElement's prototype, and whether `localName` is a name no built-in element has (and is no custom element's).
Quanta::Object* UnknownHtmlElementPrototype(Quanta::Context& ctx);
bool IsUnknownHtmlElementName(Quanta::Context& ctx, std::string_view localName);

// ---- Shadow trees ----
// "attach a shadow root" to `element`, which has to be one that can host one: DomError if it is not.
std::optional<DomError> AttachShadow(Quanta::Context& ctx, Element* element, ShadowMode mode, SlotAssignment slotAssignment, bool delegatesFocus, bool clonable, bool serializable,
                                     ShadowRoot*& out);
bool IsValidCustomElementName(std::string_view name);
// Whether `a` is, or has, `b` in its shadow-including tree: a shadow-including inclusive ancestor of b (the
// same as host-including).
bool IsShadowIncludingInclusiveAncestor(const Node* a, const Node* b);
// A node's root, but through shadow hosts: the root of the tree that hosts the shadow tree it is in.
Node* ShadowIncludingRoot(Node* node);
// "retarget": `a` as seen from `against`.
Node* Retarget(Node* a, Node* against);
// The shadow root a node is in the tree of, if it is in one.
ShadowRoot* ContainingShadowRoot(Node* node);
// Slots (https://dom.spec.whatwg.org/#finding-slots-and-slottables).
bool IsSlot(const Node* node);
bool IsSlottable(const Node* node);
std::string SlotName(const Element* slot);
Element* FindSlot(Node* slottable, bool open);
std::vector<Node*> FindFlattenedSlottables(Element* slot);
void AssignSlottablesForSlot(Element* slot);
void AssignSlottablesForTree(Node* root);
// What the tree algorithms tell the shadow trees (when there are any).
bool HasShadowTrees();
void ShadowAfterInsert(Node* node, Node* parent);
void ShadowAfterRemove(Node* node, Node* parent, Element* wasAssignedTo);
void ShadowAttributeChanged(Element* element, const std::string& name, const std::string& namespaceUri, const std::optional<std::string>& oldValue,
                            const std::optional<std::string>& newValue);
// The functions dispatch asks a node about its tree.
const web::EventTargetOps* NodeEventOps();

// The names a page's window gains and loses as its elements come and go, which the window's script follows.
void WindowNamesOf(const Node* subtree, std::vector<std::string>& names);
// Whether `element` is named `name` for window[name]: its id does, or its name does if it is one of the few that may be.
bool HasWindowName(const Element* element, const std::string& name);
// The elements of the document that window[name] is made of (null if there are none), in tree order: from an index kept for the version of the tree.
const std::vector<Element*>* WindowNamedElements(Document* document, const std::string& name);
// What is kept of a document's names is let go.
void ForgetNameIndex(Document* document);

// ---- The tree ----
// Each is the algorithm of that name in the standard. All but the last return the error the standard
// raises, if it does; none has changed the tree when it does.

// "ensure pre-insertion validity" for inserting `node` into `parent` before `child` (null: at the end).
std::optional<DomError> EnsurePreInsertionValidity(Node* node, Node* parent, Node* child);
// appendChild and insertBefore.
std::optional<DomError> PreInsert(Node* node, Node* parent, Node* child);
// "move a node" into `parent` before `child`: PreInsert for a node that is kept, and so one that already has a parent.
std::optional<DomError> MoveBefore(Node* node, Node* parent, Node* child);
std::optional<DomError> AppendChild(Node* parent, Node* node);
// replaceChild.
std::optional<DomError> ReplaceChild(Node* parent, Node* node, Node* child);
// removeChild.
std::optional<DomError> RemoveChild(Node* parent, Node* child);
// "insert" and "remove" without the checks, for a parser that has made sure of what it does.
void InsertUnchecked(Node* node, Node* parent, Node* child);
void RemoveUnchecked(Node* node);
// "adopt": moves `node` and what is under it into `document`, taking it out of its parent.
void Adopt(Node* node, Document* document);

// "replace all": makes `node` (null for none; a fragment's children) the only child of `parent`.
void ReplaceAll(Node* parent, Node* node);
// Character data counts and cuts in UTF-16 units, which these convert from and to the WTF-8 it is kept in.
std::u16string ToUtf16(std::string_view text);
std::string FromUtf16(std::u16string_view units);
uint32_t Utf16Length(std::string_view text);
// A node's length as the standard has it: its characters for character data, its children for the rest.
uint32_t NodeLength(const Node* node);
// "replace data": IndexSizeError if the offset is past the end. Live ranges and observers hear of it.
std::optional<DomError> ReplaceData(CharacterData* node, uint32_t offset, uint32_t count, std::string_view replacement);
// "replace data" with the whole of it, and the setting of an attribute's value and its appending to an element:
// the changes the observers hear of. Native code that changes these goes through them.
void SetCharacterData(CharacterData* node, std::string data);
// The same for adding to the end of it, without copying what is there when nothing is watching.
// `fromParser`: the text is added a piece at a time by the parser: the observers are told of it once (see QueueCharacterDataRecord).
void AppendCharacterData(CharacterData* node, std::string_view data, bool fromParser = false);
void SetAttrValue(Attr* attribute, std::string value);
void AppendAttr(Element* element, Attr* attribute);
// textContent set on a node that can have children: replaces them with one Text node, or none for "".
void SetTextContent(Quanta::Context& ctx, Node* node, std::string text);
// cloneNode.
// `into`: the document the copy is made in (importNode: the one it is called on, where an element is made as that document makes it, which is a custom element if there is a definition); the node's own by default.
Node* CloneNode(Quanta::Context& ctx, Node* node, bool deep, Document* into = nullptr);
// isEqualNode.
bool IsEqualNode(const Node* a, const Node* b);
// compareDocumentPosition's bit set.
constexpr uint16_t kDisconnected = 1, kPreceding = 2, kFollowing = 4, kContains = 8, kContainedBy = 16, kImplementationSpecific = 32;
uint16_t CompareDocumentPosition(Node* a, Node* b);
// `a` comes before `b` in tree order (an ancestor before what it holds); nodes of two trees are put in an order of their own, which is fixed. A strict weak order, for sorting:
// what CompareDocumentPosition(a, b) & kFollowing says, worked out in one walk up from each.
bool TreeOrderLess(const Node* a, const Node* b);
// Puts each of `lists` in the order TreeOrderLess sorts it in. Where that would take many comparisons (each a walk up from both nodes), the elements are numbered
// instead by one walk of the tree from `root`, and sorted by their numbers; where any is not found in that walk each list is sorted by TreeOrderLess.
void SortInTreeOrder(const Node* root, const std::vector<std::vector<Element*>*>& lists);

// ---- Names ----
// Whether `name` is an XML Name (the Name production), and an NCName (one without a colon).
bool IsXmlName(std::string_view name);
bool IsValidName(std::string_view name);
bool IsValidAttributeName(std::string_view name);
bool IsNcName(std::string_view name);
struct QualifiedParts {
  std::string namespaceUri;  // empty: none
  std::string prefix;        // empty: none
  std::string localName;
};
// "validate" of the standard: whether `qualifiedName` is a QName (a prefix needs no namespace here).
std::optional<DomError> ValidateQualifiedName(std::string_view qualifiedName);
// "validate and extract" of the standard, for createElementNS, setAttributeNS and the like.
std::optional<DomError> ValidateAndExtract(std::string_view namespaceUri, std::string_view qualifiedName, QualifiedParts& out);

// ---- Attributes ----
// "set an attribute": puts `attribute` in the element's list, in the place of the one with its namespace
// and local name if there is one, which is `replaced`. InUseAttributeError if another element has it.
std::optional<DomError> SetAttributeNode(Quanta::Context& ctx, Element* element, AttrNode* attribute, AttrNode*& replaced);
// "remove an attribute" (an attribute of the element: its node, if it has one, keeps a copy of it).
void RemoveAttributeNode(Element* element, Attr* attribute);

// setAttribute-style access on an element: the name is lowered on an HTML element in an HTML document.
std::optional<std::string> GetAttribute(const Element* element, std::string_view name);
// InvalidCharacterError if `name` is not an XML Name.
std::optional<DomError> SetAttribute(Quanta::Context& ctx, Element* element, std::string_view name, std::string value);
bool RemoveAttribute(Element* element, std::string_view name);

}  // namespace solar::dom
