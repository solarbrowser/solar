/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/Print.h"

#include <algorithm>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkDocument.h"
#include "include/core/SkStream.h"
#include "include/docs/SkPDFDocument.h"
#include "include/docs/SkPDFJpegHelpers.h"

#include "solar/css/MediaQuery.h"
#include "solar/css/Style.h"
#include "solar/layout/Layout.h"
#include "solar/paint/Paint.h"
#include "solar/paint/SkiaPainter.h"

namespace solar::gui {

namespace {

// A4 in CSS pixels (96 to the inch) and in the points of a PDF (72), with a margin of about 1 cm.
constexpr double kPaperWidth = 793.7, kPaperHeight = 1122.5, kMargin = 38;
constexpr float kPointsPerPixel = 0.75f;
constexpr double kPageWidth = kPaperWidth - 2 * kMargin, kPageHeight = kPaperHeight - 2 * kMargin;
constexpr int kMostPages = 500;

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
std::vector<double> Pages(const Breaks& breaks, double height) {
  std::vector<double> starts{0};
  while (static_cast<int>(starts.size()) < kMostPages) {
    const double top = starts.back();
    double end = top + kPageHeight;
    for (const double at : breaks.forced) {
      if (at > top + 1 && at < end) end = at;
    }
    if (end >= height) break;
    // (Up to above what would be cut, as long as that leaves a good part of the page: something taller than that is cut.)
    for (bool moved = true; moved;) {
      moved = false;
      for (const auto& [from, to] : breaks.whole) {
        if (from < end && to > end && from > top + kPageHeight / 3) {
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

}  // namespace

std::string PrintToPdf(Quanta::Context& ctx, dom::Document* document, const std::string& title) {
  const css::MediaEnvironment screen = css::CurrentMediaEnvironment();
  css::MediaEnvironment paper = screen;
  paper.type = "print";
  paper.width = paper.deviceWidth = kPageWidth;
  paper.height = paper.deviceHeight = kPageHeight;
  paper.colorScheme = "light";
  // (The styles kept were made for the screen: they are made again, and again on the way back.)
  css::SetCurrentMediaEnvironment(paper);
  css::NoteStyleChange();
  struct Back {
    Quanta::Context& ctx;
    dom::Document* document;
    const css::MediaEnvironment& screen;
    ~Back() {
      css::SetCurrentMediaEnvironment(screen);
      css::NoteStyleChange();
      paint::UpdateLayoutWithFrames(ctx, document);
    }
  } back{ctx, document, screen};

  layout::Tree* tree = paint::UpdateLayoutWithFrames(ctx, document);
  if (!tree || !tree->root) return "";
  double maxX = 0, maxY = 0;
  layout::ScrollRange(*tree, nullptr, maxX, maxY);
  const double height = maxY + tree->viewportHeight;
  Breaks breaks;
  Collect(*tree->root, breaks);
  const paint::DisplayList list = paint::BuildDisplayList(ctx, *tree, height);

  SkDynamicMemoryWStream stream;
  SkPDF::Metadata metadata = SkPDF::JPEG::MetadataWithCallbacks();
  metadata.fTitle = SkString(title.c_str(), title.size());
  metadata.fProducer = SkString("Solar");
  sk_sp<SkDocument> pdf = SkPDF::MakeDocument(&stream, metadata);
  if (!pdf) return "";
  paint::SkiaPainter painter;
  const std::vector<double> starts = Pages(breaks, height);
  for (size_t i = 0; i + 1 < starts.size(); ++i) {
    SkCanvas* canvas = pdf->beginPage(static_cast<float>(kPaperWidth) * kPointsPerPixel, static_cast<float>(kPaperHeight) * kPointsPerPixel);
    canvas->scale(kPointsPerPixel, kPointsPerPixel);
    canvas->translate(static_cast<float>(kMargin), static_cast<float>(kMargin));
    canvas->clipRect(SkRect::MakeWH(static_cast<float>(kPageWidth), static_cast<float>(std::min(kPageHeight, starts[i + 1] - starts[i]))));
    canvas->translate(0, static_cast<float>(-starts[i]));
    painter.Draw(list, *canvas, 0, 0);
    pdf->endPage();
  }
  pdf->close();
  std::string out(stream.bytesWritten(), '\0');
  stream.copyTo(out.data());
  return out;
}

}  // namespace solar::gui
