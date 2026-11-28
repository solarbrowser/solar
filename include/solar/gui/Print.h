/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <string>
#include <vector>

#include "solar/dom/Node.h"

namespace Quanta {
class Context;
}

namespace solar::gui {

// What the print panel lets the user choose.
struct PrintOptions {
  std::string paper = "a4";      // a4, a5, a3, letter, legal
  bool landscape = false;
  std::string margin = "default";  // default (about 1 cm), minimum, none
  int scale = 100;               // percent, 25 to 200
  bool backgrounds = false;      // background colors, pictures and shadows
  std::string pages;             // "1-3,5", "odd" or "even"; empty for all
  bool gray = false;             // black and white
  // What is written in the margins of each page: the title and the date above, the address and "page / pages" below.
  bool headerTitle = true, headerDate = true, footerAddress = true, footerNumber = true;

  // "paper=a4&orientation=landscape&margin=none&scale=80&backgrounds=1&pages=1-2&color=gray&title=0&date=0&address=0&number=0": what is not there, or is not understood,
  // stays as above.
  static PrintOptions Parse(const std::string& text);
};

struct Printed {
  int total = 0, selected = 0;        // pages the document comes to, and how many of them are chosen
  std::string pdf;                    // the file (not for a preview)
  std::vector<std::string> previews;  // PNG pictures of the first chosen pages (for a preview)
};

// The document on paper: laid out for the paper's width with the print media, broken into pages between lines (and where break-before and break-after say), and
// drawn as text and shapes. The screen's layout is back when it returns.
Printed Print(Quanta::Context& ctx, dom::Document* document, const std::string& title, const PrintOptions& options, bool preview);

}  // namespace solar::gui
