/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "solar/media/Player.h"

#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "solar/font/Face.h"
#include "solar/paint/Sticky.h"

// What a page comes to when it is painted, as a list of drawing commands in the coordinates of the document: made from the boxes of layout
// (Paint.cpp), run by a canvas (Skia, or anything that can draw rectangles and glyphs). Nothing in it refers to the DOM or the boxes, so a canvas
// can run it on another thread than the one the page is on.
namespace solar::paint {

struct Color {
  bool operator==(const Color&) const = default;
  uint8_t r = 0, g = 0, b = 0, a = 0;  // sRGB, not premultiplied
  bool Transparent() const { return a == 0; }
};

struct RectF {
  bool operator==(const RectF&) const = default;
  float x = 0, y = 0, width = 0, height = 0;
};

// A rectangle with rounded corners: the radii of top left, top right, bottom right and bottom left, each as x then y.
struct RoundedRect {
  bool operator==(const RoundedRect&) const = default;
  RectF rect;
  float radii[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  bool Rounded() const {
    for (float r : radii) {
      if (r > 0) return true;
    }
    return false;
  }
};

struct Matrix4 {
  bool operator==(const Matrix4&) const = default;
  float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};  // column-major, as CSS has it
};

enum class LineStyle : uint8_t { None, Hidden, Dotted, Dashed, Solid, Double, Groove, Ridge, Inset, Outset };

// The inside of a rounded rectangle, one color.
struct FillRoundedRect {
  bool operator==(const FillRoundedRect&) const = default;
  RoundedRect rect;
  Color color;
};

// A border: the ring between `outer` and `inner`, each side (top, right, bottom, left) with its own width, style and color.
struct DrawBorder {
  bool operator==(const DrawBorder&) const = default;
  RoundedRect outer, inner;
  float widths[4] = {0, 0, 0, 0};
  LineStyle styles[4] = {LineStyle::None, LineStyle::None, LineStyle::None, LineStyle::None};
  Color colors[4];
};

// A shadow: the color, how far it is moved, how blurred it is (the distance over which it fades) and how much larger the shape it is of is made.
struct Shadow {
  bool operator==(const Shadow&) const = default;
  Color color;
  float dx = 0, dy = 0, blur = 0, spread = 0;
  bool inset = false;
};

// Glyphs of one font along a line: `x`, `y` is where the first one starts (on the baseline), `offsets` are the places of the glyphs from it.
struct DrawGlyphs {
  bool operator==(const DrawGlyphs&) const = default;
  std::shared_ptr<font::Face> face;
  float size = 16;
  Color color;
  float x = 0, y = 0;
  std::vector<uint32_t> glyphs;
  std::vector<float> offsets;  // along the line, then up (pairs: x, y), one for each glyph
  std::vector<Shadow> shadows;  // text-shadow, the one drawn last first
};

// What drawn after is cut to a rectangle, until the matching PopClip.
struct PushClip {
  bool operator==(const PushClip&) const = default;
  RoundedRect rect;
};
struct PopClip {
  bool operator==(const PopClip&) const = default;
};

// What is drawn after is drawn on its own and put in the page with this opacity, through this `filter` (the computed value, or empty), until the matching PopLayer.
struct PushLayer {
  bool operator==(const PushLayer&) const = default;
  float opacity = 1;
  std::string filter;
};
struct PopLayer {
  bool operator==(const PopLayer&) const = default;
};

// What is drawn after is moved by the matrix, until the matching PopTransform.
struct PushTransform {
  bool operator==(const PushTransform&) const = default;
  Matrix4 matrix;
  // The box stays where it is in the viewport (position: fixed): whoever draws moves it by how far the viewport is scrolled when it is drawn
  // (the matrix is the same move for the scroll the list was made at).
  bool followsScroll = false;
  // A sticky box (held by the viewport): the matrix takes back the shift the box has in the list, and whoever draws moves it by the one it has at the scroll it draws at.
  StickyInfo sticky;
};
struct PopTransform {
  bool operator==(const PopTransform&) const = default;
};

// The shadow of a box (box-shadow), under its background (outside the shape) or over it (inside).
struct DrawBoxShadow {
  bool operator==(const DrawBoxShadow&) const = default;
  RoundedRect shape;
  Shadow shadow;
};

// An outline, around the border box and `offset` away from it: a ring of `width`, the corners of the shape rounded as the box's are.
struct DrawOutline {
  bool operator==(const DrawOutline&) const = default;
  RoundedRect shape;  // the border box
  float offset = 0, width = 0;
  LineStyle style = LineStyle::Solid;
  Color color;
};

// An image the page has, as the file says it (the painter decodes it, once): a picture, or an SVG.
struct ImageData {
  std::shared_ptr<const std::string> bytes;
  std::string url;
};
using ImageRef = std::shared_ptr<const ImageData>;

// A length: so many px and so many percent of some room (what a calc() of the two comes to), or automatic (the size of an image that is not given).
struct Length {
  bool operator==(const Length&) const = default;
  float px = 0;
  float percent = 0;
  bool automatic = false;
  float Of(float room) const { return px + percent * room / 100; }
};

enum class Repeat : uint8_t { NoRepeat, Repeat, Space, Round };

// A gradient (https://www.w3.org/TR/css-images-3/#gradients): the picture is as large as its box asks (it has no size of its own).
struct ColorStop {
  bool operator==(const ColorStop&) const = default;
  Color color;
  Length position;        // along the gradient line (linear and radial: px and percent of its length; conic: percent of the turn)
  bool positioned = false;  // else the stop is spread evenly between the ones around it
};
struct Gradient {
  bool operator==(const Gradient&) const = default;
  enum class Kind : uint8_t { Linear, Radial, Conic } kind = Kind::Linear;
  bool repeating = false;
  // Linear: the angle in degrees (0 is up, then clockwise), or a corner (`to bottom right`: +1, +1).
  float angle = 180;
  bool toCorner = false;
  int cornerX = 0, cornerY = 0;
  // Radial: a circle or an ellipse, its size by an extent or by lengths. Conic: starts at `angle`. Both: where the center is.
  bool circle = false;
  enum class Extent : uint8_t { ClosestSide, FarthestSide, ClosestCorner, FarthestCorner, Lengths } extent = Extent::FarthestCorner;
  Length radiusX, radiusY;
  Length centerX{0, 50, false}, centerY{0, 50, false};
  std::vector<ColorStop> stops;
};
using GradientRef = std::shared_ptr<const Gradient>;

// An image put in an area the way a background or a mask does (https://www.w3.org/TR/css-backgrounds-3/#backgrounds): it is as large as `size` says
// in the positioning area `origin`, put in it by `x` and `y`, repeated as asked, and shown where `clip` is.
struct ImageLayer {
  // (A gradient is made again for each list: it is compared by what it says.)
  bool operator==(const ImageLayer& o) const {
    return image == o.image && (gradient == o.gradient || (gradient && o.gradient && *gradient == *o.gradient)) && clip == o.clip && origin == o.origin && size == o.size && width == o.width &&
           height == o.height && x == o.x && y == o.y && repeatX == o.repeatX && repeatY == o.repeatY && pixelated == o.pixelated;
  }
  ImageRef image;
  GradientRef gradient;  // (instead of an image)
  RoundedRect clip;
  RectF origin;
  enum class Size : uint8_t { Auto, Cover, Contain, Lengths } size = Size::Auto;
  Length width{0, 0, true}, height{0, 0, true};
  Length x{0, 0, false}, y{0, 0, false};
  Repeat repeatX = Repeat::Repeat, repeatY = Repeat::Repeat;
  bool pixelated = false;  // image-rendering: pixelated or crisp-edges
};

struct DrawImageLayer {
  bool operator==(const DrawImageLayer&) const = default;
  ImageLayer layer;
};

// An image of an element (img): in its content box as object-fit and object-position say.
enum class ObjectFit : uint8_t { Fill, Contain, Cover, None, ScaleDown };
struct DrawImage {
  bool operator==(const DrawImage&) const = default;
  ImageRef image;
  RoundedRect clip;  // the content box, whose corners are the element's rounded
  ObjectFit fit = ObjectFit::Fill;
  Length x{0, 50, false}, y{0, 50, false};
  bool pixelated = false;
};

// The picture of a video element (src/media): the player is asked for its current picture each time the list is drawn, so the list does not change as the video plays.
struct DrawVideo {
  bool operator==(const DrawVideo&) const = default;
  std::shared_ptr<media::VideoSource> player;
  RoundedRect clip;  // the content box
  ObjectFit fit = ObjectFit::Contain;
  Length x{0, 50, false}, y{0, 50, false};
  ImageRef poster;  // shown until there is a picture
  bool controls = false;  // the element has the controls attribute: they are drawn over the picture
  std::string captions;   // the text of the captions that show now, in lines
  bool elsewhere = false;  // it is in the picture-in-picture window: the box says so
};

// A canvas element: the picture the page has drawn on it so far (the surface is asked for it each time the list is drawn), in its content box as object-fit says.
class CanvasSurface;
struct DrawCanvas {
  bool operator==(const DrawCanvas&) const = default;
  std::shared_ptr<CanvasSurface> surface;
  RoundedRect clip;
  ObjectFit fit = ObjectFit::Fill;
  Length x{0, 50, false}, y{0, 50, false};
  bool pixelated = false;
};

// What is drawn between PushMask and PopMask is drawn on its own, then cut to the image of the mask (its alpha), and put in the page.
struct PushMask {
  bool operator==(const PushMask&) const = default;
};
struct PopMask {
  bool operator==(const PopMask&) const = default;
  std::vector<ImageLayer> layers;  // added together: what any of them shows is shown
};

using Item = std::variant<FillRoundedRect, DrawBorder, DrawGlyphs, PushClip, PopClip, PushLayer, PopLayer, PushTransform, PopTransform, DrawImageLayer, DrawImage, DrawVideo, DrawCanvas, PushMask, PopMask, DrawBoxShadow, DrawOutline>;

struct DisplayList {
  std::vector<Item> items;
  // The coordinates of the items are those of the document: the viewport is scrolled by these when it is drawn (the scroll the list was made at, which
  // is what it has the items for, with some room around). A list can be drawn at another scroll, as far as the room it has goes.
  float scrollX = 0, scrollY = 0;
  float roomY = 0;  // how far above and below the viewport it has items for
  float width = 0, height = 0;  // the extent of the document (the scrollable overflow of the viewport)
};

}  // namespace solar::paint
