/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <cstring>
#include "solar/dom/Node.h"
#include "solar/css/WatchedAttributes.h"
#include "solar/dom/MediaHook.h"
#include "solar/dom/Damage.h"
#include "solar/dom/CustomElements.h"

#include "solar/dom/Mutation.h"
#include "solar/dom/Range.h"
#include "solar/dom/Traversal.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace solar::dom {

namespace {
struct StringHash {
  using is_transparent = void;
  size_t operator()(std::string_view text) const { return std::hash<std::string_view>()(text); }
};
}  // namespace

const std::string& Name::Interned(std::string_view text) {
  // Nodes are made by the one thread that owns the page, but workers and the network service share the process: the table is behind a lock. The names a thread
  // has looked up lately are kept in a little table of its own first (the texts are never let go, so what it points at stays): a page of thirty thousand elements
  // asks for a few dozen names, most of the time the one it asked for last, and took the lock and hashed twice each time.
  struct Recent {
    const std::string* entries[64] = {};
  };
  thread_local Recent recent;
  const size_t size = text.size();
  const size_t mix = size == 0 ? 0 : size * 31 + static_cast<unsigned char>(text[0]) * 7 + static_cast<unsigned char>(text[size / 2]) * 3 + static_cast<unsigned char>(text[size - 1]);
  const std::string*& slot = recent.entries[(mix ^ (mix >> 6)) & 63];
  if (slot && *slot == text) return *slot;
  static std::mutex lock;
  static std::unordered_set<std::string, StringHash, std::equal_to<>>* table = new std::unordered_set<std::string, StringHash, std::equal_to<>>();
  std::lock_guard<std::mutex> guard(lock);
  auto it = table->find(text);
  if (it == table->end()) it = table->emplace(text).first;
  slot = &*it;
  return *it;
}


namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::Heap;
using Quanta::Object;

// ---- Collector ----

void Node::Visit(Quanta::Visitor& visitor) {
  JsEventTarget::Visit(visitor);
  visitor.Mark(parentNode);
  visitor.Mark(firstChild);
  visitor.Mark(lastChild);
  visitor.Mark(previousSibling);
  visitor.Mark(nextSibling);
  // (A node that left the tree stays reachable from the committed tree until the next commit. What is the same as the field above is marked by it already.)
  if (committedLinks) {
    if (committedLinks->parent != parentNode) visitor.Mark(committedLinks->parent);
    if (committedLinks->first != firstChild) visitor.Mark(committedLinks->first);
    if (committedLinks->last != lastChild) visitor.Mark(committedLinks->last);
    if (committedLinks->previous != previousSibling) visitor.Mark(committedLinks->previous);
    if (committedLinks->next != nextSibling) visitor.Mark(committedLinks->next);
    if (committedLinks->assignedSlot != AssignedSlot()) visitor.Mark(committedLinks->assignedSlot);
  }
  visitor.Mark(nodeDocument);
  if (lists) {
    visitor.Mark(lists->childNodesList);
    visitor.Mark(lists->childrenList);
    visitor.Mark(lists->manualSlot);
    visitor.Mark(lists->assignedSlot);
    if (lists->registrations) {
      for (const Registration& registration : *lists->registrations) visitor.Mark(registration.observer);
    }
  }
}

void Document::Visit(Quanta::Visitor& visitor) {
  Node::Visit(visitor);
  visitor.Mark(implementation);
  visitor.Mark(templateContentsOwner);
  visitor.Mark(currentScript);
  visitor.Mark(focusedElement);
  visitor.Mark(committedFocused);
  visitor.Mark(committedHover);
  visitor.Mark(committedPressed);
  visitor.Mark(hoverElement);
  visitor.Mark(pressedElement);
  for (Quanta::Object* collection : specialCollections) visitor.Mark(collection);
  visitor.Mark(selection);
  visitor.Mark(window);
  visitor.Mark(globalObject);
  visitor.Mark(styleSheetList);
  visitor.Mark(adoptedStyleSheets);
  visitor.Mark(styleFlush);
  visitor.Mark(animationWake);
  for (const DrawAnimated& entry : drawAnimated) visitor.Mark(entry.element);
  for (Element* element : styleWatchedChanged) visitor.Mark(element);
  for (Element* element : animationKept) visitor.Mark(element);
  visitor.Mark(contentVisibilityWake);
  visitor.Mark(frameElement);
}

void DocumentFragment::Visit(Quanta::Visitor& visitor) {
  Node::Visit(visitor);
  visitor.Mark(host);
  visitor.Mark(adoptedStyleSheets);
  visitor.Mark(styleSheetList);
}

void AttrNode::Visit(Quanta::Visitor& visitor) {
  Node::Visit(visitor);
  if (attr) visitor.Mark(attr->ownerElement);
}

void Element::Visit(Quanta::Visitor& visitor) {
  Node::Visit(visitor);
  if (extras) {
    visitor.Mark(extras->contentDocument);
    visitor.Mark(extras->contentWindow);
    visitor.Mark(extras->attributeMap);
    visitor.Mark(extras->tokenList);
    visitor.Mark(extras->styleSheet);
    visitor.Mark(extras->inlineStyle);
    visitor.Mark(extras->dataset);
    visitor.Mark(extras->templateContents);
  }
  for (Attr* attribute : attributes) visitor.Mark(attribute->node);
  if (lists) {
    if (lists->committedAttributes && *lists->committedAttributes != attributes) {
      for (Attr* attribute : *lists->committedAttributes) visitor.Mark(attribute->node);
    }
    visitor.Mark(lists->committedShadowRoot);
    visitor.Mark(lists->shadowRoot);
  }
  if (rare) {
    for (Node* node : rare->committedAssignedNodes) visitor.Mark(node);
    for (Node* node : rare->assignedNodes) visitor.Mark(node);
    for (Node* node : rare->manuallyAssignedNodes) visitor.Mark(node);
    visitor.Mark(rare->customDefinition);
    for (const CustomReaction& reaction : rare->reactions) {
      visitor.Mark(reaction.definition);
      visitor.Mark(reaction.callback);
      for (const Quanta::Value& arg : reaction.args) visitor.Mark(arg);
    }
  }
}

namespace {
std::vector<Node*>& DirtyLinks() {
  static std::vector<Node*> list;
  return list;
}
}  // namespace

void CharacterData::KeepCommitted() {
  if (committedData_ || !committedOnce) return;
  // (The text of a script is not read by style or layout: it is not copied each time a bit is added to it.)
  const Element* parent = parentNode && parentNode->IsElement() ? static_cast<Element*>(parentNode) : nullptr;
  if (parent && parent->localName == "script") return;
  committedData_ = std::make_unique<std::string>(data);
}
void Attr::KeepCommitted() {
  if (!committedValue_ && ownerElement && ownerElement->committedOnce) committedValue_ = std::make_unique<std::string>(value);
}
namespace {

// An attribute taken off its element: its node, if it has one, keeps a copy of it, as an Attr node on no element does; the attribute goes at once, or at the
// commit if style and layout still see it there.
void LetGoOfAttr(Element* element, Attr* attribute) {
  if (AttrNode* node = attribute->node) {
    auto copy = std::make_unique<Attr>();
    copy->namespaceUri = attribute->namespaceUri;
    copy->prefix = attribute->prefix;
    copy->localName = attribute->localName;
    copy->value = attribute->value;
    copy->node = node;
    node->own = std::move(copy);
    node->attr = node->own.get();
    node->NoteWrite();
    attribute->node = nullptr;
  }
  attribute->ownerElement = nullptr;
  if (const std::vector<Attr*>* committed = element->CommittedAttributes(); committed && std::find(committed->begin(), committed->end(), attribute) != committed->end()) {
    element->lists->attributesGone.push_back(attribute);
    return;
  }
  delete attribute;
}

void LetGoOfGoneAttributes(Element* element) {
  if (!element->lists || element->lists->attributesGone.empty()) return;
  for (Attr* attribute : element->lists->attributesGone) delete attribute;
  element->lists->attributesGone.clear();
}

}  // namespace

void (*g_elementGoneHook)(Element*) = nullptr;

Element::~Element() {
  if (layoutHiddenKept && g_elementGoneHook) g_elementGoneHook(this);
  for (Attr* attribute : attributes) delete attribute;
  if (lists) {
    for (Attr* attribute : lists->attributesGone) delete attribute;
  }
}

void Element::KeepCommittedAttributes() {
  if (!CommittedAttributes() && committedOnce) MakeLists().committedAttributes = std::make_unique<std::vector<Attr*>>(attributes);
}

void MarkPendingSlow(Node* node, uint8_t kinds) {
  if (!node) return;
  if (!node->pendingMask) {
    std::vector<Node*>& list = DirtyLinks();
    node->dirtyIndex = static_cast<uint32_t>(list.size());
    list.push_back(node);
  }
  if ((kinds & (kPendingLinks | kPendingShadow)) && node->committedOnce && !node->committedLinks) {
    node->committedLinks = new Node::Links{node->parentNode, node->firstChild, node->lastChild, node->previousSibling, node->nextSibling, node->AssignedSlot()};
  }
  node->pendingMask |= kinds;
}

namespace {
void MarkLinks(Node* node) { MarkPending(node, kPendingLinks); }
}  // namespace

thread_local int g_committedViewDepth = 0;

