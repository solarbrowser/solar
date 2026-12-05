/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <memory>

#include "solar/dom/Node.h"
#include "solar/layout/Style.h"

namespace solar::style {
class ComputedStyle;
}

namespace solar::layout {

// The style layout reads of an element, made from its computed style and the style above (null at the root); null where a value is declared that the engine does
// not work out yet.
std::shared_ptr<const BoxStyle> BoxFromStyle(const style::ComputedStyle& computed, const dom::Element* element, const BoxStyle* above);

}  // namespace solar::layout
