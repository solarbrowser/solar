/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/dom/Damage.h"

namespace solar::dom {

void DamageTracker::Note(Node* node, uint8_t flags) {
  if (!enabled_ || !node) return;
  ++noted_;
  const auto found = index_.find(node);
  if (found != index_.end()) {
    pending_[found->second].flags |= flags;
    return;
  }
  index_.emplace(node, pending_.size());
  pending_.push_back({node, flags});
}

void DamageTracker::ForgetSubtree(Node* node) {
  if (!enabled_ || !node || (pending_.empty() && committed_.empty())) return;
  const auto inside = [node](Node* n) {
    for (; n; n = n->parentNode) {
      if (n == node) return true;
    }
    return false;
  };
  // (The node is already unlinked from its parent when this is called, so the walk up ends at it.)
  std::vector<DamageEntry> kept;
  kept.reserve(pending_.size());
  for (const DamageEntry& entry : pending_) {
    if (!inside(entry.node)) kept.push_back(entry);
  }
  if (kept.size() != pending_.size()) {
    pending_ = std::move(kept);
    index_.clear();
    for (size_t i = 0; i < pending_.size(); ++i) index_.emplace(pending_[i].node, i);
  }
  // The committed set belongs to the work in hand, which skips what is not in the tree any more.
  std::erase_if(committed_, [&](const DamageEntry& entry) { return inside(entry.node); });
}

bool DamageTracker::Commit(Document* document) {
  if (!committed_.empty()) return true;
  if (pending_.empty()) return false;
  committed_.reserve(pending_.size());
  for (const DamageEntry& entry : pending_) {
    Node* root = entry.node;
    while (root->parentNode) root = root->parentNode;
    if (root == document || entry.node == document) committed_.push_back(entry);
  }
  pending_.clear();
  index_.clear();
  return !committed_.empty();
}

DamageTracker* DamageOf(Node* node) {
  if (!node) return nullptr;
  Document* document = node->IsDocument() ? static_cast<Document*>(node) : node->nodeDocument;
  if (!document || !document->damage || !document->damage->Enabled()) return nullptr;
  return document->damage.get();
}

namespace {
// The form control whose looks a change to the node may change: the control itself, the select an option or a group is in, the textarea or option a text is in.
Element* ControlOfChange(Node* node) {
  if (!node) return nullptr;
  if (node->IsText() && node->parentNode) node = node->parentNode;
  if (!node->IsElement()) return nullptr;
  Element* element = static_cast<Element*>(node);
  if (!element->IsHtml()) return nullptr;
  const std::string& name = element->localName;
  if (name == "input" || name == "select" || name == "textarea" || name == "button") return element;
  if (name == "option" || name == "optgroup") {
    for (Node* up = element->parentNode; up; up = up->parentNode) {
      if (up->IsElement() && static_cast<Element*>(up)->IsHtml("select")) return static_cast<Element*>(up);
      if (!up->IsElement() || !static_cast<Element*>(up)->IsHtml("optgroup")) return nullptr;
    }
  }
  return nullptr;
}
}  // namespace

void (*g_changeHook)(Node*, uint8_t) = nullptr;
void (*g_insertHook)(Node*) = nullptr;
void (*g_frameDocumentHook)(Element*) = nullptr;
void (*g_commitHook)(bool viewChanged) = nullptr;
bool g_appending = false;

void NoteFlatTreeChange(Node* node) {
  // Up through the host of a shadow tree too, whose box holds what is in its shadow tree (what a selector can see of the tree stops there: :has() does not look
  // into a shadow tree).
  bool crossed = false;
  for (Node* n = node; n;) {
    if (n->IsElement()) {
      ++static_cast<Element*>(n)->subtreeVersion;
      if (!crossed) ++static_cast<Element*>(n)->subtreeSelectorVersion;
      MarkPending(n, kPendingVersions);
    }
    if (!n->parentNode && n->IsFragment() && static_cast<DocumentFragment*>(n)->isShadowRoot) {
      if (Element* host = static_cast<DocumentFragment*>(n)->host) {
        crossed = true;
        n = host;
        continue;
      }
    }
    n = n->parentNode;
  }
}

void NoteDamage(Node* node, uint8_t flags) {
  if (flags & (kDamageAttributes | kDamageChildren | kDamageText)) {
    if (Element* control = ControlOfChange(node)) MarkControlDirty(control);
  }
  // What style and layout read of the node is taken over at the next commit.
  if (node) {
    if (flags & kDamageAttributes) MarkPending(node, kPendingAttributes);
    if (flags & kDamageText) MarkPending(node, kPendingText);
  }
  // What is kept of the style of an element is kept while these are the same (see Element::layoutStamp).
  if (node && node->IsElement()) {
    Element* element = static_cast<Element*>(node);
    if (flags & kDamageAttributes) {
      ++element->attrVersion;
      if (element->parentNode && element->parentNode->IsElement()) {
        ++static_cast<Element*>(element->parentNode)->childAttrVersion;
        MarkPending(element->parentNode, kPendingVersions);
      }
    }
    if (flags & kDamageState) ++element->stateVersion;
    if (flags & kDamageChildren) ++element->childrenVersion;
  } else if (node && (flags & kDamageText) && node->parentNode && node->parentNode->IsElement()) {
    ++static_cast<Element*>(node->parentNode)->childrenVersion;
    MarkPending(node->parentNode, kPendingVersions);
  }
  // The boxes of everything above are no good as they were either.
  NoteFlatTreeChange(node);
  if (DamageTracker* tracker = DamageOf(node)) tracker->Note(node, flags);
  if (g_changeHook && node) g_changeHook(node, flags);
}

void ForgetDamage(Node* node) {
  if (DamageTracker* tracker = DamageOf(node)) tracker->ForgetSubtree(node);
}

DamageTracker& EnableDamage(Document* document) {
  if (!document->damage) document->damage = std::make_shared<DamageTracker>();
  document->damage->Enable();
  return *document->damage;
}

}  // namespace solar::dom