// Moves when what an id or a name can be found by moves: a node that has one (or has what has one) is linked or unlinked, an id or a name attribute is set or
// taken off. And the same for the base of the document: a base element comes or goes, or its href changes.
static uint64_t g_nameVersion = 1;
static uint64_t g_baseVersion = 1;
uint64_t NameVersion() { return g_nameVersion; }
uint64_t BaseVersion() { return g_baseVersion; }
// What the elements of a document that are in its tree are found by, kept as they come and go, so that a name is not looked for by walking the whole tree: by id (in the order of
// the tree), and the elements that may have a name that is not an id (a name attribute, an object with an id). The ids are looked at again when asked for, for the elements whose
// attributes were touched or that came into the tree since.
namespace {
struct IdIndex {
  std::unordered_map<std::string, std::vector<Element*>> byId;
  std::unordered_map<Element*, std::string> idOf;  // the id an element is in byId by
  std::unordered_set<Element*> dirty;              // those to look at again
  std::unordered_set<Element*> nameCandidates;
  std::unordered_set<Element*> iframes;           // the iframe elements in the tree of the document (not those in shadow trees)
};
std::unordered_map<const Document*, IdIndex>& IdIndexes() {
  // (Never destroyed: nodes are destroyed while the program ends, and look in it then.)
  static auto* indexes = new std::unordered_map<const Document*, IdIndex>;
  return *indexes;
}
// The nodes that are in an index of some document. An element that is destroyed while it is in one (it was taken from the tree some way that did not say so, or its document was another by
// then) would be looked at again by SyncIds after it is gone: the destructor takes it out.
std::unordered_set<const Node*>& InNameIndex() {
  static auto* nodes = new std::unordered_set<const Node*>;
  return *nodes;
}
Document* DocumentOfTree(const Node* node) {
  while (node->parentNode) node = node->parentNode;
  return node->IsDocument() ? const_cast<Document*>(static_cast<const Document*>(node)) : nullptr;
}
void DropFromId(IdIndex& index, Element* element) {
  const auto at = index.idOf.find(element);
  if (at == index.idOf.end()) return;
  const auto bucket = index.byId.find(at->second);
  if (bucket != index.byId.end()) {
    bucket->second.erase(std::remove(bucket->second.begin(), bucket->second.end(), element), bucket->second.end());
    if (bucket->second.empty()) index.byId.erase(bucket);
  }
  index.idOf.erase(at);
}
void SyncIds(IdIndex& index, const Document* document) {
  if (index.dirty.empty()) return;
  // What a bucket had is in the order of the tree. What comes into it is held apart, sorted, and merged in at the end: a page whose templates repeat ids has buckets
  // of hundreds, and sorting the whole of each again for every few elements added was most of what appending to such a page cost.
  // (Kept by the id and not by the bucket: a bucket that is emptied while this goes on is taken out of the map.)
  std::unordered_map<std::string, std::vector<Element*>> added;
  for (Element* element : index.dirty) {
    const Attr* attribute = element->FindAttribute("", "id");
    const std::string now = attribute ? attribute->value : std::string();
    const auto at = index.idOf.find(element);
    if (at != index.idOf.end()) {
      if (at->second == now) continue;
      DropFromId(index, element);
    }
    if (now.empty()) continue;
    added[now].push_back(element);
    index.idOf[element] = now;
  }
  index.dirty.clear();
  // (Many at once are put in order by one walk of the tree, the buckets they go into with them: see SortInTreeOrder.)
  size_t comparisons = 0;
  for (auto& [id, elements] : added) {
    if (elements.size() > 1 || index.byId.count(id)) comparisons += elements.size() * 8;
  }
  static const bool comparing = std::getenv("SOLAR_TREE_ORDER_COMPARE") != nullptr;
  if (document && !comparing && comparisons * 64 >= LiveNodes() && !InCommittedView()) {
    std::vector<std::vector<Element*>*> buckets;
    for (auto& [id, elements] : added) {
      std::vector<Element*>* bucket = &index.byId[id];
      bucket->insert(bucket->end(), elements.begin(), elements.end());
      if (bucket->size() > 1) buckets.push_back(bucket);
    }
    SortInTreeOrder(document, buckets);
    return;
  }
  for (auto& [id, elements] : added) {
    std::vector<Element*>* bucket = &index.byId[id];
    if (elements.size() > 1) std::sort(elements.begin(), elements.end(), TreeOrderLess);
    const size_t sorted = bucket->size();
    bucket->insert(bucket->end(), elements.begin(), elements.end());
    if (sorted) std::inplace_merge(bucket->begin(), bucket->begin() + static_cast<std::ptrdiff_t>(sorted), bucket->end(), TreeOrderLess);
  }
}
// `add`: the elements of the subtree are to be looked at; otherwise they go out of the index.
void NoteNamedSubtree(Node* root, Document* document, bool add) {
  if (!document) return;
  IdIndex& index = IdIndexes()[document];
  for (Node* n = root; n; n = n->NextInTree(root)) {
    if (!n->IsElement()) continue;
    Element* element = static_cast<Element*>(n);
    if (add) {
      // (Only an element with an id is looked at by SyncIds, and only one that is in some index is in InNameIndex: most elements have neither an id nor a name,
      // and two sets with an entry for each element of a page, and a look at each again, were for nothing.)
      bool hasId = false, hasName = false;
      for (const Attr* attribute : element->attributes) {
        if (!attribute->namespaceUri.empty()) continue;
        if (attribute->localName == "id") hasId = true;
        else if (attribute->localName == "name") hasName = true;
      }
      const bool candidate = hasName || (hasId && element->IsHtml("object"));
      const bool iframe = element->IsHtml("iframe");
      if (hasId) index.dirty.insert(element);
      if (candidate) index.nameCandidates.insert(element);
      if (iframe) index.iframes.insert(element);
      if (hasId || candidate || iframe) InNameIndex().insert(element);
    } else {
      InNameIndex().erase(element);
      index.dirty.erase(element);
      DropFromId(index, element);
      index.nameCandidates.erase(element);
      index.iframes.erase(element);
    }
  }
}
}  // namespace
Element* ElementById(Document* document, const std::string& id) {
  const auto found = IdIndexes().find(document);
  if (found == IdIndexes().end()) return nullptr;
  SyncIds(found->second, document);
  const auto bucket = found->second.byId.find(id);
  return bucket == found->second.byId.end() || bucket->second.empty() ? nullptr : bucket->second.front();
}
const std::vector<Element*>* ElementsById(Document* document, const std::string& id) {
  const auto found = IdIndexes().find(document);
  if (found == IdIndexes().end()) return nullptr;
  SyncIds(found->second, document);
  const auto bucket = found->second.byId.find(id);
  return bucket == found->second.byId.end() ? nullptr : &bucket->second;
}
const std::unordered_set<Element*>* NameCandidates(Document* document) {
  static const std::unordered_set<Element*> none;
  const auto found = IdIndexes().find(document);
  return found == IdIndexes().end() ? &none : &found->second.nameCandidates;
}
const std::unordered_set<Element*>* IframeElementsOf(Document* document) {
  static const std::unordered_set<Element*> none;
  const auto found = IdIndexes().find(document);
  return found == IdIndexes().end() ? &none : &found->second.iframes;
}
void ForgetNamedElements(Document* document) {
  const auto found = IdIndexes().find(document);
  if (found == IdIndexes().end()) return;
  // (What was in it is not in an index any more; a node that is in the index of another document stays in the set.)
  for (Element* element : found->second.dirty) InNameIndex().erase(element);
  for (Element* element : found->second.nameCandidates) InNameIndex().erase(element);
  for (Element* element : found->second.iframes) InNameIndex().erase(element);
  for (const auto& [element, id] : found->second.idOf) InNameIndex().erase(element);
  IdIndexes().erase(found);
}
// A node that is destroyed is taken out of every index it is in (see InNameIndex).
static void ForgetDestroyedNode(Node* node) {
  if (!InNameIndex().erase(node)) return;
  Element* element = static_cast<Element*>(node);
  for (auto& [document, index] : IdIndexes()) {
    index.dirty.erase(element);
    index.nameCandidates.erase(element);
    index.iframes.erase(element);
    DropFromId(index, element);
  }
}
static void NoteAttributeName(const Attr* attribute, Element* element = nullptr) {
  if (!attribute->namespaceUri.empty()) return;
  if (attribute->localName == "id" || attribute->localName == "name") {
    ++g_nameVersion;
    if (element) {
      if (Document* document = DocumentOfTree(element)) {
        IdIndex& index = IdIndexes()[document];
        index.dirty.insert(element);
        InNameIndex().insert(element);
        index.nameCandidates.insert(element);
      }
    }
  } else if (attribute->localName == "href" && (!attribute->ownerElement || attribute->ownerElement->IsHtml("base"))) ++g_baseVersion;
}
// Whether linking or unlinking the node can change what an id or a name finds, or the base.
static void NoteSubtreeLinked(const Node* node) {
  if (!node->IsElement()) return;
  bool named = false, base = false;
  // (Only an id, a name or a <base> in what comes or goes changes anything: a version for every element with children made the index of names at the next document.x again.)
  const Node* n = node;
  do {
    if (n->IsElement()) {
      const Element* element = static_cast<const Element*>(n);
      if (element->IsHtml("base")) base = true;
      for (const Attr* attribute : element->attributes) {
        if (attribute->namespaceUri.empty() && (attribute->localName == "id" || attribute->localName == "name")) named = true;
      }
    }
    n = node->firstChild ? const_cast<Node*>(n)->NextInTree(node) : nullptr;
  } while (n && !(named && base));
  if (named) ++g_nameVersion;
  if (base) ++g_baseVersion;
}

namespace {
// The versions of the documents and their states, as script moves them and as they were when last committed.
uint64_t g_documentVersion = 1;
uint64_t g_stateVersion = 1;
uint64_t g_structureVersion = 1;  // the same, but not for a change of what text says (an element is as it was, for what style and animations look at)
uint64_t g_committedStructureVersion = 1;
uint64_t g_committedDocumentVersion = 1;
uint64_t g_committedStateVersion = 1;
}  // namespace

void CommitPending() {
  std::vector<Node*>& list = DirtyLinks();
  // (Nothing waits to be committed, and no version has moved since the last time: the view is as it was, and no one is told it is another.)
  const bool anything = !list.empty() || g_committedDocumentVersion != g_documentVersion || g_committedStructureVersion != g_structureVersion || g_committedStateVersion != g_stateVersion;
  // (Whether what the view shows changed: not when the nodes' only marks are of their versions and their committed versions are what they are already. The style engine
  // marks those above an element whose style it made so, and told their committed versions itself. Taken for a change, each element a walk over the page asked the style
  // of made the next ask look at all of its styles again.)
  static const bool everyCommit = std::getenv("SOLAR_COMMIT_EVERY_MARK") != nullptr;
  bool viewChanged = g_committedDocumentVersion != g_documentVersion || g_committedStructureVersion != g_structureVersion || g_committedStateVersion != g_stateVersion;
  g_committedDocumentVersion = g_documentVersion;
  g_committedStructureVersion = g_structureVersion;
  g_committedStateVersion = g_stateVersion;
  for (Node* node : list) {
    if (!node) {  // (it died before this: see ~Node)
      viewChanged = true;
      continue;
    }
    const uint8_t mask = node->pendingMask;
    node->pendingMask = 0;
    node->committedOnce = true;
    if (everyCommit || (mask & ~kPendingVersions) || !node->IsElement()) viewChanged = true;
    if ((mask & kPendingAttributes) && node->IsElement()) {
      Element* element = static_cast<Element*>(node);
      // (What the element kept of its attributes and of their values is what they are from here.)
      if (std::vector<Attr*>* committed = element->CommittedAttributes()) {
        for (Attr* attribute : *committed) attribute->committedValue_.reset();
        element->lists->committedAttributes.reset();
      }
      LetGoOfGoneAttributes(element);
      for (Attr* attribute : element->attributes) attribute->committedValue_.reset();
    }
    if (mask & (kPendingLinks | kPendingShadow)) {
      delete node->committedLinks;  // the committed ones are the pending ones from here
      node->committedLinks = nullptr;
    }
    if (mask & kPendingShadow) {
      if (node->IsElement()) {
        Element* element = static_cast<Element*>(node);
        if (element->lists) element->lists->committedShadowRoot = element->lists->shadowRoot;
        if (element->rare) element->rare->committedAssignedNodes = element->rare->assignedNodes;
      }
    }
    if ((mask & kPendingVersions) && node->IsElement()) {
      Element* element = static_cast<Element*>(node);
      const Element::Versions now{element->attrVersion, element->stateVersion, element->childrenVersion, element->childAttrVersion, element->animVersion, element->animInheritVersion, element->subtreeVersion, element->subtreeSelectorVersion};
      const Element::Versions& was = element->committedVersions;
      if (was.attr != now.attr || was.state != now.state || was.children != now.children || was.childAttr != now.childAttr || was.anim != now.anim || was.animInherit != now.animInherit ||
          was.subtree != now.subtree || was.selectorSubtree != now.selectorSubtree) viewChanged = true;
      element->committedVersions = now;
    }
    if ((mask & kPendingAnimated) && node->IsElement()) {
      Element* element = static_cast<Element*>(node);
      if (element->rare) element->rare->committedAnimatedValues = element->rare->animatedValues;
    }
    if ((mask & kPendingControl) && node->IsElement()) {
      Element* element = static_cast<Element*>(node);
      if (element->rare) element->rare->committedControl = element->rare->control;
    }
    if ((mask & kPendingDocumentState) && node->IsDocument()) {
      Document* document = static_cast<Document*>(node);
      document->committedFocused = document->focusedElement;
      document->committedHover = document->hoverElement;
      document->committedPressed = document->pressedElement;
    }
    if ((mask & kPendingText) && node->IsCharacterData()) {
      CharacterData* text = static_cast<CharacterData*>(node);
      text->committedData_.reset();  // (what it kept of its data is what the data is from here)
    }
  }
  list.clear();
  if (anything && g_commitHook) g_commitHook(viewChanged);
}

