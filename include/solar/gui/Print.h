/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <string>

#include "solar/dom/Node.h"

namespace Quanta {
class Context;
}

namespace solar::gui {

// The document as a PDF of A4 pages: laid out for the paper's width with the print media, broken into pages between lines (and where break-before and break-after say), and
// drawn as text and shapes. The screen's layout is back when it returns; empty where there is nothing to print.
std::string PrintToPdf(Quanta::Context& ctx, dom::Document* document, const std::string& title);

}  // namespace solar::gui
