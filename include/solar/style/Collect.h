/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "solar/style/Block.h"
#include "solar/style/RuleSet.h"

namespace solar::dom {
class Element;
class Node;
}

namespace solar::style {

// The rules of the sheets of a tree (the document or a shadow root), as its elements see them or, `host`, as its shadow host does; null where it has none.
using TreeRules = std::function<const RuleSet*(dom::Node* tree, bool host)>;

// The author rules that are for the element (or, with a pseudo-element in `context`, for that): of its own tree; of the shadow tree it hosts (:host); of the trees of
// the slots it is assigned to (::slotted()); of the trees around the shadow host whose tree it is in (::part()). In the order the cascade counts them in.
void MatchTrees(const dom::Element* element, const css::MatchContext& context, const TreeRules& rules, const std::function<bool(const css::CssRule&)>& container, std::vector<MatchedRule>& out,
                const AncestorFilter* above = nullptr, bool starting = false, RuleSet::Notes* notes = nullptr);

// The declarations of the style attribute; null where there is none. One block for all the elements with the same text.
std::shared_ptr<const Block> StyleAttribute(const dom::Element* element);
// What the attributes of old HTML say (width, bgcolor, align...) as declarations; null where they say nothing.
std::shared_ptr<const Block> Hints(const dom::Element* element);

}  // namespace solar::style