namespace {
std::vector<Element*>& DirtyControls() {
  static std::vector<Element*> list;
  return list;
}
}  // namespace

void MarkControlDirty(Element* control) {
  if (!control || control->controlDirty) return;
  control->controlDirty = true;
  DirtyControls().push_back(control);
}

// (One that is taken is left as a gap, and the gaps are closed now and then: taken out one at a time from the front, the list of a page of thousands of buttons was
// moved along for each, most of the time of the page's first frame.)
namespace {
size_t g_dirtyControlsFirst = 0;  // the gaps before it are all there is before it
size_t g_dirtyControlsGaps = 0;
}  // namespace

Element* TakeDirtyControl(const Document* document) {
  static const bool erasing = std::getenv("SOLAR_CONTROLS_ERASE") != nullptr;
  std::vector<Element*>& controls = DirtyControls();
  if (erasing) {
    for (size_t i = 0; i < controls.size();) {
      Element* control = controls[i];
      if (control->nodeDocument && control->nodeDocument != document) {
        ++i;
        continue;
      }
      controls.erase(controls.begin() + static_cast<ptrdiff_t>(i));
      control->controlDirty = false;
      if (control->nodeDocument) return control;
    }
    return nullptr;
  }
  Element* found = nullptr;
  for (size_t i = g_dirtyControlsFirst; i < controls.size(); ++i) {
    Element* control = controls[i];
    if (!control || (control->nodeDocument && control->nodeDocument != document)) continue;
    controls[i] = nullptr;
    ++g_dirtyControlsGaps;
    control->controlDirty = false;
    if (control->nodeDocument) {
      found = control;
      break;
    }
  }
  while (g_dirtyControlsFirst < controls.size() && !controls[g_dirtyControlsFirst]) ++g_dirtyControlsFirst;
  if (g_dirtyControlsFirst == controls.size()) {
    controls.clear();
    g_dirtyControlsFirst = g_dirtyControlsGaps = 0;
  } else if (g_dirtyControlsGaps > 64 && g_dirtyControlsGaps * 2 > controls.size()) {
    std::erase(controls, nullptr);
    g_dirtyControlsFirst = g_dirtyControlsGaps = 0;
  }
  return found;
}
size_t DirtyControlCount() { return DirtyControls().size() - g_dirtyControlsGaps; }

CommittedViewScope::CommittedViewScope() {
  if (g_committedViewDepth == 0) CommitPending();
  ++g_committedViewDepth;
}
CommittedViewScope::~CommittedViewScope() { --g_committedViewDepth; }

// ---- Letting a document go ----

namespace {
void (*g_documentGone)(Document*) = nullptr;

void TellGone(Document* document, int depth) {
  if (!g_documentGone || !document || depth > 8) return;
  g_documentGone(document);
  for (Node* n = document; n; n = n->NextInTree(document)) {
    if (n->IsElement() && static_cast<Element*>(n)->X().contentDocument) TellGone(static_cast<Element*>(n)->X().contentDocument, depth + 1);
  }
}
}  // namespace

void SetDocumentGoneHook(void (*hook)(Document*)) { g_documentGone = hook; }

void DisposeDocument(Document* document) {
  if (!document) return;
  TellGone(document, 0);
  ForgetNameIndex(document);
  ForgetNamedElements(document);
  // Every node that hangs from it, through the children, the shadow trees and the contents of templates.
  std::vector<Node*> all;
  std::vector<Node*> pending = {document};
  while (!pending.empty()) {
    Node* root = pending.back();
    pending.pop_back();
    for (Node* n = root; n; n = n->NextInTree(root)) {
      all.push_back(n);
      if (n->IsElement()) {
        Element* e = static_cast<Element*>(n);
        if (e->Shadow()) pending.push_back(e->Shadow());
        if (e->X().templateContents) pending.push_back(e->X().templateContents);
      }
    }
  }
  for (Node* n : all) {
    MarkLinks(n);
    MarkPending(n, kPendingShadow);
    n->parentNode = n->firstChild = n->lastChild = n->previousSibling = n->nextSibling = nullptr;
    if (n->lists) {
      // (What style and layout see of it stays until the commit: its shadow root and attributes as they were.)
      ShadowRoot* const committedShadow = n->lists->committedShadowRoot;
      std::unique_ptr<std::vector<Attr*>> committedAttributes = std::move(n->lists->committedAttributes);
      std::vector<Attr*> attributesGone = std::move(n->lists->attributesGone);
      n->lists.reset();
      if (committedShadow || committedAttributes || !attributesGone.empty()) {
        Node::Lists& kept = n->MakeLists();
        kept.committedShadowRoot = committedShadow;
        kept.committedAttributes = std::move(committedAttributes);
        kept.attributesGone = std::move(attributesGone);
      }
    }
    n->ClearEvents();
    if (n != document) n->nodeDocument = nullptr;
    if (n->IsElement()) {
      Element* e = static_cast<Element*>(n);
      {
        std::vector<Attr*> attributes = std::move(e->attributes);
        e->attributes.clear();
        for (Attr* attribute : attributes) LetGoOfAttr(e, attribute);
      }
      if (e->X().styleSheet) NoteSheetOwnersChanged();
      if (e->extras) e->extras->attributeMap = e->extras->tokenList = e->extras->styleSheet = e->extras->inlineStyle = e->extras->dataset = nullptr;
      if (e->extras) e->extras->templateContents = nullptr;
      e->rare.reset();
      if (e->extras) e->extras->contentDocument = nullptr;
      if (e->extras) e->extras->contentWindow = nullptr;
      if (e->extras) e->extras->frameBlankPending = false;
      e->layoutStyle.reset();
    } else if (n->IsCharacterData()) {
      static_cast<CharacterData*>(n)->data.clear();
    }
  }
  document->layoutTree.reset();
  document->damage.reset();
  document->focusedElement = document->hoverElement = document->pressedElement = document->currentScript = nullptr;
  MarkPending(document, kPendingDocumentState);
  document->templateContentsOwner = nullptr;
  document->frameElement = nullptr;
  // The realm and the context go with the page: what is still on its way to this document (a script that finishes loading after the page was left) must find
  // them gone, not a freed realm to queue a task in.
  document->realm = nullptr;
  document->context = nullptr;
}

// ---- Making nodes ----

namespace {
uint64_t g_treeVersion = 1;
}

uint64_t TreeVersion() { return g_treeVersion; }

namespace {
size_t g_liveNodes = 0;
}
Node::Node() { ++g_liveNodes; }
std::vector<Element*>& DeadElements() {
  static thread_local std::vector<Element*> dead;
  return dead;
}

Node::~Node() {
  delete committedLinks;
  --g_liveNodes;
  if (nodeType == NodeType::Element) {
    DeadElements().push_back(static_cast<Element*>(this));
    if (g_elementGone) g_elementGone(this);
  }
  if (!InNameIndex().empty()) ForgetDestroyedNode(this);
  if (g_mediaAttached.load(std::memory_order_relaxed) > 0 && g_mediaDetach) g_mediaDetach(this);
  if (g_canvasAttached.load(std::memory_order_relaxed) > 0 && g_canvasDetach) g_canvasDetach(this);
  if (controlDirty) {
    std::vector<Element*>& controls = DirtyControls();
    controls.erase(std::remove_if(controls.begin(), controls.end(), [this](Element* e) { return static_cast<Node*>(e) == this; }), controls.end());
  }
  if (pendingMask) {
    // (Not erased from the list: that was a search of all of it for each of the nodes that die dirty, which a script that makes and drops tens of thousands
    // of them between two frames made quadratic. Its place is emptied, and CommitPending skips what is empty.)
    std::vector<Node*>& list = DirtyLinks();
    if (dirtyIndex < list.size() && list[dirtyIndex] == this) list[dirtyIndex] = nullptr;
  }
}
size_t LiveNodes() { return g_liveNodes; }
size_t LiveDocuments() { return 0; }
uint64_t DocumentVersion() { return g_committedViewDepth ? g_committedDocumentVersion : g_documentVersion; }
uint64_t StructureVersion() { return g_committedViewDepth ? g_committedStructureVersion : g_structureVersion; }
namespace { uint64_t g_sheetOwnersVersion = 1; }
uint64_t SheetOwnersVersion() { return g_sheetOwnersVersion; }
void NoteSheetOwnersChanged() { ++g_sheetOwnersVersion; }
uint64_t StateVersion() { return g_committedViewDepth ? g_committedStateVersion : g_stateVersion; }

namespace {
std::string (*g_baseUriProvider)(const Document*) = nullptr;
}
void SetDocumentBaseUriProvider(std::string (*provider)(const Document*)) { g_baseUriProvider = provider; }
std::string DocumentBaseUri(const Document* document) { return g_baseUriProvider ? g_baseUriProvider(document) : document->url; }
void (*g_treeChangeHook)() = nullptr;
bool (*g_stateIsLocalHook)(Document* document, Element* element) = nullptr;
bool (*g_beingRenderedHook)(Element* element) = nullptr;
void (*g_nodeRemovedHook)(Node* node) = nullptr;
void NoteTreeChange() {
  ++g_treeVersion;
  ++g_documentVersion;
  ++g_structureVersion;
  if (g_treeChangeHook) g_treeChangeHook();
}

// A change of the text of a node: the lines it is in are not what they were, but no element is (unless the text was nothing or is now: :empty).
void NoteTextChange(bool wasEmpty, bool isEmpty) {
  ++g_treeVersion;
  ++g_documentVersion;
  if (wasEmpty != isEmpty) ++g_structureVersion;
  if (g_treeChangeHook) g_treeChangeHook();
}

// A change of a node: the document changed with it only if the node is in one (what a script builds before it puts it in is not drawn).
void NoteTreeChangeAt(const Node* node) {
  bool connected = false;
  for (const Node* n = node; n;) {
    if (n->IsDocument()) {
      connected = true;
      break;
    }
    const Node* up = n->parentNode;
    if (!up && n->IsFragment() && static_cast<const DocumentFragment*>(n)->isShadowRoot) up = static_cast<const DocumentFragment*>(n)->host;
    n = up;
  }
  ++g_treeVersion;
  if (connected) {
    ++g_documentVersion;
    ++g_structureVersion;
  }
  if (g_treeChangeHook) g_treeChangeHook();
}

namespace {
// The elements from `element` up (through the host of a shadow root): the ones a state of it (hover, active) is of.
void StateChain(Element* element, std::vector<Node*>& chain) {
  for (Node* node = element; node;) {
    chain.push_back(node);
    Node* up = node->parentNode;
    if (up && up->IsFragment() && static_cast<DocumentFragment*>(up)->isShadowRoot) up = static_cast<DocumentFragment*>(up)->host;
    node = up;
  }
}
}  // namespace

// `skip`: the ones above that have the state both before and after (a move of the pointer from one element to another inside the same ones leaves the :hover of those as it was).
static void NoteStateChangeOf(Element* element, const std::vector<Node*>& skip) {
  if (element && element->nodeDocument) MarkPending(element->nodeDocument, kPendingDocumentState);
  const bool local = g_stateIsLocalHook && element && element->nodeDocument && g_stateIsLocalHook(element->nodeDocument, element);
  std::vector<Node*> chain;
  StateChain(element, chain);
  for (Node* node : chain) {
    if (!skip.empty() && std::find(skip.begin(), skip.end(), node) != skip.end()) continue;
    NoteDamage(node, local ? kDamageState : kDamageAttributes);
  }
  // (A state — hover, focus, :defined — is no change of the tree: what is kept of the others stays; the elements it is of, and the ones above, are made anew.)
  ++g_stateVersion;
  if (g_treeChangeHook) g_treeChangeHook();
}

