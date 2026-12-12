/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "solar/layout/Box.h"
#include "solar/paint/Sticky.h"

// Layout (https://www.w3.org/TR/CSS22/visudet.html): the sizes and places of the boxes of a document. Computation only: nothing here draws.
namespace solar::layout {

// The layout of the document, made again if the tree or its style changed since it was last made.
// Moves the sticky positioned boxes to where the scroll positions of their scroll containers put them.
void ApplySticky(Tree& tree);
// What a sticky box that the viewport holds needs to be placed for any scroll (see paint::ComputeSticky); false for another box.
bool StickyInfoOf(const Tree& tree, const Box& box, paint::StickyInfo& info);

Tree* UpdateLayout(Quanta::Context& ctx, dom::Document* document);
// What asked for the layout that is made next (for looking at where the time of a page goes: SOLAR_LAYOUT_DEBUG).
void SetLayoutCause(const char* cause);

// While one of these is alive, UpdateLayout answers with the tree the document has: what is being painted asks the
// page's script for styles, and the script's own questions must not lay the page out again under the painter.
class LayoutFreeze {
 public:
  LayoutFreeze();
  ~LayoutFreeze();
  LayoutFreeze(const LayoutFreeze&) = delete;
  LayoutFreeze& operator=(const LayoutFreeze&) = delete;
};

// The boxes an element made (more than one when an inline box was split around a block), in tree order; none for display: none.
const std::vector<Box*>& BoxesOf(Tree& tree, const dom::Node* node);

// A 4x4 matrix, column-major as the CSS matrix3d() has it.
struct Matrix {
  double m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  Matrix operator*(const Matrix& other) const;
  bool IsIdentity() const;
  bool Is2d() const;
  void Map(double x, double y, double& outX, double& outY) const;
};
// The transform list as a matrix (percentages of the given box size); false if it is not valid.
bool ParseTransformList(const std::string& text, double width, double height, Matrix& out);
// The matrix a box's transform properties come to, about its transform origin, in the box's own coordinates; false if it has none.
bool TransformOf(const Box& box, Matrix& out);

// The bytes of an image at `address` (against `base`): a data: address decoded, any other from the loader of the page; each is loaded once. Null where there are none.
// `absolute` gets the address the image is known by.
// `pending` says the picture is on its way (see SetImageRequestHandler): there is nothing now, and it is not a failure.
std::shared_ptr<const std::string> ImageDataOf(const std::string& address, const std::string& base, std::string* absolute = nullptr, bool* pending = nullptr);
// (`base` is the address of the document that asks, empty where that is not known.) Asked of an address that is not here yet: true if the program is getting it (then the answer is a later one), false to have it loaded where it is asked for.
using ImageRequestHandler = std::function<bool(const std::string& absolute, const std::string& base)>;
// The pictures kept for the pages (their bytes and sizes) are let go: a page that is left has no use for them.
void ForgetImages();
// How long layout has taken (for looking at where the time of a page goes).
double LayoutMillis();
void SetImageRequestHandler(ImageRequestHandler handler);
std::string AbsoluteAddress(const std::string& address, const std::string& base);

// The font a box's text is set in (the first of its family list that has a face), for text the program draws itself, as in form controls.
std::shared_ptr<font::Face> FaceOf(Quanta::Context& ctx, Tree& tree, const Box& box);
// The face that draws `text` of a form control (one face draws all of it): the first of the box's family list with a glyph for the text's first character
// that has one nowhere in the list... that is, the first face that covers every character, or else the system's fallback for the first character the list lacks.
std::shared_ptr<font::Face> FaceForText(Quanta::Context& ctx, Tree& tree, const Box& box, const std::string& text);

// The lines a text area shows: where each begins and ends in the text (bytes; a line ends before its newline), wrapped at spaces and, for a word longer than
// the line, anywhere, to `width`. At least one line, an empty one for an empty text.
struct TextLine {
  size_t begin = 0, end = 0;
};
std::vector<TextLine> WrapText(const font::Face& face, double size, const std::string& text, double width);
// UTF-16 units of the value (what the selection of a control counts in) and bytes of the UTF-8 the program holds.
size_t BytesBeforeUnit(const std::string& text, size_t units);
size_t UnitsBeforeByte(const std::string& text, size_t bytes);

// A box's border box in the coordinates of the document (the initial containing block's origin).
Rect AbsoluteBorderBox(const Box& box);
double AbsoluteInset(const Box& box, int side, double viewportWidth, double viewportHeight);
// The rectangles of an element as getClientRects gives them, in the coordinates of the viewport, and their union.
std::vector<Rect> ClientRects(Tree& tree, dom::Element* element);

// The elements under a point of the viewport, topmost first (as elementsFromPoint has them); empty outside the viewport.
std::vector<dom::Element*> ElementsAtPoint(Tree& tree, double x, double y);
// The element whose scroll position and sizes are the viewport's: the root element, or in quirks mode the body.
dom::Element* ViewportElement(dom::Document* document);
// The scrollable overflow area of a scroll container (the viewport, for the root box: pass the root element's box's element), in the coordinates of its
// padding box: the padding box and what sticks out of it where it can be scrolled to.
Rect ScrollableOverflow(Tree& tree, const Box& scroller, dom::Element* rootElement);
// The transforms of a box and the boxes above it down from `stop` (excluded), as a matrix; false if there are none.
bool TransformBelow(const Box& box, const Box* stop, Matrix& out);
// How far the element may scroll in each direction, and how far back (negative where the start of the scrolling is the far side).
void ScrollBounds(Tree& tree, dom::Element* element, double& minX, double& minY, double& maxX, double& maxY);
// How far the element may scroll in each direction (0 for what does not scroll); the viewport for the root element.
void ScrollRange(Tree& tree, dom::Element* element, double& maxX, double& maxY);

// While the budget is more than 0, a tree is made of the first `elements` elements of the document only (a first look at a page that is still coming: the part
// above the fold is shown before the rest is laid out). Such a tree is made again when it is asked for with no budget.
void SetPreviewBudget(long elements);
extern long g_previewBudget;  // (what it was set to)

// Text for looking at layout by eye or in a test.
std::string DumpTree(const Tree& tree);

// The computed style properties whose resolved value is the used one, for an element that has a box: width, height, margins...
// Nothing for what is not one (or an element with no box).
bool UsedValue(Tree& tree, dom::Element* element, const std::string& property, std::string& out);

}  // namespace solar::layout
