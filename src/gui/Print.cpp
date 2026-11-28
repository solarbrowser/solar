/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/Print.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <variant>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkDocument.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/encode/SkPngEncoder.h"
#include "include/utils/SkPaintFilterCanvas.h"
#include "include/docs/SkPDFDocument.h"
#include "include/docs/SkPDFJpegHelpers.h"

#include "solar/css/MediaQuery.h"
#include "solar/css/Style.h"
#include "solar/font/Face.h"
#include "solar/layout/Layout.h"
#include "solar/paint/Paint.h"
#include "solar/paint/SkiaPainter.h"

namespace solar::gui {

namespace {

constexpr float kPointsPerPixel = 0.75f;  // a PDF's points (72 to the inch) for a CSS pixel (96)
constexpr int kMostPages = 500, kMostPreviews = 40;
constexpr int kPreviewWidth = 360;

struct Breaks {
  std::vector<std::pair<double, double>> whole;  // from and to of what a page is not to cut through
  std::vector<double> forced;
};

void Collect(const layout::Box& box, Breaks& out) {
  const bool block = box.kind == layout::Box::Kind::Block;
  if (block && box.style) {
    const layout::Rect at = layout::AbsoluteBorderBox(box);
    if (box.style->breakBefore == layout::BreakKind::Always) out.forced.push_back(at.y);
    if (box.style->breakAfter == layout::BreakKind::Always) out.forced.push_back(at.y + at.height);
    if (box.replaced || box.style->breakInside == layout::BreakKind::Avoid) out.whole.emplace_back(at.y, at.y + at.height);
    if (!box.lines.empty()) {
      for (const layout::Line& line : box.lines) {
        for (const layout::LineItem& item : line.items) out.whole.emplace_back(at.y + item.rect.y, at.y + item.rect.y + item.rect.height);
      }
    }
  }
  for (const auto& child : box.children) {
    if (child->kind == layout::Box::Kind::Block || child->kind == layout::Box::Kind::Inline) Collect(*child, out);
  }
}

// Where each page starts (and, last, where the document ends).
std::vector<double> Pages(const Breaks& breaks, double height, double pageHeight) {
  std::vector<double> starts{0};
  while (static_cast<int>(starts.size()) < kMostPages) {
    const double top = starts.back();
    double end = top + pageHeight;
    for (const double at : breaks.forced) {
      if (at > top + 1 && at < end) end = at;
    }
    if (end >= height) break;
    // (Up to above what would be cut, as long as that leaves a good part of the page: something taller than that is cut.)
    for (bool moved = true; moved;) {
      moved = false;
      for (const auto& [from, to] : breaks.whole) {
        if (from < end && to > end && from > top + pageHeight / 3) {
          end = from;
          moved = true;
        }
      }
    }
    starts.push_back(end);
  }
  starts.push_back(std::max(height, starts.back() + 1));
  return starts;
}

// Which of the pages (from 0) "1-3,5" names; all of them where it names none.
std::vector<size_t> Chosen(const std::string& text, size_t count) {
  std::vector<bool> chosen(count, false);
  if (text == "odd" || text == "even") {
    std::vector<size_t> out;
    for (size_t i = text == "odd" ? 0 : 1; i < count; i += 2) out.push_back(i);
    return out;
  }
  const char* at = text.c_str();
  bool any = false;
  while (*at) {
    char* end = nullptr;
    const long first = std::strtol(at, &end, 10);
    if (end == at) {
      ++at;
      continue;
    }
    long last = first;
    at = end;
    while (*at == ' ') ++at;
    if (*at == '-') {
      last = std::strtol(++at, &end, 10);
      if (end == at) last = static_cast<long>(count);  // ("3-": to the end)
      at = end;
    }
    for (long page = std::max(1L, first); page <= std::min<long>(last, static_cast<long>(count)); ++page) chosen[static_cast<size_t>(page - 1)] = any = true;
  }
  std::vector<size_t> out;
  for (size_t i = 0; i < count; ++i) {
    if (!any || chosen[i]) out.push_back(i);
  }
  return out;
}

// Without the backgrounds, writing that was light to be read on them is made dark.
void Darken(paint::DisplayList& list) {
  for (paint::Item& item : list.items) {
    if (auto* glyphs = std::get_if<paint::DrawGlyphs>(&item)) {
      paint::Color& color = glyphs->color;
      if (color.r * 299 + color.g * 587 + color.b * 114 > 190 * 1000) color = paint::Color{64, 64, 64, color.a};
    }
  }
}

// Whatever is drawn through it comes out in grays.
class GrayCanvas final : public SkPaintFilterCanvas {
 public:
  explicit GrayCanvas(SkCanvas* canvas) : SkPaintFilterCanvas(canvas) {
    static const float kGray[20] = {0.299f, 0.587f, 0.114f, 0, 0, 0.299f, 0.587f, 0.114f, 0, 0, 0.299f, 0.587f, 0.114f, 0, 0, 0, 0, 0, 1, 0};
    gray_ = SkColorFilters::Matrix(kGray);
  }