void NoteStateChange(Element* element) { NoteStateChangeOf(element, {}); }

void NoteOwnStateChange(Element* element) {
  static const bool asBefore = std::getenv("SOLAR_DEFINED_UP") != nullptr;
  if (asBefore || !element) return NoteStateChange(element);
  if (element->nodeDocument) MarkPending(element->nodeDocument, kPendingDocumentState);
  const bool local = g_stateIsLocalHook && element->nodeDocument && g_stateIsLocalHook(element->nodeDocument, element);
  NoteDamage(element, local ? kDamageState : kDamageAttributes);
  ++g_stateVersion;
  if (g_treeChangeHook) g_treeChangeHook();
}

// The state of the chain of `old` and the chain of `element` changes where the two differ: the shared part (the page, the body, the boxes both are in) has it before and after.
static void NoteStateMove(Element* old, Element* element) {
  std::vector<Node*> before, after;
  StateChain(old, before);
  StateChain(element, after);
  if (old) NoteStateChangeOf(old, after);
  if (element) NoteStateChangeOf(element, before);
}

void SetHoverElement(Document* document, Element* element) {
  if (document->hoverElement == element) return;
  Element* old = document->hoverElement;
  document->hoverElement = element;
  document->NoteWrite();
  NoteStateMove(old, element);
}

void SetPressedElement(Document* document, Element* element) {
  if (document->pressedElement == element) return;
  Element* old = document->pressedElement;
  document->pressedElement = element;
  document->NoteWrite();
  NoteStateMove(old, element);
}

namespace {

char g_prototypeKeys[12];

char* PrototypeKey(Interface interface) { return &g_prototypeKeys[static_cast<int>(interface)]; }

template <typename T>
T* Make(Context& ctx, Interface interface, NodeType type, Document* document) {
  T* node = Heap::Allocate<T>();
  node->nodeType = type;
  node->nodeDocument = document;
  node->ops = NodeEventOps();
  node->initialize_prototype(InterfacePrototype(ctx, interface));
  return node;
}

}  // namespace

void SetInterfacePrototype(Context& ctx, Interface interface, Object* prototype) { qe::SetRealmData(ctx, PrototypeKey(interface), prototype); }

Object* InterfacePrototype(Context& ctx, Interface interface) { return static_cast<Object*>(qe::GetRealmData(ctx, PrototypeKey(interface))); }

Document* NewDocument(Context& ctx, bool isHtml, bool xmlInterface) {
  Document* document = Make<Document>(ctx, xmlInterface && InterfacePrototype(ctx, Interface::XmlDocument) ? Interface::XmlDocument : Interface::Document, NodeType::Document, nullptr);
  document->isXmlDocument = xmlInterface;
  document->context = &ctx;
  document->isHtml = isHtml;
  document->contentType = isHtml ? "text/html" : "application/xml";
  return document;
}

Document* TemplateContentsOwner(Context& ctx, Document* document) {
  if (!document->templateContentsOwner) {
    document->templateContentsOwner = NewDocument(ctx, document->isHtml);
    document->NoteWrite();
    // It is its own owner, so that a template inside a template's contents has contents of the same kind.
    document->templateContentsOwner->templateContentsOwner = document->templateContentsOwner;
  }
  return document->templateContentsOwner;
}

Element* NewElement(Context& ctx, Document* document, std::string_view localName, std::string_view namespaceUri, std::string_view prefix) {
  Element* element = Make<Element>(ctx, namespaceUri == kHtmlNamespace && InterfacePrototype(ctx, Interface::HtmlElement) ? Interface::HtmlElement : Interface::Element, NodeType::Element, document);
  if (namespaceUri == kHtmlNamespace) {
    if (Object* prototype = HtmlElementPrototype(ctx, localName)) element->initialize_prototype(prototype);
  }
  element->localName = localName;
  element->namespaceUri = namespaceUri;
  element->prefix = prefix;
  // A form control shows something from the start.
  if (namespaceUri == kHtmlNamespace && (localName == "input" || localName == "select" || localName == "textarea" || localName == "button")) MarkControlDirty(element);
  if (namespaceUri == kSvgNamespace) {
    if (Object* prototype = SvgElementPrototype(ctx, localName)) element->initialize_prototype(prototype);
  }
  if (namespaceUri == kMathMlNamespace) {
    if (Object* prototype = MathMlElementPrototype(ctx)) element->initialize_prototype(prototype);
  }
  if (namespaceUri == kHtmlNamespace && IsValidCustomElementName(localName)) element->customState = CustomState::Undefined;
  if (namespaceUri == kHtmlNamespace && localName == "template" && document) {
    DocumentFragment* contents = NewDocumentFragment(ctx, TemplateContentsOwner(ctx, document));
    contents->host = element;
    element->MakeX().templateContents = contents;
    element->NoteWrite();
  }
  return element;
}

CharacterData* NewText(Context& ctx, Document* document, std::string data) {
  CharacterData* text = Make<CharacterData>(ctx, Interface::Text, NodeType::Text, document);
  text->data = std::move(data);
  MarkPending(text, kPendingText);
  return text;
}

CharacterData* NewComment(Context& ctx, Document* document, std::string data) {
  CharacterData* comment = Make<CharacterData>(ctx, Interface::Comment, NodeType::Comment, document);
  comment->data = std::move(data);
  MarkPending(comment, kPendingText);
  return comment;
}

CharacterData* NewCdataSection(Context& ctx, Document* document, std::string data) {
  CharacterData* section = Make<CharacterData>(ctx, Interface::CdataSection, NodeType::CdataSection, document);
  section->data = std::move(data);
  MarkPending(section, kPendingText);
  return section;
}

CharacterData* NewProcessingInstruction(Context& ctx, Document* document, std::string target, std::string data) {
  CharacterData* instruction = Make<CharacterData>(ctx, Interface::ProcessingInstruction, NodeType::ProcessingInstruction, document);
  instruction->target = std::move(target);
  instruction->data = std::move(data);
  return instruction;
}

DocumentType* NewDocumentType(Context& ctx, Document* document, std::string name, std::string publicId, std::string systemId) {
  DocumentType* type = Make<DocumentType>(ctx, Interface::DocumentType, NodeType::DocumentType, document);
  type->name = std::move(name);
  type->publicId = std::move(publicId);
  type->systemId = std::move(systemId);
  return type;
}

DocumentFragment* NewDocumentFragment(Context& ctx, Document* document) {
  return Make<DocumentFragment>(ctx, Interface::DocumentFragment, NodeType::DocumentFragment, document);
}

Attr* NewAttr(Context&, Document*, std::string_view namespaceUri, std::string_view prefix, std::string_view localName, std::string value) {
  Attr* attribute = new Attr();
  attribute->namespaceUri = namespaceUri;
  attribute->prefix = prefix;
  attribute->localName = localName;
  attribute->value = std::move(value);
  return attribute;
}

AttrNode* NewAttrNode(Context& ctx, Document* document, std::string_view namespaceUri, std::string_view prefix, std::string_view localName, std::string value) {
  AttrNode* node = Make<AttrNode>(ctx, Interface::Attr, NodeType::Attribute, document);
  node->own.reset(NewAttr(ctx, document, namespaceUri, prefix, localName, std::move(value)));
  node->attr = node->own.get();
  node->attr->node = node;
  return node;
}

AttrNode* NodeOfAttr(Context& ctx, Attr* attribute) {
  if (!attribute) return nullptr;
  if (attribute->node) return attribute->node;
  Element* owner = attribute->ownerElement;
  AttrNode* node = Make<AttrNode>(ctx, Interface::Attr, NodeType::Attribute, owner ? owner->nodeDocument : nullptr);
  node->attr = attribute;
  attribute->node = node;
  node->NoteWrite();
  if (owner) owner->NoteWrite();
  return node;
}

// ---- Queries ----

size_t Node::ChildCount() const {
  size_t count = 0;
  for (const Node* child = FirstChildOf(this); child; child = NextSiblingOf(child)) ++count;
  return count;
}

Node* Node::Root() {
  Node* node = this;
  while (ParentOf(node)) node = ParentOf(node);
  return node;
}

bool Node::Contains(const Node* other) const {
  for (; other; other = ParentOf(other)) {
    if (other == this) return true;
  }
  return false;
}

size_t Node::IndexInParent() const {
  size_t index = 0;
  for (const Node* node = PreviousSiblingOf(this); node; node = PreviousSiblingOf(node)) ++index;
  return index;
}

Node* Node::NextInTree(const Node* root) {
  if (FirstChildOf(this)) return FirstChildOf(this);
  for (Node* node = this; node && node != root; node = ParentOf(node)) {
    if (NextSiblingOf(node)) return NextSiblingOf(node);
  }
  return nullptr;
}

bool Node::HasDescendantText() const {
  for (Node* node = firstChild; node; node = node->NextInTree(this)) {
    if (node->IsText() && !static_cast<CharacterData*>(node)->data.empty()) return true;
  }
  return false;
}

std::string Node::DescendantText() const {
  std::string text;
  for (Node* node = firstChild; node;) {
    if (node->IsText()) text += static_cast<CharacterData*>(node)->data;
    Node* next = node->NextInTree(this);
    node = next;
  }
  return text;
}

Element* Document::DocumentElement() const {
  for (Node* child = firstChild; child; child = child->nextSibling) {
    if (child->IsElement()) return static_cast<Element*>(child);
  }
  return nullptr;
}

DocumentType* Document::Doctype() const {
  for (Node* child = firstChild; child; child = child->nextSibling) {
    if (child->IsDocumentType()) return static_cast<DocumentType*>(child);
  }
  return nullptr;
}

// ---- The names of the window ----

// The names elements under `subtree` have for window[name]: ids, and the names of those that may have one.
void WindowNamesOf(const Node* subtree, std::vector<std::string>& names) {
  for (const Node* node = subtree; node; node = const_cast<Node*>(node)->NextInTree(subtree)) {
    const Element* element = AsElement(node);
    if (!element) continue;
    if (const Attr* id = element->FindAttribute("", "id"); id && !id->value.empty()) names.push_back(id->value);
    if (element->IsHtml() && (element->localName == "embed" || element->localName == "form" || element->localName == "img" || element->localName == "object")) {
      if (const Attr* name = element->FindAttribute("", "name"); name && !name->value.empty()) names.push_back(name->value);
    }
  }
}



// ---- Insertion and removal ----

