/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <string>

#include "solar/dom/Node.h"

// With SOLAR_STYLE_RECORD=file, what a page asks of style and layout is written down as it happens: before each read or layout, what changed in the document since the one
// before (elements, attributes, text, style sheets), then what was asked. tools/stylereplay.py plays it again without the network and without the page's script, so that two
// engines can be timed on the same work.
namespace solar::css {

bool StyleRecording();
void RecordStyleRead(dom::Element* element, const std::string& pseudo, const std::string& property);
void RecordLayout(dom::Document* document, const char* cause);

}  // namespace solar::css
