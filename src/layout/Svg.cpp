/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/layout/Svg.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "solar/css/Style.h"
#include "solar/dom/Node.h"
#include "solar/layout/Layout.h"

namespace solar::layout {

bool (*g_svgPathContains)(const char*, float, float, bool, float, bool) = nullptr;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string AttributeOf(const dom::Element* element, std::string_view name) {
  const dom::Attr* attribute = element->FindAttribute("", name);
  return attribute ? attribute->value : std::string();
}

std::vector<double> Numbers(const std::string& text) {
  std::vector<double> out;
  const char* at = text.c_str();
  while (*at) {
    char* end = nullptr;
    const double value = std::strtod(at, &end);
    if (end == at) {
      ++at;
      continue;
    }
    out.push_back(value);
    at = end;
  }
  return out;
}

double NumberOf(const dom::Element* element, std::string_view name) { return std::strtod(AttributeOf(element, name).c_str(), nullptr); }

bool IsSvg(const dom::Element* element) { return element->namespaceUri == dom::kSvgNamespace; }

std::string Computed(Quanta::Context& ctx, dom::Element* element, const char* name) {
  std::string value = SvgValue(ctx, element, name);
  for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}


// The `transform` attribute: translate(), scale(), rotate(), skewX(), skewY() and matrix(), in the order written.
Affine TransformAttribute(const std::string& text) {
  Affine out;
  size_t at = 0;
  while (at < text.size()) {
    const size_t open = text.find('(', at);
    if (open == std::string::npos) break;
    const size_t close = text.find(')', open);
    if (close == std::string::npos) break;
    std::string name;
    for (size_t i = at; i < open; ++i) {
      if (std::isalpha(static_cast<unsigned char>(text[i]))) name += text[i];
    }
    const std::vector<double> n = Numbers(text.substr(open + 1, close - open - 1));
    Affine step;
    if (name == "matrix" && n.size() == 6) {
      step = {n[0], n[1], n[2], n[3], n[4], n[5]};
    } else if (name == "translate" && !n.empty()) {
      step.e = n[0];
      step.f = n.size() > 1 ? n[1] : 0;
    } else if (name == "scale" && !n.empty()) {
      step.a = n[0];
      step.d = n.size() > 1 ? n[1] : n[0];
    } else if (name == "rotate" && !n.empty()) {
      const double angle = n[0] * kPi / 180;
      step = {std::cos(angle), std::sin(angle), -std::sin(angle), std::cos(angle), 0, 0};
      if (n.size() >= 3) step = Affine{1, 0, 0, 1, n[1], n[2]} * step * Affine{1, 0, 0, 1, -n[1], -n[2]};
    } else if (name == "skewX" && !n.empty()) {
      step.c = std::tan(n[0] * kPi / 180);
    } else if (name == "skewY" && !n.empty()) {
      step.b = std::tan(n[0] * kPi / 180);
    }
    out = out * step;
    at = close + 1;
  }
  return out;
}

// viewBox and preserveAspectRatio: from the view box's coordinates to a viewport of `width` x `height`.
Affine ViewBox(const dom::Element* element, double width, double height) {
  const std::vector<double> box = Numbers(AttributeOf(element, "viewBox"));
  if (box.size() != 4 || box[2] <= 0 || box[3] <= 0) return {};
  double sx = width / box[2], sy = height / box[3];
  const std::string keep = AttributeOf(element, "preserveAspectRatio");
  if (keep.find("none") == std::string::npos) sx = sy = keep.find("slice") != std::string::npos ? std::max(sx, sy) : std::min(sx, sy);
  const double ax = keep.find("xMin") != std::string::npos ? 0 : keep.find("xMax") != std::string::npos ? 1 : 0.5;
  const double ay = keep.find("YMin") != std::string::npos ? 0 : keep.find("YMax") != std::string::npos ? 1 : 0.5;
  return {sx, 0, 0, sy, (width - box[2] * sx) * ax - box[0] * sx, (height - box[3] * sy) * ay - box[1] * sy};
}

// What the parts of a nested <svg> or of a <use> are moved by, over their own transforms.
Affine PlaceOf(const dom::Element* element) {
  if (element->localName != "svg" && element->localName != "use") return {};
  Affine out{1, 0, 0, 1, NumberOf(element, "x"), NumberOf(element, "y")};
  if (element->localName == "svg") {
    const double width = NumberOf(element, "width"), height = NumberOf(element, "height");
    if (width > 0 && height > 0) out = out * ViewBox(element, width, height);
  }
  return out;
}

// The outline of a shape as path data; empty for what is no shape.
std::string PathOf(const dom::Element* element) {
  const std::string& tag = element->localName;
  const auto text = [](double v) { return std::to_string(v); };
  if (tag == "path") return AttributeOf(element, "d");
  if (tag == "line") return "M" + text(NumberOf(element, "x1")) + " " + text(NumberOf(element, "y1")) + "L" + text(NumberOf(element, "x2")) + " " + text(NumberOf(element, "y2"));
  if (tag == "polyline" || tag == "polygon") {
    const std::string points = AttributeOf(element, "points");
    return points.empty() ? "" : "M" + points + (tag == "polygon" ? "z" : "");
  }
  return "";
}

bool Hidden(const std::string& tag) {
  return tag == "defs" || tag == "clipPath" || tag == "mask" || tag == "pattern" || tag == "marker" || tag == "symbol" || tag == "linearGradient" || tag == "radialGradient" ||
         tag == "style" || tag == "script" || tag == "title" || tag == "desc" || tag == "metadata" || tag == "filter";
}

// Whether the shape itself (not what is in it) is at the point, in its own coordinates.
bool ShapeAt(Quanta::Context& ctx, dom::Element* element, double x, double y) {
  const std::string& tag = element->localName;
  const bool boxed = tag == "rect" || tag == "image" || tag == "foreignObject", round = tag == "circle" || tag == "ellipse", text = tag == "text";
  const std::string path = boxed || round || text ? std::string() : PathOf(element);
  if (!boxed && !round && !text && path.empty()) return false;
  const std::string events = Computed(ctx, element, "pointer-events");
  if (events == "none") return false;
  const bool everywhere = events == "all" || events == "visible" || events == "bounding-box";
  if (events != "all" && events != "painted" && events != "fill" && events != "stroke" && Computed(ctx, element, "visibility") == "hidden") return false;
  const bool filled = everywhere || events == "fill" || (events != "stroke" && Computed(ctx, element, "fill") != "none");
  const std::string stroked = Computed(ctx, element, "stroke");
  double stroke = 0;
  if (events != "fill" && (everywhere || events == "stroke" || (!stroked.empty() && stroked != "none"))) stroke = std::max(0.0, std::strtod(Computed(ctx, element, "stroke-width").c_str(), nullptr));
  if (boxed) {
    const double left = NumberOf(element, "x"), top = NumberOf(element, "y"), width = NumberOf(element, "width"), height = NumberOf(element, "height"), half = stroke / 2;
    const bool outer = x >= left - half && x <= left + width + half && y >= top - half && y <= top + height + half;
    if (filled || tag != "rect") return outer && width > 0 && height > 0;
    return outer && !(x > left + half && x < left + width - half && y > top + half && y < top + height - half);
  }
  if (round) {
    const double rx = NumberOf(element, tag == "circle" ? "r" : "rx"), ry = NumberOf(element, tag == "circle" ? "r" : "ry");
    if (rx <= 0 || ry <= 0) return false;
    const auto within = [&](double grow) {
      const double dx = (x - NumberOf(element, "cx")) / (rx + grow), dy = (y - NumberOf(element, "cy")) / (ry + grow);
      return rx + grow > 0 && ry + grow > 0 && dx * dx + dy * dy <= 1;
    };
    return within(stroke / 2) && (filled || !within(-stroke / 2));
  }
  if (text) {
    // (About where the letters are: the font is not asked.)
    const double size = std::max(1.0, std::strtod(Computed(ctx, element, "font-size").c_str(), nullptr));
    const double width = 0.55 * size * static_cast<double>(element->DescendantText().size());
    const std::string anchor = Computed(ctx, element, "text-anchor");
    const double left = NumberOf(element, "x") - (anchor == "middle" ? width / 2 : anchor == "end" ? width : 0), base = NumberOf(element, "y");
    return x >= left && x <= left + width && y >= base - 0.8 * size && y <= base + 0.2 * size;
  }
  if (!g_svgPathContains) return false;
  return g_svgPathContains(path.c_str(), static_cast<float>(x), static_cast<float>(y), filled && tag != "line", static_cast<float>(stroke), Computed(ctx, element, "fill-rule") == "evenodd");
}

// The topmost part under `parent` at the point, which is in the parent's own coordinates.
dom::Element* PartUnder(Quanta::Context& ctx, dom::Element* parent, double x, double y, int depth) {
  if (depth > 32) return nullptr;
  // (What comes later is drawn over what came before.)
  for (dom::Node* node = parent->lastChild; node; node = node->previousSibling) {
    if (!node->IsElement()) continue;
    dom::Element* child = static_cast<dom::Element*>(node);
    if (!IsSvg(child) || Hidden(child->localName) || Computed(ctx, child, "display") == "none") continue;
    Affine inverse;
    if (!(SvgTransformOf(ctx, child) * PlaceOf(child)).Invert(inverse)) continue;
    double inX = 0, inY = 0;
    inverse.Map(x, y, inX, inY);
    if (child->localName == "use") {
      const std::string href = AttributeOf(child, "href");
      dom::Element* shown = nullptr;
      if (href.size() > 1 && href[0] == '#') {
        // (The one shown is looked for in the same picture.)
        std::vector<dom::Element*> open{OuterSvgOf(child)};
        while (!open.empty() && !shown) {
          dom::Element* next = open.back();
          open.pop_back();
          if (AttributeOf(next, "id") == href.substr(1)) shown = next;
          for (dom::Node* n = next->firstChild; n; n = n->nextSibling) {
            if (n->IsElement()) open.push_back(static_cast<dom::Element*>(n));
          }
        }
      }
      if (shown && (PartUnder(ctx, shown, inX, inY, depth + 8) || ShapeAt(ctx, shown, inX, inY))) return child;
      continue;
    }
    if (dom::Element* inner = PartUnder(ctx, child, inX, inY, depth + 1)) return inner;
    if (ShapeAt(ctx, child, inX, inY)) return child;
  }
  return nullptr;
}

// The point transform-origin names, in the coordinates of the element: from the view box's corner, or from the element's own box where transform-box says
// fill-box (known for rectangles, circles and ellipses).
void OriginOf(Quanta::Context& ctx, dom::Element* element, double& x, double& y) {
  x = y = 0;
  const std::string text = css::ComputedValue(ctx, element, "transform-origin");
  if (text.empty() || text == "0px 0px") return;
  double left = 0, top = 0, width = 0, height = 0;
  if (css::ComputedValue(ctx, element, "transform-box") == "fill-box") {
    const std::string& tag = element->localName;
    if (tag == "circle" || tag == "ellipse") {
      const double rx = NumberOf(element, tag == "circle" ? "r" : "rx"), ry = NumberOf(element, tag == "circle" ? "r" : "ry");
      left = NumberOf(element, "cx") - rx;
      top = NumberOf(element, "cy") - ry;
      width = 2 * rx;
      height = 2 * ry;
    } else {
      left = NumberOf(element, "x");
      top = NumberOf(element, "y");
      width = NumberOf(element, "width");
      height = NumberOf(element, "height");
    }
  } else {
    for (dom::Node* node = element->parentNode; node && node->IsElement(); node = node->parentNode) {
      const dom::Element* parent = static_cast<dom::Element*>(node);
      if (parent->localName != "svg") continue;
      const std::vector<double> box = Numbers(AttributeOf(parent, "viewBox"));
      width = box.size() == 4 ? box[2] : NumberOf(parent, "width");
      height = box.size() == 4 ? box[3] : NumberOf(parent, "height");
      break;
    }
  }
  std::vector<std::string> words;
  for (size_t at = 0; at < text.size();) {
    const size_t end = std::min(text.find(' ', at), text.size());
    if (end > at) words.push_back(text.substr(at, end - at));
    at = end + 1;
  }
  if (words.empty()) return;
  if (words[0] == "top" || words[0] == "bottom") words.insert(words.begin(), "center");
  if (words.size() < 2) words.push_back("center");
  const auto along = [](const std::string& word, double size) {
    if (word == "center") return size / 2;
    if (word == "right" || word == "bottom") return size;
    if (word == "left" || word == "top") return 0.0;
    const double value = std::strtod(word.c_str(), nullptr);
    return word.find('%') != std::string::npos ? value / 100 * size : value;
  };
  x = left + along(words[0], width);
  y = top + along(words[1], height);
}

}  // namespace