namespace {

DomError HierarchyRequest(const char* message) { return {"HierarchyRequestError", message}; }

Document* DocumentOf(Node* node) { return node->IsDocument() ? static_cast<Document*>(node) : node->nodeDocument; }

bool HasElementChild(const Node* parent, const Node* except = nullptr) {
  for (const Node* child = parent->firstChild; child; child = child->nextSibling) {
    if (child->IsElement() && child != except) return true;
  }
  return false;
}

bool DoctypeFollows(const Node* child) {
  for (const Node* node = child->nextSibling; node; node = node->nextSibling) {
    if (node->IsDocumentType()) return true;
  }
  return false;
}

bool ElementPrecedes(const Node* child) {
  for (const Node* node = child->previousSibling; node; node = node->previousSibling) {
    if (node->IsElement()) return true;
  }
  return false;
}

// What the standard checks of an insertion and of a replacement alike. `replacing` names the child
// that is going away, which does not count against the node that takes its place.
std::optional<DomError> Validate(Node* node, Node* parent, Node* child, bool replacing) {
  if (!parent->IsDocument() && !parent->IsFragment() && !parent->IsElement()) return HierarchyRequest("The parent is not a Document, DocumentFragment or Element");
  if (IsShadowIncludingInclusiveAncestor(node, parent)) return HierarchyRequest("The new child contains the parent");
  if (child && child->parentNode != parent) return DomError{"NotFoundError", "The child is not a child of this node"};
  if (!node->IsFragment() && !node->IsDocumentType() && !node->IsElement() && !node->IsCharacterData()) return HierarchyRequest("This node type cannot be inserted");
  if (node->IsText() && parent->IsDocument()) return HierarchyRequest("A Text node cannot be a child of a Document");
  if (node->IsDocumentType() && !parent->IsDocument()) return HierarchyRequest("A doctype can only be a child of a Document");
  if (!parent->IsDocument()) return std::nullopt;

  const Node* going = replacing ? child : nullptr;
  if (node->IsFragment()) {
    size_t elements = 0;
    for (const Node* n = node->firstChild; n; n = n->nextSibling) {
      if (n->IsElement()) ++elements;
      if (n->IsText()) return HierarchyRequest("A Document cannot have a Text child");
    }
    if (elements > 1) return HierarchyRequest("A Document can have only one element child");
    if (elements == 1) {
      if (HasElementChild(parent, going) || (!replacing && child && child->IsDocumentType()) || (child && DoctypeFollows(child))) {
        return HierarchyRequest("A Document can have only one element child");
      }
    }
  } else if (node->IsElement()) {
    if (HasElementChild(parent, going) || (!replacing && child && child->IsDocumentType()) || (child && DoctypeFollows(child))) {
      return HierarchyRequest("A Document can have only one element child");
    }
  } else if (node->IsDocumentType()) {
    bool hasOther = false;
    for (const Node* n = parent->firstChild; n; n = n->nextSibling) {
      if (n->IsDocumentType() && n != going) hasOther = true;
    }
    if (hasOther || (child && ElementPrecedes(child)) || (!child && HasElementChild(parent))) return HierarchyRequest("A Document can have only one doctype, before its element");
  }
  return std::nullopt;
}

void Unlink(Node* node) {
  NoteSubtreeLinked(node);
  if (node->parentNode) NoteNamedSubtree(node, DocumentOfTree(node->parentNode), false);
  NoteTreeChangeAt(node->parentNode);
  NoteDamage(node->parentNode, kDamageChildren);
  Node* parent = node->parentNode;
  MarkLinks(node);
  MarkLinks(parent);
  MarkLinks(node->previousSibling);
  MarkLinks(node->nextSibling);
  if (node->previousSibling) {
    node->previousSibling->nextSibling = node->nextSibling;
    node->previousSibling->NoteWrite();
  } else {
    parent->firstChild = node->nextSibling;
  }
  if (node->nextSibling) {
    node->nextSibling->previousSibling = node->previousSibling;
    node->nextSibling->NoteWrite();
  } else {
    parent->lastChild = node->previousSibling;
  }
  parent->NoteWrite();
  node->parentNode = nullptr;
  node->previousSibling = nullptr;
  node->nextSibling = nullptr;
  node->NoteWrite();
  ForgetDamage(node);
}

void Link(Node* node, Node* parent, Node* child) {
  NoteSubtreeLinked(node);
  NoteNamedSubtree(node, DocumentOfTree(parent), true);
  NoteTreeChangeAt(parent);
  g_appending = child == nullptr;
  NoteDamage(parent, kDamageChildren);
  g_appending = false;
  MarkLinks(node);
  MarkLinks(parent);
  MarkLinks(child ? child->previousSibling : parent->lastChild);
  MarkLinks(child);
  node->parentNode = parent;
  node->previousSibling = child ? child->previousSibling : parent->lastChild;
  node->nextSibling = child;
  if (node->previousSibling) {
    node->previousSibling->nextSibling = node;
    node->previousSibling->NoteWrite();
  } else {
    parent->firstChild = node;
  }
  if (child) {
    child->previousSibling = node;
    child->NoteWrite();
  } else {
    parent->lastChild = node;
  }
  parent->NoteWrite();
  node->NoteWrite();
  if (g_insertHook) g_insertHook(node);
}

void SetDocumentOfTree(Node* node, Document* document) {
  ++g_nameVersion;
  ++g_baseVersion;
  for (Node* n = node; n; n = n->NextInTree(node)) {
    if (n->nodeDocument != document) {
      n->nodeDocument = document;
      n->NoteWrite();
    }
    if (Element* element = AsElement(n)) {
      for (Attr* attribute : element->attributes) {
        if (AttrNode* attributeNode = attribute->node) {
          attributeNode->nodeDocument = document;
          attributeNode->NoteWrite();
        }
      }
    }
  }
}

}  // namespace

std::optional<DomError> EnsurePreInsertionValidity(Node* node, Node* parent, Node* child) { return Validate(node, parent, child, false); }

namespace {

bool g_moving = false;
uint64_t g_moveCount = 0;
uint64_t g_removals = 0;
TreeHooks g_hooks;

// "remove" of the standard: the observers of a subtree are left with the node, and (unless suppressed) told.
void RemoveImpl(Node* node, bool suppress) {
  Node* parent = node->parentNode;
  if (!parent) return;
  ++g_removals;
  Node* oldPrevious = node->previousSibling;
  Node* oldNext = node->nextSibling;
  const bool observed = HasMutationObservers();
  if (observed) RegisterTransientObservers(node, parent);
  if (HasLiveRanges()) RangesBeforeRemove(node, parent, static_cast<uint32_t>(node->IndexInParent()));
  if (HasNodeIterators()) NodeIteratorsBeforeRemove(node);
  Element* wasAssignedTo = node->AssignedSlot();
  const bool wasConnected = (HasCustomDefinitions() || g_hooks.afterRemove) && ShadowIncludingRoot(parent)->IsDocument();
  Unlink(node);
  if (g_nodeRemovedHook && !g_moving) g_nodeRemovedHook(node);
  if (wasConnected && !g_moving) {
    CustomAfterRemove(node, true);
    if (g_hooks.afterRemove) g_hooks.afterRemove(node, true);
  }
  if (HasShadowTrees()) ShadowAfterRemove(node, parent, wasAssignedTo);
  if (g_hooks.childrenChanged && !g_moving) g_hooks.childrenChanged(parent);
  if (observed && !suppress) QueueChildListRecord(parent, {}, {node}, oldPrevious, oldNext);
}

std::vector<Node*> NodesOf(Node* node) {
  std::vector<Node*> nodes;
  if (node->IsFragment()) {
    for (Node* n = node->firstChild; n; n = n->nextSibling) nodes.push_back(n);
  } else {
    nodes.push_back(node);
  }
  return nodes;
}

// "insert" of the standard.
void InsertImpl(Node* node, Node* parent, Node* child, bool suppress) {
  Document* document = DocumentOf(parent);
  const std::vector<Node*> nodes = NodesOf(node);
  if (nodes.empty()) return;
  // (The nodes of a fragment are taken out of it first and put in after: in between only this list holds them, and what the removal runs (a reaction of a custom element, a hook)
  // can let the collector go by: they are kept alive for the collector here.)
  qe::ValueList keep;
  if (node->IsFragment()) {
    for (Node* n : nodes) keep.Append(qe::FromObject(n));
  }
  Node* previous = child ? child->previousSibling : parent->lastChild;
  if (child && HasLiveRanges()) RangesBeforeInsert(parent, static_cast<uint32_t>(child->IndexInParent()), static_cast<uint32_t>(nodes.size()));
  if (node->IsFragment()) {
    for (Node* n : nodes) RemoveImpl(n, true);
  }
  for (Node* n : nodes) {
    // Adopting takes it out of where it was, which the observers there hear of.
    if (n->parentNode) RemoveImpl(n, false);
    if (n->nodeDocument != document) {
      Document* oldDocument = n->nodeDocument;
      SetDocumentOfTree(n, document);
      CustomAfterAdopt(n, oldDocument);
      if (g_adopted) g_adopted(n);
    }
    Link(n, parent, child);
    if (HasShadowTrees()) ShadowAfterInsert(n, parent);
    if (!g_moving) {
      CustomAfterInsert(n);
      if (g_hooks.afterInsert) g_hooks.afterInsert(n);
    }
  }
  if (g_hooks.childrenChanged && !g_moving) g_hooks.childrenChanged(parent);
  if (!suppress && HasMutationObservers()) QueueChildListRecord(parent, nodes, {}, previous, child);
}

}  // namespace

uint64_t RemovalCount() { return g_removals; }

void SetTreeHooks(const TreeHooks& hooks) { g_hooks = hooks; }

void NotifyChildrenParsed(Node* parent) {
  if (g_hooks.childrenChanged) g_hooks.childrenChanged(parent);
}

namespace {
// What attributes did, for style to tell which of the changes the elements under an element are told by (see Element::attrLog). Called just before the damage is noted, which gives
// the element the next number.
void RecordAttrChange(Element* element, const Attr& attribute, const std::string& oldValue, const std::string& newValue) {
  constexpr size_t kKept = 12;
  std::vector<Element::AttrChange>& log = element->MakeRare().attrLog;
  if (log.size() >= kKept) log.erase(log.begin());
  log.push_back({element->attrVersion + 1, attribute.namespaceUri.empty() ? attribute.localName : "\x01" + attribute.localName, oldValue, newValue});
}
}  // namespace

void NotifyParsedAttribute(Element* element, const std::string& name) {
  // (An element that is in no tree yet, which is how the parser has it while it gives it its attributes, has had no style made: nothing is going to ask what these did.)
  if (!element->parentNode) {
  } else if (const Attr* attribute = element->FindAttribute("", name)) RecordAttrChange(element, *attribute, "", attribute->value);
  else if (element->rare) element->rare->attrLog.clear();  // (not known which: the numbers that follow have no record, and are taken as any attribute)
  NoteDamage(element, kDamageAttributes);
  if (g_hooks.attributeChanged) g_hooks.attributeChanged(element, name);
}

void RemoveUnchecked(Node* node) { RemoveImpl(node, false); }

void Adopt(Node* node, Document* document) {
  RemoveImpl(node, false);
  if (node->nodeDocument != document) {
    Document* oldDocument = node->nodeDocument;
    SetDocumentOfTree(node, document);
    CustomAfterAdopt(node, oldDocument);
    if (g_adopted) g_adopted(node);
  }
}

void InsertUnchecked(Node* node, Node* parent, Node* child) { InsertImpl(node, parent, child, false); }

std::optional<DomError> PreInsert(Node* node, Node* parent, Node* child) {
  if (auto error = EnsurePreInsertionValidity(node, parent, child)) return error;
  Node* reference = child == node ? node->nextSibling : child;
  InsertImpl(node, parent, reference, false);
  return std::nullopt;
}

uint64_t MoveCount() { return g_moveCount; }