 protected:
  bool onFilter(SkPaint& paint) const override {
    paint.setColorFilter(paint.getColorFilter() ? SkColorFilters::Compose(gray_, paint.refColorFilter()) : gray_);
    return true;
  }

 private:
  sk_sp<SkColorFilter> gray_;
};

constexpr float kMarginText = 11;  // the size of what is written in a margin
constexpr double kMarginRoom = 30;  // and the room it takes

// A line of a margin, shaped once so that its width is known: cut short (with an ellipsis) where it is wider than `most`.
struct MarginText {
  paint::DrawGlyphs run;
  double width = 0;
};
MarginText Shaped(const std::shared_ptr<font::Face>& face, std::string text, double most) {
  MarginText out;
  if (!face || text.empty()) return out;
  for (;;) {
    const std::vector<font::Glyph> glyphs = face->Shape(text);
    double width = 0;
    for (const font::Glyph& g : glyphs) width += g.advance * kMarginText;
    if (width > most && text.size() > 4) {
      size_t end = text.size() * static_cast<size_t>(most) / static_cast<size_t>(width + 1);
      end = std::min(end, text.size() - 4);
      while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
      text = text.substr(0, end) + "\u2026";
      if (end > 0) continue;
    }
    out.run.face = face;
    out.run.size = kMarginText;
    out.run.color = paint::Color{90, 90, 90, 255};
    double pen = 0;
    for (const font::Glyph& g : glyphs) {
      out.run.glyphs.push_back(g.id);
      out.run.offsets.push_back(static_cast<float>(pen + g.xOffset * kMarginText));
      out.run.offsets.push_back(static_cast<float>(-g.yOffset * kMarginText));
      pen += g.advance * kMarginText;
    }
    out.width = pen;
    return out;
  }
}

}  // namespace

PrintOptions PrintOptions::Parse(const std::string& text) {
  PrintOptions out;
  for (size_t at = 0; at < text.size();) {
    size_t end = text.find('&', at);
    if (end == std::string::npos) end = text.size();
    const std::string part = text.substr(at, end - at);
    at = end + 1;
    const size_t equals = part.find('=');
    if (equals == std::string::npos) continue;
    const std::string name = part.substr(0, equals), value = part.substr(equals + 1);
    if (name == "paper") out.paper = value;
    else if (name == "orientation") out.landscape = value == "landscape";
    else if (name == "margin") out.margin = value;
    else if (name == "scale") out.scale = std::clamp(std::atoi(value.c_str()), 25, 200);
    else if (name == "backgrounds") out.backgrounds = value == "1";
    else if (name == "pages") out.pages = value.substr(0, 200);
    else if (name == "color") out.gray = value == "gray";
    else if (name == "title") out.headerTitle = value != "0";
    else if (name == "date") out.headerDate = value != "0";
    else if (name == "address") out.footerAddress = value != "0";
    else if (name == "number") out.footerNumber = value != "0";
  }
  return out;
}

Printed Print(Quanta::Context& ctx, dom::Document* document, const std::string& title, const PrintOptions& options, bool preview) {
  // The paper in CSS pixels.
  double width = 793.7, height = 1122.5;  // A4
  if (options.paper == "a5") width = 559.4, height = 793.7;
  else if (options.paper == "a3") width = 1122.5, height = 1587.4;
  else if (options.paper == "letter") width = 816, height = 1056;
  else if (options.paper == "legal") width = 816, height = 1344;
  if (options.landscape) std::swap(width, height);
  const double margin = options.margin == "none" ? 0 : options.margin == "minimum" ? 12 : 38;
  const double scale = options.scale / 100.0;
  // (What is written above and below needs room there, however narrow the margins asked for.)
  const bool header = options.headerTitle || options.headerDate, footer = options.footerAddress || options.footerNumber;
  const double top = header ? std::max(margin, kMarginRoom) : margin, bottom = footer ? std::max(margin, kMarginRoom) : margin;
  // What a page holds of the document, which is drawn `scale` times as large.
  const double pageWidth = (width - 2 * margin) / scale, pageHeight = (height - top - bottom) / scale;

  const css::MediaEnvironment screen = css::CurrentMediaEnvironment();
  css::MediaEnvironment sheet = screen;
  sheet.type = "print";
  sheet.width = sheet.deviceWidth = pageWidth;
  sheet.height = sheet.deviceHeight = pageHeight;
  sheet.colorScheme = "light";
  // (The styles kept were made for the screen: they are made again, and again on the way back.)
  css::SetCurrentMediaEnvironment(sheet);
  css::NoteStyleChange();
  paint::SetPaintBackgrounds(options.backgrounds);
  struct Back {
    Quanta::Context& ctx;
    dom::Document* document;
    const css::MediaEnvironment& screen;
    ~Back() {
      paint::SetPaintBackgrounds(true);
      css::SetCurrentMediaEnvironment(screen);
      css::NoteStyleChange();
      paint::UpdateLayoutWithFrames(ctx, document);
    }
  } back{ctx, document, screen};

  Printed out;
  layout::Tree* tree = paint::UpdateLayoutWithFrames(ctx, document);
  if (!tree || !tree->root) return out;
  double maxX = 0, maxY = 0;
  layout::ScrollRange(*tree, nullptr, maxX, maxY);
  const double extent = maxY + tree->viewportHeight;
  Breaks breaks;
  Collect(*tree->root, breaks);
  paint::DisplayList list = paint::BuildDisplayList(ctx, *tree, extent);
  if (!options.backgrounds) Darken(list);

  const std::vector<double> starts = Pages(breaks, extent, pageHeight);
  const std::vector<size_t> chosen = Chosen(options.pages, starts.size() - 1);
  out.total = static_cast<int>(starts.size() - 1);
  out.selected = static_cast<int>(chosen.size());

  paint::SkiaPainter painter;
  std::shared_ptr<font::Face> face;
  // (In the body's font, which is the one the page is written in.)
  if ((header || footer) && !tree->root->children.empty()) {
    const layout::Box* written = tree->root->children.front().get();
    for (const auto& child : written->children) {
      if (child->node && child->node->IsElement() && static_cast<const dom::Element*>(child->node)->IsHtml("body")) written = child.get();
    }
    face = layout::FaceForText(ctx, *tree, *written, "Ag0");
  }
  std::string date;
  {
    const std::time_t now = std::time(nullptr);
    char text[32] = "";
    if (const std::tm* local = std::localtime(&now)) std::strftime(text, sizeof(text), "%d.%m.%Y %H:%M", local);
    date = text;
  }
  // The margins' writing of a page, in the coordinates of the paper.
  const auto margins = [&](SkCanvas& canvas, size_t page) {
    const double side = std::max(margin, 18.0), room = width - 2 * side;
    paint::DisplayList written;
    const auto put = [&](MarginText text, double x, double baseline) {
      if (text.run.glyphs.empty()) return;
      text.run.x = static_cast<float>(x);
      text.run.y = static_cast<float>(baseline);
      written.items.push_back(std::move(text.run));
    };
    const double above = top / 2 + 4, below = height - bottom / 2 + 4;
    double dateWidth = 0;
    if (options.headerDate) {
      MarginText text = Shaped(face, date, room);
      dateWidth = text.width + 16;
      put(std::move(text), side, above);
    }
    if (options.headerTitle) {
      MarginText text = Shaped(face, title, room - dateWidth);
      const double wide = text.width;
      put(std::move(text), width - side - wide, above);
    }
    double numberWidth = 0;
    if (options.footerNumber) {
      MarginText text = Shaped(face, std::to_string(page + 1) + " / " + std::to_string(out.total), room);
      numberWidth = text.width + 16;
      const double wide = text.width;
      put(std::move(text), width - side - wide, below);
    }
    if (options.footerAddress) put(Shaped(face, document->url, room - numberWidth), side, below);
    painter.Draw(written, canvas, 0, 0);
  };
  // A page on a canvas whose unit is a CSS pixel of the paper.
  const auto draw = [&](SkCanvas& target, size_t page) {
    GrayCanvas gray(&target);
    SkCanvas& canvas = options.gray ? static_cast<SkCanvas&>(gray) : target;
    canvas.save();
    margins(canvas, page);
    canvas.translate(static_cast<float>(margin), static_cast<float>(top));
    canvas.scale(static_cast<float>(scale), static_cast<float>(scale));
    canvas.clipRect(SkRect::MakeWH(static_cast<float>(pageWidth), static_cast<float>(std::min(pageHeight, starts[page + 1] - starts[page]))));
    canvas.translate(0, static_cast<float>(-starts[page]));
    painter.Draw(list, canvas, 0, 0);
    canvas.restore();
  };

  if (preview) {
    const float small = static_cast<float>(kPreviewWidth / width);
    for (const size_t page : chosen) {
      if (static_cast<int>(out.previews.size()) >= kMostPreviews) break;
      sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(kPreviewWidth, static_cast<int>(height * small)));
      if (!surface) break;
      SkCanvas& canvas = *surface->getCanvas();
      canvas.clear(SK_ColorWHITE);
      canvas.scale(small, small);
      draw(canvas, page);
      SkPixmap pixels;
      SkDynamicMemoryWStream png;
      if (!surface->peekPixels(&pixels) || !SkPngEncoder::Encode(&png, pixels, SkPngEncoder::Options())) break;
      std::string bytes(png.bytesWritten(), '\0');
      png.copyTo(bytes.data());
      out.previews.push_back(std::move(bytes));
    }
    return out;
  }

  SkDynamicMemoryWStream stream;
  SkPDF::Metadata metadata = SkPDF::JPEG::MetadataWithCallbacks();
  metadata.fTitle = SkString(title.c_str(), title.size());
  metadata.fProducer = SkString("Solar");
  sk_sp<SkDocument> pdf = SkPDF::MakeDocument(&stream, metadata);
  if (!pdf) return out;
  for (const size_t page : chosen) {
    SkCanvas* canvas = pdf->beginPage(static_cast<float>(width) * kPointsPerPixel, static_cast<float>(height) * kPointsPerPixel);
    canvas->scale(kPointsPerPixel, kPointsPerPixel);
    draw(*canvas, page);
    pdf->endPage();
  }
  pdf->close();
  out.pdf.assign(stream.bytesWritten(), '\0');
  stream.copyTo(out.pdf.data());
  return out;
}

}  // namespace solar::gui
