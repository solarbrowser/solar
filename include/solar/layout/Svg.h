/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <string>

namespace Quanta {
class Context;
}
namespace solar::dom {
class Element;
}

// The geometry of an <svg> in a page: where its parts are. (The picture of it is drawn from its source; this is what asking about a part needs.)
namespace solar::layout {

// x' = a x + c y + e, y' = b x + d y + f
struct Affine {
  double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
  Affine operator*(const Affine& o) const { return {a * o.a + c * o.b, b * o.a + d * o.b, a * o.c + c * o.d, b * o.c + d * o.d, a * o.e + c * o.f + e, b * o.e + d * o.f + f}; }
  void Map(double x, double y, double& outX, double& outY) const {
    outX = a * x + c * y + e;
    outY = b * x + d * y + f;
  }
  // False where it cannot be undone (a scale of nothing).
  bool Invert(Affine& out) const;
};

// What an element of an svg does to what is in it: the CSS transform where there is one, the attribute otherwise.
Affine SvgTransformOf(Quanta::Context& ctx, dom::Element* element);
// From the coordinates inside `element` to those of the content box of the outermost <svg> (`width` x `height` large) it is in.
Affine SvgToViewport(Quanta::Context& ctx, dom::Element* element, double width, double height);
// A property of a part of an svg, with its presentation attributes (fill="none"), which the computed style does not have: what a style says of the part
// itself, else its attribute, else what it inherits the same way.
std::string SvgValue(Quanta::Context& ctx, dom::Element* element, const char* name);
// The outermost <svg> an element is in (itself where it is one); null for an element of no svg.
dom::Element* OuterSvgOf(dom::Element* element);
// The topmost part of the svg at the point (of its content box); null where none is there.
dom::Element* SvgPartAt(Quanta::Context& ctx, dom::Element* svg, double x, double y, double width, double height);

// Whether the point is in what the SVG path data draws: its inside (`fill`), or within `stroke` / 2 of its outline. Set by the painter (it is Skia's
// question); without it only boxes, circles and ellipses are told apart.
extern bool (*g_svgPathContains)(const char* data, float x, float y, bool fill, float stroke, bool evenOdd);

}  // namespace solar::layout