std::optional<DomError> MoveBefore(Node* node, Node* parent, Node* child) {
  // "move a node": what the node holds that a removal would lose (nothing a tree without a renderer has, so far)
  // stays, and so does the order of what is told to ranges and iterators: the node goes first, then it is put back.
  if (ShadowIncludingRoot(parent) != ShadowIncludingRoot(node)) return DomError{"HierarchyRequestError", "The new parent is not in the same tree as the node."};
  if (IsShadowIncludingInclusiveAncestor(node, parent)) return DomError{"HierarchyRequestError", "The new child element contains the parent."};
  if (child && child->parentNode != parent) return DomError{"NotFoundError", "The node before which the new node is to be inserted is not a child of this node."};
  if (!node->IsElement() && !node->IsCharacterData()) return DomError{"HierarchyRequestError", "Only elements and character data can be moved."};
  if (parent->IsDocument()) {
    if (node->nodeType == NodeType::Text || node->nodeType == NodeType::CdataSection) return DomError{"HierarchyRequestError", "Nodes of type 'Text' may not be inserted inside nodes of type '#document'."};
    if (node->IsElement()) {
      bool hasElement = false;
      for (Node* n = parent->firstChild; n; n = n->nextSibling) hasElement |= n->IsElement();
      bool doctypeFollows = false;
      for (Node* n = child; n; n = n->nextSibling) doctypeFollows |= n->nodeType == NodeType::DocumentType;
      if (hasElement || doctypeFollows) return DomError{"HierarchyRequestError", "Only one element on document allowed."};
    }
  } else if (!parent->IsElement() && !parent->IsFragment()) {
    return DomError{"HierarchyRequestError", "This node type does not support this method."};
  }
  Node* reference = child == node ? node->nextSibling : child;
  if (!node->parentNode) return DomError{"HierarchyRequestError", "The node has no parent to be moved from."};
  // What a move does not do is take the node out and put it in again, as far as custom elements can tell.
  g_moving = true;
  ++g_moveCount;
  RemoveImpl(node, false);
  InsertImpl(node, parent, reference, false);
  g_moving = false;
  NoteSheetOwnersChanged();  // (a sheet that is moved keeps its element and its place in the tree is another)
  CustomAfterMove(node);
  return std::nullopt;
}

std::optional<DomError> AppendChild(Node* parent, Node* node) { return PreInsert(node, parent, nullptr); }

std::optional<DomError> ReplaceChild(Node* parent, Node* node, Node* child) {
  if (!child) return DomError{"NotFoundError", "The child is not a child of this node"};
  if (auto error = Validate(node, parent, child, true)) return error;
  Node* reference = child->nextSibling;
  if (reference == node) reference = node->nextSibling;
  Node* previous = child->previousSibling;
  std::vector<Node*> removed;
  if (child->parentNode) {
    removed.push_back(child);
    RemoveImpl(child, true);
  }
  const std::vector<Node*> added = NodesOf(node);
  InsertImpl(node, parent, reference, true);
  if (HasMutationObservers()) QueueChildListRecord(parent, added, removed, previous, reference);
  return std::nullopt;
}

std::optional<DomError> RemoveChild(Node* parent, Node* child) {
  if (child->parentNode != parent) return DomError{"NotFoundError", "The node to be removed is not a child of this node"};
  RemoveImpl(child, false);
  return std::nullopt;
}

void ReplaceAll(Node* parent, Node* node) {
  std::vector<Node*> removed;
  for (Node* child = parent->firstChild; child; child = child->nextSibling) removed.push_back(child);
  const std::vector<Node*> added = node ? NodesOf(node) : std::vector<Node*>();
  for (Node* child : removed) RemoveImpl(child, true);
  if (node) InsertImpl(node, parent, nullptr, true);
  if (HasMutationObservers() && (!added.empty() || !removed.empty())) QueueChildListRecord(parent, added, removed, nullptr, nullptr);
}

void SetTextContent(Context& ctx, Node* node, std::string text) {
  ReplaceAll(node, text.empty() ? nullptr : NewText(ctx, DocumentOf(node), std::move(text)));
}

// ---- Character data, in the UTF-16 units the standard counts it in ----
// The data is kept as WTF-8: a lone surrogate is the three bytes its code point has, as the engine keeps it.

std::u16string ToUtf16(std::string_view text) {
  std::u16string out;
  for (size_t at = 0; at < text.size();) {
    const unsigned char lead = static_cast<unsigned char>(text[at]);
    uint32_t point;
    int length;
    if (lead < 0x80) { point = lead; length = 1; }
    else if (lead >= 0xF0) { point = lead & 0x07; length = 4; }
    else if (lead >= 0xE0) { point = lead & 0x0F; length = 3; }
    else { point = lead & 0x1F; length = 2; }
    for (int i = 1; i < length && at + i < text.size(); ++i) point = (point << 6) | (static_cast<unsigned char>(text[at + i]) & 0x3F);
    at += length;
    if (point >= 0x10000) {
      point -= 0x10000;
      out.push_back(static_cast<char16_t>(0xD800 + (point >> 10)));
      out.push_back(static_cast<char16_t>(0xDC00 + (point & 0x3FF)));
    } else {
      out.push_back(static_cast<char16_t>(point));
    }
  }
  return out;
}

std::string FromUtf16(std::u16string_view text) {
  std::string out;
  const auto append = [&out](uint32_t point) {
    if (point < 0x80) {
      out.push_back(static_cast<char>(point));
    } else if (point < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (point >> 6)));
      out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
    } else if (point < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (point >> 12)));
      out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (point >> 18)));
      out.push_back(static_cast<char>(0x80 | ((point >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
    }
  };
  for (size_t i = 0; i < text.size(); ++i) {
    const char16_t unit = text[i];
    if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
      append(0x10000 + ((unit - 0xD800) << 10) + (text[i + 1] - 0xDC00));
      ++i;
    } else {
      append(unit);
    }
  }
  return out;
}

uint32_t Utf16Length(std::string_view text) { return static_cast<uint32_t>(ToUtf16(text).size()); }

uint32_t NodeLength(const Node* node) {
  switch (node->nodeType) {
    case NodeType::DocumentType:
    case NodeType::Attribute:
      return 0;
    case NodeType::Text:
    case NodeType::CdataSection:
    case NodeType::ProcessingInstruction:
    case NodeType::Comment:
      return Utf16Length(static_cast<const CharacterData*>(node)->data);
    default:
      return static_cast<uint32_t>(node->ChildCount());
  }
}

namespace {
// The UTF-16 length of well-formed UTF-8 and, for two UTF-16 positions, the byte positions they are at; false for what is not well-formed or a position inside a pair of
// surrogates (those go the slow way, through UTF-16). No allocation: a page that builds a long text a piece at a time (appendData in a loop, a script's text) made the
// change of a text, which turned all of it into UTF-16 and back, quadratic: ten milliseconds a piece at two megabytes, and all of the time of a navigation that never finished.
bool ScanUtf8(std::string_view s, size_t unitA, size_t unitB, size_t& length16, size_t& byteA, size_t& byteB) {
  size_t units = 0, i = 0;
  bool haveA = false, haveB = false;
  const size_t n = s.size();
  while (i < n) {
    if (units == unitA) { byteA = i; haveA = true; }
    if (units == unitB) { byteB = i; haveB = true; }
    const unsigned char b = static_cast<unsigned char>(s[i]);
    size_t bytes, u;
    if (b < 0x80) { bytes = 1; u = 1; }
    else if ((b & 0xE0) == 0xC0) { bytes = 2; u = 1; }
    else if ((b & 0xF0) == 0xE0) { bytes = 3; u = 1; }
    else if ((b & 0xF8) == 0xF0) { bytes = 4; u = 2; }
    else return false;
    if (i + bytes > n) return false;
    for (size_t k = 1; k < bytes; ++k) if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
    if (u == 2 && ((unitA == units + 1) || (unitB == units + 1))) return false;  // (inside a pair)
    units += u;
    i += bytes;
  }
  if (units == unitA) { byteA = n; haveA = true; }
  if (units == unitB || unitB > units) { byteB = n; haveB = true; }
  length16 = units;
  return haveA && haveB;
}
}  // namespace

std::optional<DomError> ReplaceData(CharacterData* node, uint32_t offset, uint32_t count, std::string_view replacement) {
  {
    size_t length = 0, byteFrom = 0, byteTo = 0, insertedLength = 0, dummyA = 0, dummyB = 0;
    if (ScanUtf8(replacement, 0, 0, insertedLength, dummyA, dummyB) && ScanUtf8(node->data, offset, static_cast<size_t>(offset) + count, length, byteFrom, byteTo)) {
      if (offset > length) {
        return DomError{"IndexSizeError", "The offset " + std::to_string(offset) + " is larger than the node's length (" + std::to_string(length) + ")."};
      }
      if (count > length - offset) count = static_cast<uint32_t>(length - offset);
      if (HasMutationObservers()) QueueCharacterDataRecord(node, node->data);
      const bool wasEmpty = node->data.empty();
      node->KeepCommitted();
      node->data.replace(byteFrom, byteTo - byteFrom, replacement);
      NoteDamage(node, kDamageText);
      NoteTextChange(wasEmpty, node->data.empty());
      if (HasLiveRanges()) RangesReplaceData(node, offset, count, static_cast<uint32_t>(insertedLength));
      if (g_hooks.childrenChanged && node->parentNode) g_hooks.childrenChanged(node->parentNode);
      return std::nullopt;
    }
  }
  std::u16string units = ToUtf16(node->data);
  if (offset > units.size()) {
    return DomError{"IndexSizeError", "The offset " + std::to_string(offset) + " is larger than the node's length (" + std::to_string(units.size()) + ")."};
  }
  if (count > units.size() - offset) count = static_cast<uint32_t>(units.size() - offset);
  const std::u16string inserted = ToUtf16(replacement);
  if (HasMutationObservers()) QueueCharacterDataRecord(node, node->data);
  const bool wasEmpty = node->data.empty();
  units.replace(offset, count, inserted);
  node->KeepCommitted();
  node->data = FromUtf16(units);
  NoteDamage(node, kDamageText);
  NoteTextChange(wasEmpty, node->data.empty());  // (the lines of text it is in are not what they were)
  if (HasLiveRanges()) RangesReplaceData(node, offset, count, static_cast<uint32_t>(inserted.size()));
  if (g_hooks.childrenChanged && node->parentNode) g_hooks.childrenChanged(node->parentNode);
  return std::nullopt;
}

void SetCharacterData(CharacterData* node, std::string data) {
  if (HasLiveRanges()) {
    ReplaceData(node, 0, Utf16Length(node->data), data);
    return;
  }
  if (HasMutationObservers()) QueueCharacterDataRecord(node, node->data);
  const bool wasEmpty = node->data.empty();
  node->KeepCommitted();
  node->data = std::move(data);
  NoteDamage(node, kDamageText);
  NoteTextChange(wasEmpty, node->data.empty());
  if (g_hooks.childrenChanged && node->parentNode) g_hooks.childrenChanged(node->parentNode);
}

void AppendCharacterData(CharacterData* node, std::string_view data, bool fromParser) {
  // (Text added at the end moves no boundary of a live range: the ones at the end stay there. It went through ReplaceData when there were ranges, with all the text turned into UTF-16 for each piece the parser added.)
  if (HasMutationObservers()) QueueCharacterDataRecord(node, node->data, fromParser);
  const bool wasEmpty = node->data.empty();
  node->KeepCommitted();
  node->data += data;
  NoteDamage(node, kDamageText);
  NoteTextChange(wasEmpty, node->data.empty());
}

// An attribute that nothing of style reads (a data-* or aria-* that no selector and no attr() looks at): changing it tells style and layout nothing, which would otherwise
// make again the style of every element above it and build again their boxes. What they keep of its element is still brought up to date at the commit.
static bool AttributeIsInert(const Attr& attribute) {
  return attribute.namespaceUri.empty() && css::WatchedAttributes::IsUnwatchedCustom(attribute.localName);
}

