/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/style/Collect.h"

#include <algorithm>
#include <string>
#include <unordered_map>

#include "solar/css/Cssom.h"
#include "solar/css/Presentational.h"
#include "solar/css/Values.h"
#include "solar/dom/Node.h"

namespace solar::style {

namespace {

dom::Node* TreeOf(const dom::Element* element) {
  dom::Node* node = const_cast<dom::Element*>(element);
  while (dom::ParentOf(node)) node = dom::ParentOf(node);
  return node;
}

const dom::Element* HostOf(const dom::Node* tree) {
  if (!tree->IsFragment() || !static_cast<const dom::DocumentFragment*>(tree)->isShadowRoot) return nullptr;
  return static_cast<const dom::DocumentFragment*>(tree)->host;
}

std::vector<std::string> Words(std::string_view text) {
  std::vector<std::string> out;
  std::string word;
  for (const char c : text) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
      if (!word.empty()) out.push_back(std::move(word));
      word.clear();
    } else {
      word += c;
    }
  }
  if (!word.empty()) out.push_back(std::move(word));
  return out;
}

// The part names that go on to the tree around `host`: what exportparts="inner: outer, ..." says of those it has inside.
std::vector<std::string> Exported(const dom::Element* host, const std::vector<std::string>& names) {
  std::vector<std::string> out;
  const dom::Attr* attribute = host->FindAttribute("exportparts");
  if (!attribute) return out;
  const std::string value = attribute->Value();
  for (size_t start = 0; start <= value.size();) {
    const size_t comma = std::min(value.find(',', start), value.size());
    const std::string piece = value.substr(start, comma - start);
    const size_t colon = piece.find(':');
    const std::vector<std::string> inner = Words(colon == std::string::npos ? piece : piece.substr(0, colon));
    const std::vector<std::string> outer = Words(colon == std::string::npos ? piece : piece.substr(colon + 1));
    if (!inner.empty() && !outer.empty() && std::find(names.begin(), names.end(), inner[0]) != names.end()) out.push_back(outer[0]);
    start = comma + 1;
  }
  return out;
}

}  // namespace

void MatchTrees(const dom::Element* element, const css::MatchContext& context, const TreeRules& rules, const std::function<bool(const css::CssRule&)>& container, std::vector<MatchedRule>& out,
                const AncestorFilter* above, bool starting, RuleSet::Notes* notes) {
  dom::Node* const tree = TreeOf(element);
  css::MatchContext own = context;
  own.host = HostOf(tree);
  if (const RuleSet* set = rules(tree, false)) set->Match(element, own, container, out, above, starting, notes);
  if (context.pseudoElement) return;
  if (dom::Node* shadow = element->ShadowRootInView()) {
    css::MatchContext host = context;
    host.host = element;
    if (const RuleSet* set = rules(shadow, true)) set->Match(element, host, container, out, nullptr, starting);
  }
  for (const dom::Element* slot = dom::AssignedSlotOf(element); slot; slot = dom::AssignedSlotOf(slot)) {
    dom::Node* const slotTree = TreeOf(slot);
    if (!HostOf(slotTree)) break;
    css::MatchContext inSlot = context;
    inSlot.host = HostOf(slotTree);
    const size_t first = out.size();
    if (const RuleSet* set = rules(slotTree, false)) set->MatchSlotted(element, slot, inSlot, container, out);
    for (size_t i = first; i < out.size(); ++i) out[i].context = -1;
  }
  const dom::Element* host = HostOf(tree);
  const dom::Attr* part = host ? element->FindAttribute("part") : nullptr;
  if (!part) return;
  std::vector<std::string> names = Words(part->Value());
  for (int distance = 1; host && !names.empty(); ++distance) {
    dom::Node* const outer = TreeOf(host);
    if (outer->IsDocument() || outer->IsFragment()) {
      css::MatchContext around = context;
      around.host = HostOf(outer);
      if (const RuleSet* set = rules(outer, false)) set->MatchPart(host, names, around, distance, container, out);
    }
    if (!HostOf(outer)) break;
    names = Exported(host, names);
    host = HostOf(outer);
  }
}

std::shared_ptr<const Block> StyleAttribute(const dom::Element* element) {
  const dom::Attr* attribute = element->FindAttribute("", "style");
  if (!attribute) return nullptr;
  static std::unordered_map<std::string, std::shared_ptr<const Block>> kept;
  const std::string base = element->nodeDocument ? dom::DocumentBaseUri(element->nodeDocument) : "";
  const std::string key = base + '\x01' + attribute->Value();
  const auto found = kept.find(key);
  if (found != kept.end()) return found->second;
  if (kept.size() > 20000) kept.clear();
  css::SetValueBaseUrl(base);
  std::shared_ptr<const Block> block = Compile(css::ParseDeclarationList(attribute->Value()));
  css::SetValueBaseUrl("");
  kept.emplace(key, block);
  return block;
}

std::shared_ptr<const Block> Hints(const dom::Element* element) {
  const std::vector<css::DeclarationEntry> entries = css::PresentationalHints(element);
  return entries.empty() ? nullptr : Compile(entries);
}

}  // namespace solar::style