bool Affine::Invert(Affine& out) const {
  const double det = a * d - b * c;
  if (std::abs(det) < 1e-12) return false;
  out = {d / det, -b / det, -c / det, a / det, (c * f - d * e) / det, (b * e - a * f) / det};
  return true;
}

std::string SvgValue(Quanta::Context& ctx, dom::Element* element, const char* name) {
  for (dom::Element* at = element; at && IsSvg(at);) {
    dom::Element* parent = at->parentNode && at->parentNode->IsElement() ? static_cast<dom::Element*>(at->parentNode) : nullptr;
    // (A value that is not the parent's was given to this one by a style.)
    if (parent && css::ComputedValue(ctx, parent, name) != css::ComputedValue(ctx, at, name)) return css::ComputedValue(ctx, at, name);
    if (const dom::Attr* attribute = at->FindAttribute("", name)) return attribute->value;
    at = parent;
  }
  return css::ComputedValue(ctx, element, name);
}

Affine SvgTransformOf(Quanta::Context& ctx, dom::Element* element) {
  // (The style's only: the attribute of that name is read as SVG writes it, below.)
  std::string css = css::ComputedValue(ctx, element, "transform");
  for (char& c : css) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  Matrix matrix;
  const Affine own = !css.empty() && css != "none" && ParseTransformList(css, 0, 0, matrix) ? Affine{matrix.m[0], matrix.m[1], matrix.m[4], matrix.m[5], matrix.m[12], matrix.m[13]}
                                                                                            : TransformAttribute(AttributeOf(element, "transform"));
  if (own.a == 1 && own.b == 0 && own.c == 0 && own.d == 1) return own;  // (a move is the same about any point)
  double x = 0, y = 0;
  OriginOf(ctx, element, x, y);
  return Affine{1, 0, 0, 1, x, y} * own * Affine{1, 0, 0, 1, -x, -y};
}

dom::Element* OuterSvgOf(dom::Element* element) {
  dom::Element* outer = nullptr;
  for (dom::Node* node = element; node && node->IsElement() && IsSvg(static_cast<dom::Element*>(node)); node = node->parentNode) {
    if (static_cast<dom::Element*>(node)->localName == "svg") outer = static_cast<dom::Element*>(node);
  }
  return outer;
}

Affine SvgToViewport(Quanta::Context& ctx, dom::Element* element, double width, double height) {
  dom::Element* outer = OuterSvgOf(element);
  if (!outer) return {};
  Affine out;
  for (dom::Element* at = element; at != outer; at = static_cast<dom::Element*>(at->parentNode)) out = SvgTransformOf(ctx, at) * PlaceOf(at) * out;
  return ViewBox(outer, width, height) * out;
}

dom::Element* SvgPartAt(Quanta::Context& ctx, dom::Element* svg, double x, double y, double width, double height) {
  Affine inverse;
  if (!ViewBox(svg, width, height).Invert(inverse)) return nullptr;
  double inX = 0, inY = 0;
  inverse.Map(x, y, inX, inY);
  return PartUnder(ctx, svg, inX, inY, 0);
}

}  // namespace solar::layout