void SetAttrValue(Attr* attribute, std::string value) {
  NoteAttributeName(attribute, attribute->ownerElement);
  Element* owner = attribute->ownerElement;
  if (owner && HasMutationObservers()) QueueAttributeRecord(owner, attribute->localName, attribute->namespaceUri, attribute->value);
  const std::string old = attribute->value;
  attribute->KeepCommitted();
  attribute->value = std::move(value);
  const bool same = old == attribute->value;  // (what is written again as it was is no change for style and layout)
  const bool inert = owner && AttributeIsInert(*attribute);
  if (!same && !inert) NoteTreeChangeAt(owner);
  if (owner && HasShadowTrees()) ShadowAttributeChanged(owner, attribute->localName, attribute->namespaceUri, old, attribute->value);
  if (owner) {
    CustomAttributeChanged(owner, attribute->localName, attribute->namespaceUri, old, attribute->value);
    if (!same && inert) {
      MarkPending(owner, kPendingAttributes);
    } else if (!same) {
      RecordAttrChange(owner, *attribute, old, attribute->value);
      NoteDamage(owner, kDamageAttributes);
    }
    if (g_hooks.attributeChanged) g_hooks.attributeChanged(owner, attribute->localName);
  }
}

void AppendAttr(Element* element, Attr* attribute) {
  NoteAttributeName(attribute, element);
  attribute->ownerElement = element;
  if (AttrNode* node = attribute->node) {
    node->nodeDocument = element->nodeDocument;
    node->NoteWrite();
  }
  element->KeepCommittedAttributes();
  element->attributes.push_back(attribute);
  element->NoteWrite();
  const bool inert = AttributeIsInert(*attribute);
  if (!inert) NoteTreeChangeAt(element);
  if (HasMutationObservers()) QueueAttributeRecord(element, attribute->localName, attribute->namespaceUri, std::nullopt);
  if (HasShadowTrees()) ShadowAttributeChanged(element, attribute->localName, attribute->namespaceUri, std::nullopt, attribute->value);
  CustomAttributeChanged(element, attribute->localName, attribute->namespaceUri, std::nullopt, attribute->value);
  if (inert) {
    MarkPending(element, kPendingAttributes);
  } else {
    RecordAttrChange(element, *attribute, "", attribute->value);
    NoteDamage(element, kDamageAttributes);
  }
  if (g_hooks.attributeChanged) g_hooks.attributeChanged(element, attribute->localName);
}

// ---- Clone, equality, position ----

Node* CloneNode(Context& ctx, Node* node, bool deep, Document* into) {
  Node* copy = nullptr;
  Document* document = into ? into : DocumentOf(node);
  switch (node->nodeType) {
    case NodeType::Document: {
      Document* original = static_cast<Document*>(node);
      Document* clone = NewDocument(ctx, original->isHtml, original->isXmlDocument);
      clone->url = original->url;
      clone->contentType = original->contentType;
      clone->characterSet = original->characterSet;
      clone->mode = original->mode;
      copy = clone;
      document = clone;
      break;
    }
    case NodeType::Element: {
      Element* original = static_cast<Element*>(node);
      Element* clone = CreateElement(ctx, document, original->localName, original->namespaceUri, original->prefix, original->IsValue(), false);
      for (Attr* attribute : original->attributes) {
        Attr* attributeCopy = NewAttr(ctx, document, attribute->namespaceUri, attribute->prefix, attribute->localName, attribute->value);
        attributeCopy->ownerElement = clone;
        clone->attributes.push_back(attributeCopy);
        MarkPending(clone, kPendingAttributes);
      }
      clone->MakeX().scriptStarted = original->X().scriptStarted;
      clone->NoteWrite();
      if (original->Shadow() && original->Shadow()->clonable) {
        ShadowRoot* shadow = nullptr;
        const ShadowRoot* source = original->Shadow();
        if (!AttachShadow(ctx, clone, source->mode, source->slotAssignment, source->delegatesFocus, source->clonable, source->serializable, shadow) && shadow) {
          shadow->declarative = source->declarative;
          for (Node* child = source->firstChild; child; child = child->nextSibling) InsertUnchecked(CloneNode(ctx, child, true), shadow, nullptr);
        }
      }
      if (deep && original->X().templateContents && clone->X().templateContents) {
        for (Node* child = original->X().templateContents->firstChild; child; child = child->nextSibling) {
          InsertUnchecked(CloneNode(ctx, child, true), clone->X().templateContents, nullptr);
        }
      }
      copy = clone;
      break;
    }
    case NodeType::Text:
      copy = NewText(ctx, document, static_cast<CharacterData*>(node)->data);
      break;
    case NodeType::CdataSection:
      copy = NewCdataSection(ctx, document, static_cast<CharacterData*>(node)->data);
      break;
    case NodeType::Comment:
      copy = NewComment(ctx, document, static_cast<CharacterData*>(node)->data);
      break;
    case NodeType::ProcessingInstruction: {
      CharacterData* original = static_cast<CharacterData*>(node);
      copy = NewProcessingInstruction(ctx, document, original->target, original->data);
      break;
    }
    case NodeType::DocumentType: {
      DocumentType* original = static_cast<DocumentType*>(node);
      copy = NewDocumentType(ctx, document, original->name, original->publicId, original->systemId);
      break;
    }
    case NodeType::DocumentFragment:
      copy = NewDocumentFragment(ctx, document);
      break;
    case NodeType::Attribute: {
      const Attr* original = static_cast<AttrNode*>(node)->attr;
      copy = NewAttrNode(ctx, document, original->namespaceUri, original->prefix, original->localName, original->value);
      break;
    }
  }
  if (deep) {
    for (Node* child = node->firstChild; child; child = child->nextSibling) {
      InsertUnchecked(CloneNode(ctx, child, true, into), copy, nullptr);
    }
  }
  return copy;
}

bool IsEqualNode(const Node* a, const Node* b) {
  if (a->nodeType != b->nodeType) return false;
  switch (a->nodeType) {
    case NodeType::DocumentType: {
      const auto* x = static_cast<const DocumentType*>(a);
      const auto* y = static_cast<const DocumentType*>(b);
      if (x->name != y->name || x->publicId != y->publicId || x->systemId != y->systemId) return false;
      break;
    }
    case NodeType::Element: {
      const auto* x = static_cast<const Element*>(a);
      const auto* y = static_cast<const Element*>(b);
      if (x->namespaceUri != y->namespaceUri || x->prefix != y->prefix || x->localName != y->localName || x->attributes.size() != y->attributes.size()) return false;
      for (const Attr* attribute : x->attributes) {
        const Attr* other = y->FindAttribute(attribute->namespaceUri, attribute->localName);
        if (!other || other->value != attribute->value) return false;
      }
      break;
    }
    case NodeType::Attribute: {
      const Attr* x = static_cast<const AttrNode*>(a)->attr;
      const Attr* y = static_cast<const AttrNode*>(b)->attr;
      if (x->namespaceUri != y->namespaceUri || x->localName != y->localName || x->value != y->value) return false;
      break;
    }
    case NodeType::ProcessingInstruction:
      if (static_cast<const CharacterData*>(a)->target != static_cast<const CharacterData*>(b)->target) return false;
      [[fallthrough]];
    case NodeType::Text:
    case NodeType::CdataSection:
    case NodeType::Comment:
      if (static_cast<const CharacterData*>(a)->data != static_cast<const CharacterData*>(b)->data) return false;
      break;
    default:
      break;
  }
  const Node* x = a->firstChild;
  const Node* y = b->firstChild;
  for (; x && y; x = x->nextSibling, y = y->nextSibling) {
    if (!IsEqualNode(x, y)) return false;
  }
  return !x && !y;
}

namespace {

// Where two nodes are against each other, found in one walk up from each (no list of ancestors is made): the depth of each, which tells whether they are in one tree
// and whether one holds the other, and then the two children of the node where their paths meet, which are siblings. The siblings are looked through from the one
// toward both ends at once, so that what it costs is how far apart they are and not how many children their parent has (a list of comments has hundreds).
enum class Order { Same, Disconnected, AContainsB, BContainsA, ABefore, BBefore };
Order OrderOf(const Node* a, const Node* b) {
  if (a == b) return Order::Same;
  size_t depthA = 0, depthB = 0;
  const Node* rootA = a;
  const Node* rootB = b;
  while (const Node* up = ParentOf(rootA)) {
    rootA = up;
    ++depthA;
  }
  while (const Node* up = ParentOf(rootB)) {
    rootB = up;
    ++depthB;
  }
  if (rootA != rootB) return Order::Disconnected;
  const Node* x = a;
  const Node* y = b;
  for (; depthA > depthB; --depthA) x = ParentOf(x);
  for (; depthB > depthA; --depthB) y = ParentOf(y);
  if (x == b) return Order::BContainsA;
  if (y == a) return Order::AContainsB;
  while (ParentOf(x) != ParentOf(y)) {
    x = ParentOf(x);
    y = ParentOf(y);
  }
  for (const Node *forward = NextSiblingOf(x), *backward = PreviousSiblingOf(x); forward || backward;) {
    if (forward) {
      if (forward == y) return Order::ABefore;
      forward = NextSiblingOf(forward);
    }
    if (backward) {
      if (backward == y) return Order::BBefore;
      backward = PreviousSiblingOf(backward);
    }
  }
  return Order::BBefore;  // (not reached in a well-formed tree)
}

}  // namespace

bool TreeOrderLess(const Node* a, const Node* b) {
  switch (OrderOf(a, b)) {
    case Order::Same:
    case Order::BContainsA:
    case Order::BBefore:
      return false;
    case Order::AContainsB:
    case Order::ABefore:
      return true;
    case Order::Disconnected:
      return std::less<const Node*>()(a, b);
  }
  return false;
}

void SortInTreeOrder(const Node* root, const std::vector<std::vector<Element*>*>& lists) {
  static const bool comparing = std::getenv("SOLAR_TREE_ORDER_COMPARE") != nullptr;
  size_t work = 0, total = 0;
  for (const std::vector<Element*>* list : lists) {
    const size_t n = list->size();
    if (n < 2) continue;
    total += n;
    size_t log = 1;
    while ((size_t(1) << log) < n) ++log;
    work += n * log;
  }
  if (!total) return;
  const auto byComparing = [&] {
    for (std::vector<Element*>* list : lists) {
      if (list->size() > 1) std::sort(list->begin(), list->end(), TreeOrderLess);
    }
  };
  // (A comparison walks up from both nodes and along their siblings, a few hundred steps on a deep page; the walk of the tree is a step for each node.)
  if (comparing || !root || InCommittedView() || work * 64 < LiveNodes()) return byComparing();
  std::unordered_map<const Node*, uint32_t> number;
  number.reserve(total);
  for (const std::vector<Element*>* list : lists) {
    if (list->size() > 1) {
      for (const Element* element : *list) number.emplace(element, UINT32_MAX);
    }
  }
  uint32_t next = 0;
  size_t found = 0;
  for (const Node* n = root; n && found < number.size(); n = const_cast<Node*>(n)->NextInTree(root)) {
    if (!n->IsElement()) continue;
    const auto at = number.find(n);
    if (at != number.end() && at->second == UINT32_MAX) {
      at->second = next++;
      ++found;
    }
  }
  if (found < number.size()) return byComparing();
  for (std::vector<Element*>* list : lists) {
    if (list->size() > 1) std::sort(list->begin(), list->end(), [&](const Element* a, const Element* b) { return number.at(a) < number.at(b); });
  }
}

