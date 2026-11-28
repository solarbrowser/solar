/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <string>

#include "solar/layout/Box.h"
#include "solar/paint/DisplayList.h"

namespace Quanta {
class Context;
}

// Painting (https://www.w3.org/TR/CSS22/zindex.html): the boxes of a document in the order they are painted, as a display list.
namespace solar::paint {

// A CSS color, as a computed value gives it (rgb(), rgba(), color(), oklab()...); transparent if it is not one.
Color ParseColor(const std::string& text);

// The display list of the document in `tree`. The scroll position of the viewport and of the scroll containers is the one in the tree.
// `overscan` is how far above and below the viewport items are made for, so that the list can be drawn at other scrolls than the one it was made at.
// The layout of the page and of the pages in its frames, up to date, ready for BuildDisplayList (which lays nothing out).
layout::Tree* UpdateLayoutWithFrames(Quanta::Context& ctx, dom::Document* document, int depth = 0);
DisplayList BuildDisplayList(Quanta::Context& ctx, layout::Tree& tree, double overscan = 0);

// The drop-down list of a select that is open: drawn over everything, under the select (above it where there is no room below). `hover` is the row the pointer
// or the keys are on, `top` the first row shown (a list shows up to 20).
struct Popup {
  dom::Element* select = nullptr;
  size_t hover = static_cast<size_t>(-1), top = 0;
};
void SetPopup(const Popup& popup);
// What is being dragged, painted a second time, half seen, moved by (dx, dy) from where it is (null: nothing). Only a block box is shown so.
void SetDragGhost(dom::Element* element, double dx, double dy);
// The document's canvas is not filled with white first (what the page's own background does not cover stays clear): for the browser's interface, which is partly over a page.
void SetTransparentCanvas(bool transparent);
// Whether background colors and pictures and box shadows are painted: not on paper unless asked for.
void SetPaintBackgrounds(bool paint);
// The program's picture-in-picture button over a video under the pointer, drawn over everything: a square of `size` with its corner at (x, y) in the document's coordinates;
// size 0 for none. `over`: the pointer is on it.
void SetPipToggle(double x, double y, double size, bool over);
// Where the list of `select` is, in the coordinates of the document, how tall each row is and how many rows it shows; false for a select with no box.
struct PopupGeometry {
  double x = 0, y = 0, width = 0, height = 0, rowHeight = 0;
  size_t rows = 0;
};
bool PopupGeometryOf(Quanta::Context& ctx, layout::Tree& tree, dom::Element* select, size_t top, PopupGeometry& out);

// The place in the text of the document a point of the window is at (its coordinates in the document, scroll included): the text node and the UTF-16 units into
// its data, nearest to the point on the nearest line; false when the page has no text. `block` is the element of the block the text is in.
bool TextPointAt(layout::Tree& tree, double x, double y, dom::Node*& node, uint32_t& offset, dom::Element** block = nullptr);

// Whether the caret of the field that has the focus is drawn in the frames made from now on (it blinks).
void SetCaretVisible(bool visible);

}  // namespace solar::paint