uint16_t CompareDocumentPosition(Node* thisNode, Node* other) {
  if (thisNode == other) return 0;
  Node* node1 = other;
  Node* node2 = thisNode;
  Attr* attr1 = nullptr;
  Attr* attr2 = nullptr;
  if (node1->nodeType == NodeType::Attribute) {
    attr1 = static_cast<AttrNode*>(node1)->attr;
    node1 = attr1->ownerElement;
  }
  if (node2->nodeType == NodeType::Attribute) {
    attr2 = static_cast<AttrNode*>(node2)->attr;
    node2 = attr2->ownerElement;
    if (attr1 && node1 && node1 == node2) {
      for (const Attr* attribute : static_cast<Element*>(node2)->attributes) {
        if (attribute == attr1) return kImplementationSpecific | kPreceding;
        if (attribute == attr2) return kImplementationSpecific | kFollowing;
      }
    }
  }
  const Order order = node1 && node2 ? OrderOf(node1, node2) : Order::Disconnected;
  if (order == Order::Disconnected) {
    return kDisconnected | kImplementationSpecific | (std::less<const Node*>()(node1, node2) ? kPreceding : kFollowing);
  }
  if ((order == Order::AContainsB && !attr1) || (order == Order::Same && attr2)) return kContains | kPreceding;
  if ((order == Order::BContainsA && !attr2) || (order == Order::Same && attr1)) return kContainedBy | kFollowing;
  // (An attribute's element, or one that holds it, comes before it.)
  return order == Order::ABefore || order == Order::AContainsB || order == Order::Same ? kPreceding : kFollowing;
}

// ---- Attributes ----

Attr* Element::FindAttribute(std::string_view name) const {
  for (Attr* attribute : AttributesInView()) {
    if (attribute->prefix.empty() ? attribute->localName == name : (attribute->prefix.size() + 1 + attribute->localName.size() == name.size() && name.starts_with(attribute->prefix) &&
                                                                     name[attribute->prefix.size()] == ':' && name.substr(attribute->prefix.size() + 1) == attribute->localName)) {
      return attribute;
    }
  }
  return nullptr;
}

Attr* Element::FindAttributeNamed(const Name& ns, const Name& local) const {
  for (Attr* attribute : AttributesInView()) {
    if (attribute->localName == local && attribute->namespaceUri == ns) return attribute;
  }
  return nullptr;
}

Attr* Element::FindAttribute(std::string_view ns, std::string_view local) const {
  for (Attr* attribute : AttributesInView()) {
    if (attribute->namespaceUri == ns && attribute->localName == local) return attribute;
  }
  return nullptr;
}

namespace {

std::string LowerAscii(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 0x20);
  }
  return out;
}

// Whether the name is lowered: an element of the HTML namespace in an HTML document.
std::string AttributeNameFor(const Element* element, std::string_view name) {
  const Document* document = element->nodeDocument;
  return element->IsHtml() && document && document->isHtml ? LowerAscii(name) : std::string(name);
}

// Code points of UTF-8, which the data of the tree always is.
uint32_t DecodeOne(std::string_view text, size_t& at) {
  const unsigned char lead = static_cast<unsigned char>(text[at]);
  if (lead < 0x80) return text[at++];
  const int length = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
  uint32_t point = lead & (0x3F >> (length - 1));
  for (int i = 1; i < length && at + i < text.size(); ++i) point = (point << 6) | (static_cast<unsigned char>(text[at + i]) & 0x3F);
  at += length;
  return point;
}

bool IsNameStart(uint32_t c) {
  return c == ':' || (c >= 'A' && c <= 'Z') || c == '_' || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c <= 0xD6) || (c >= 0xD8 && c <= 0xF6) || (c >= 0xF8 && c <= 0x2FF) ||
         (c >= 0x370 && c <= 0x37D) || (c >= 0x37F && c <= 0x1FFF) || (c >= 0x200C && c <= 0x200D) || (c >= 0x2070 && c <= 0x218F) || (c >= 0x2C00 && c <= 0x2FEF) ||
         (c >= 0x3001 && c <= 0xD7FF) || (c >= 0xF900 && c <= 0xFDCF) || (c >= 0xFDF0 && c <= 0xFFFD) || (c >= 0x10000 && c <= 0xEFFFF);
}

bool IsNameChar(uint32_t c) { return IsNameStart(c) || c == '-' || c == '.' || (c >= '0' && c <= '9') || c == 0xB7 || (c >= 0x300 && c <= 0x36F) || (c >= 0x203F && c <= 0x2040); }

}  // namespace

std::optional<std::string> GetAttribute(const Element* element, std::string_view name) {
  const Attr* attribute = element->FindAttribute(AttributeNameFor(element, name));
  if (!attribute) return std::nullopt;
  return attribute->value;
}

bool IsXmlName(std::string_view name) {
  if (name.empty()) return false;
  size_t at = 0;
  if (!IsNameStart(DecodeOne(name, at))) return false;
  while (at < name.size()) {
    if (!IsNameChar(DecodeOne(name, at))) return false;
  }
  return true;
}

bool IsNcName(std::string_view name) { return IsXmlName(name) && name.find(':') == std::string_view::npos; }

namespace {
bool PlainNameChar(uint32_t c) { return !(c == 0 || c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == '/' || c == '>'); }
}  // namespace

// The name of an attribute: anything but what ends one in the HTML syntax.
bool IsValidAttributeName(std::string_view name) {
  if (name.empty()) return false;
  size_t at = 0;
  while (at < name.size()) {
    const uint32_t c = DecodeOne(name, at);
    if (!PlainNameChar(c) || c == '=') return false;
  }
  return true;
}

// A name the tree takes (createElement, setAttribute...): it starts as a name does, or with any character beyond ASCII, and has none of what ends a name in the HTML syntax.
bool IsValidName(std::string_view name) {
  if (name.empty()) return false;
  size_t at = 0;
  const uint32_t first = DecodeOne(name, at);
  if (!(first == ':' || first == '_' || (first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z') || first >= 0x80)) return false;
  while (at < name.size()) {
    if (!PlainNameChar(DecodeOne(name, at))) return false;
  }
  return true;
}

std::optional<DomError> ValidateQualifiedName(std::string_view qualifiedName) {
  const DomError invalid{"InvalidCharacterError", "The string contains invalid characters"};
  for (const char c : qualifiedName) {
    if (c == 0 || c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == '>') return invalid;
  }
  return std::nullopt;
}

std::optional<DomError> ValidateAndExtract(std::string_view ns, std::string_view qualifiedName, QualifiedParts& out) {
  const DomError invalid{"InvalidCharacterError", "The string contains invalid characters"};
  const size_t colon = qualifiedName.find(':');
  if (colon == std::string_view::npos) {
    if (!IsValidName(qualifiedName)) return invalid;
    out.prefix.clear();
    out.localName = qualifiedName;
  } else {
    // A prefix (of anything but what ends a name) and a name.
    const std::string_view prefix = qualifiedName.substr(0, colon);
    if (prefix.empty() || !IsValidName(qualifiedName.substr(colon + 1))) return invalid;
    size_t at = 0;
    while (at < prefix.size()) {
      if (!PlainNameChar(DecodeOne(prefix, at))) return invalid;
    }
    out.prefix = prefix;
    out.localName = qualifiedName.substr(colon + 1);
  }
  out.namespaceUri = ns;
  if (!out.prefix.empty() && ns.empty()) return DomError{"NamespaceError", "A prefix needs a namespace"};
  if (out.prefix == "xml" && ns != kXmlNamespace) return DomError{"NamespaceError", "The xml prefix needs the XML namespace"};
  if ((qualifiedName == "xmlns" || out.prefix == "xmlns") && ns != kXmlnsNamespace) return DomError{"NamespaceError", "The xmlns name needs the XMLNS namespace"};
  if (ns == kXmlnsNamespace && qualifiedName != "xmlns" && out.prefix != "xmlns") return DomError{"NamespaceError", "The XMLNS namespace is for xmlns names"};
  return std::nullopt;
}

std::optional<DomError> SetAttribute(Context& ctx, Element* element, std::string_view name, std::string value) {
  if (!IsValidAttributeName(name)) return DomError{"InvalidCharacterError", "The string contains invalid characters"};

  const std::string lowered = AttributeNameFor(element, name);
  if (Attr* existing = element->FindAttribute(lowered)) {
    SetAttrValue(existing, std::move(value));
    return std::nullopt;
  }
  AppendAttr(element, NewAttr(ctx, element->nodeDocument, "", "", lowered, std::move(value)));
  return std::nullopt;
}

std::optional<DomError> SetAttributeNode(Context& ctx, Element* element, AttrNode* attributeNode, AttrNode*& replaced) {
  replaced = nullptr;
  Attr* attribute = attributeNode->attr;
  if (attribute->ownerElement && attribute->ownerElement != element) return DomError{"InUseAttributeError", "The attribute is in use by another element"};
  NoteAttributeName(attribute, element);
  Attr* old = element->FindAttribute(attribute->namespaceUri, attribute->localName);
  if (old == attribute) {
    replaced = attributeNode;
    return std::nullopt;
  }
  // (The node's own attribute goes to the element.)
  attributeNode->own.release();
  if (old) {
    AttrNode* oldNode = NodeOfAttr(ctx, old);
    if (HasMutationObservers()) QueueAttributeRecord(element, old->localName, old->namespaceUri, old->value);
    *std::find(element->attributes.begin(), element->attributes.end(), old) = attribute;
    attribute->ownerElement = element;
    attributeNode->nodeDocument = element->nodeDocument;
    attributeNode->NoteWrite();
    element->NoteWrite();
    NoteTreeChangeAt(element);
    const std::string oldValue = old->value;
    LetGoOfAttr(element, old);
    if (HasMutationObservers()) QueueAttributeRecord(element, attribute->localName, attribute->namespaceUri, oldValue);
    if (HasShadowTrees()) ShadowAttributeChanged(element, attribute->localName, attribute->namespaceUri, oldValue, attribute->value);
    CustomAttributeChanged(element, attribute->localName, attribute->namespaceUri, oldValue, attribute->value);
    RecordAttrChange(element, *attribute, oldValue, attribute->value);
    NoteDamage(element, kDamageAttributes);
    if (g_hooks.attributeChanged) g_hooks.attributeChanged(element, attribute->localName);
    replaced = oldNode;
  } else {
    AppendAttr(element, attribute);
  }
  return std::nullopt;
}

void RemoveAttributeNode(Element* element, Attr* attribute) {
  NoteAttributeName(attribute, element);
  if (HasMutationObservers()) QueueAttributeRecord(element, attribute->localName, attribute->namespaceUri, attribute->value);
  element->KeepCommittedAttributes();
  element->attributes.erase(std::find(element->attributes.begin(), element->attributes.end(), attribute));
  element->NoteWrite();
  const bool inert = AttributeIsInert(*attribute);
  if (!inert) NoteTreeChangeAt(element);
  if (HasShadowTrees()) ShadowAttributeChanged(element, attribute->localName, attribute->namespaceUri, attribute->value, std::nullopt);
  CustomAttributeChanged(element, attribute->localName, attribute->namespaceUri, attribute->value, std::nullopt);
  if (inert) {
    MarkPending(element, kPendingAttributes);
  } else {
    RecordAttrChange(element, *attribute, attribute->value, "");
    NoteDamage(element, kDamageAttributes);
  }
  const Name localName = attribute->localName;
  LetGoOfAttr(element, attribute);
  if (g_hooks.attributeChanged) g_hooks.attributeChanged(element, localName);
}

bool RemoveAttribute(Element* element, std::string_view name) {
  Attr* attribute = element->FindAttribute(AttributeNameFor(element, name));
  if (!attribute) return false;
  RemoveAttributeNode(element, attribute);
  return true;
}

}  // namespace solar::dom
