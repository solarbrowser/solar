/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// A display list drawn with Skia.
#include "solar/paint/SkiaPainter.h"
#include "solar/paint/Paint.h"

#include <algorithm>
#include <utility>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

#include "include/codec/SkAndroidCodec.h"
#include "include/codec/SkCodec.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkData.h"
#include "include/core/SkFont.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkFontArguments.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkImage.h"
#include "include/core/SkColorFilter.h"
#include "include/effects/SkImageFilters.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/core/SkYUVAPixmaps.h"
#include "include/gpu/ganesh/GrRecordingContext.h"
#include "include/gpu/ganesh/SkImageGanesh.h"
#include "include/effects/SkDashPathEffect.h"
#include "include/effects/SkGradient.h"
#include "solar/font/Database.h"
#include "solar/media/Controls.h"
#include "solar/paint/CanvasSurface.h"
#include "include/core/SkM44.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkTextBlob.h"
#include "include/core/SkTypeface.h"
#include "include/ports/SkFontMgr_empty.h"
#include "modules/svg/include/SkSVGDOM.h"
#include "modules/svg/include/SkSVGSVG.h"
#include <map>

namespace solar::paint {

namespace {

SkColor ToSk(const Color& c) { return SkColorSetARGB(c.a, c.r, c.g, c.b); }

SkRRect ToSk(const RoundedRect& r) {
  const SkRect rect = SkRect::MakeXYWH(r.rect.x, r.rect.y, r.rect.width, r.rect.height);
  if (!r.Rounded()) return SkRRect::MakeRect(rect);
  SkVector radii[4] = {{r.radii[0], r.radii[1]}, {r.radii[2], r.radii[3]}, {r.radii[4], r.radii[5]}, {r.radii[6], r.radii[7]}};
  SkRRect out;
  out.setRectRadii(rect, radii);
  return out;
}

// The shape made larger by `d` on every side (smaller where negative): its corners follow.
SkRRect Outset(const SkRRect& r, float d) {
  const SkRect rect = r.rect().makeOutset(d, d);
  if (r.isRect()) return SkRRect::MakeRect(rect);
  SkVector radii[4];
  for (int i = 0; i < 4; ++i) {
    const SkVector v = r.radii(static_cast<SkRRect::Corner>(i));
    radii[i] = {v.x() > 0 ? std::max(0.0f, v.x() + d) : 0.0f, v.y() > 0 ? std::max(0.0f, v.y() + d) : 0.0f};
  }
  SkRRect out;
  out.setRectRadii(rect, radii);
  return out;
}

sk_sp<SkMaskFilter> BlurOf(float blur) { return blur > 0 ? SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2) : nullptr; }

// The computed value of `filter` as Skia filters, the first function applied first (Filter Effects: the matrices are those it gives). url() is left out.
sk_sp<SkImageFilter> FilterOf(const std::string& text) {
  sk_sp<SkImageFilter> out;
  size_t at = 0;
  while (true) {
    const size_t open = text.find('(', at);
    if (open == std::string::npos) break;
    size_t begin = text.find_first_not_of(' ', at);
    const std::string name = text.substr(begin, open - begin);
    size_t end = open + 1;
    for (int depth = 1; end < text.size(); ++end) {
      if (text[end] == '(') ++depth;
      else if (text[end] == ')' && --depth == 0) break;
    }
    const std::string args = text.substr(open + 1, end - open - 1);
    at = end + 1;

    if (name == "drop-shadow") {
      std::string rest = args;
      Color color = ParseColor("rgb(0, 0, 0)");
      if (const size_t rgb = rest.find("rgb"); rgb != std::string::npos) {
        const size_t close = rest.find(')', rgb);
        if (close != std::string::npos) {
          color = ParseColor(rest.substr(rgb, close + 1 - rgb));
          rest.erase(rgb, close + 1 - rgb);
        }
      }
      float length[3] = {0, 0, 0};
      const char* from = rest.c_str();
      for (float& value : length) {
        char* stop = nullptr;
        value = std::strtof(from, &stop);
        if (stop == from) break;
        from = stop;
        while (*from && *from != ' ') ++from;
      }
      out = SkImageFilters::DropShadow(length[0], length[1], length[2] / 2, length[2] / 2, ToSk(color), out);
      continue;
    }

    char* unit = nullptr;
    float v = std::strtof(args.c_str(), &unit);
    const std::string suffix = unit ? unit : "";
    if (unit == args.c_str()) v = name == "hue-rotate" || name == "blur" ? 0 : 1;
    if (suffix == "%") v /= 100;
    if (name == "blur") {
      if (v > 0) out = SkImageFilters::Blur(v, v, out);
      continue;
    }
    float m[20] = {1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
    const auto linear = [&](float slope, float intercept) {
      for (int i = 0; i < 3; ++i) { m[i * 5 + i] = slope; m[i * 5 + 4] = intercept; }
    };
    const auto rows = [&](float rr, float rg, float rb, float gr, float gg, float gb, float br, float bg, float bb) {
      const float values[9] = {rr, rg, rb, gr, gg, gb, br, bg, bb};
      for (int i = 0; i < 9; ++i) m[(i / 3) * 5 + i % 3] = values[i];
    };
    if (name == "brightness") linear(v, 0);
    else if (name == "contrast") linear(v, 0.5f - 0.5f * v);
    else if (name == "invert") { v = std::min(v, 1.0f); linear(1 - 2 * v, v); }
    else if (name == "opacity") m[18] = std::min(v, 1.0f);
    else if (name == "grayscale") {
      const float k = 1 - std::min(v, 1.0f);
      rows(0.2126f + 0.7874f * k, 0.7152f - 0.7152f * k, 0.0722f - 0.0722f * k, 0.2126f - 0.2126f * k, 0.7152f + 0.2848f * k, 0.0722f - 0.0722f * k,
           0.2126f - 0.2126f * k, 0.7152f - 0.7152f * k, 0.0722f + 0.9278f * k);
    } else if (name == "sepia") {
      const float k = 1 - std::min(v, 1.0f);
      rows(0.393f + 0.607f * k, 0.769f - 0.769f * k, 0.189f - 0.189f * k, 0.349f - 0.349f * k, 0.686f + 0.314f * k, 0.168f - 0.168f * k,
           0.272f - 0.272f * k, 0.534f - 0.534f * k, 0.131f + 0.869f * k);
    } else if (name == "saturate") {
      rows(0.213f + 0.787f * v, 0.715f - 0.715f * v, 0.072f - 0.072f * v, 0.213f - 0.213f * v, 0.715f + 0.285f * v, 0.072f - 0.072f * v,
           0.213f - 0.213f * v, 0.715f - 0.715f * v, 0.072f + 0.928f * v);
    } else if (name == "hue-rotate") {
      const float radians = suffix == "rad" ? v : suffix == "turn" ? v * 6.2831853f : suffix == "grad" ? v * 0.015707963f : v * 0.017453293f;
      const float c = std::cos(radians), n = std::sin(radians);
      rows(0.213f + c * 0.787f - n * 0.213f, 0.715f - c * 0.715f - n * 0.715f, 0.072f - c * 0.072f + n * 0.928f,
           0.213f - c * 0.213f + n * 0.143f, 0.715f + c * 0.285f + n * 0.140f, 0.072f - c * 0.072f - n * 0.283f,
           0.213f - c * 0.213f - n * 0.787f, 0.715f - c * 0.715f + n * 0.715f, 0.072f + c * 0.928f + n * 0.072f);
    } else {
      continue;
    }
    out = SkImageFilters::ColorFilter(SkColorFilters::Matrix(m), out);
  }
  return out;
}

}  // namespace

struct SkiaPainter::Impl {
  sk_sp<SkFontMgr> manager = SkFontMgr_New_Custom_Empty();
  struct Kept {
    std::shared_ptr<font::Face> face;  // (kept: the typeface reads from its file, and its address is not another face's)
    sk_sp<SkTypeface> typeface;
  };
  std::unordered_map<const font::Face*, Kept> typefaces;

  // A picture as the painter has it: decoded (a raster image) or parsed (an SVG, drawn at the size it is wanted at).
  struct Decoded {
    ImageRef source;  // (kept: it is what the cache is by)
    sk_sp<SkImage> raster;
    sk_sp<SkSVGDOM> svg;
    float width = 0, height = 0;  // its own size; 0 where it has none (an SVG with no width and height)
    float ratio = 0;
    std::map<std::pair<int, int>, sk_sp<SkImage>> rendered;  // an SVG at the sizes it was drawn at
    // A raster image drawn much smaller than it is: decoded at about the size it is drawn at (by how many of its pixels are taken: 2, 4, 8...), not whole. A
    // picture of 1920 by 1080 drawn as a thumbnail of 320 by 180 takes 8 MB decoded and a third more for its smaller copies, and a page of them hundreds.
    std::map<int, sk_sp<SkImage>> sampled;
    bool unsampled = false;  // it cannot be decoded smaller (a format that does not, a turned picture): it is drawn from the whole one
    bool failed = false;
  };
  size_t sampledBytes = 0;  // of all the images' smaller decodes
  static constexpr size_t kSampledBudget = 96u << 20;
  std::unordered_map<const ImageData*, Decoded> images;
  bool letGo = false;
  // (A picture the page let go of (a page that was left, a picture taken off it) is held by nothing but this cache: its decode, its smaller copies and its texture on the GPU went
  // only when the cache had 700 of them, so a tab kept the pictures of the pages it had shown.)
  void ForgetReleasedImages() {
    static const bool keep = std::getenv("SOLAR_KEEP_RELEASED_IMAGES") != nullptr;
    if (keep || images.empty()) return;
    const size_t before = images.size();
    std::erase_if(images, [&](const auto& entry) {
      if (entry.second.source.use_count() != 1) return false;
      for (const auto& [sample, image] : entry.second.sampled) sampledBytes -= std::min(sampledBytes, image->imageInfo().computeMinByteSize());
      return true;
    });
    if (images.size() != before) letGo = true;
  }

  Decoded& DecodedOf(const ImageRef& source) {
    auto found = images.find(source.get());
    if (found != images.end()) return found->second;
    Decoded decoded;
    decoded.source = source;
    const std::string& bytes = *source->bytes;
    const std::string head = bytes.substr(0, 4096);
    std::string lowered;
    for (char c : head) lowered += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lowered.find("<svg") != std::string::npos) {
      SkMemoryStream stream(bytes.data(), bytes.size(), false);
      decoded.svg = SkSVGDOM::Builder().setFontManager(manager).make(stream);
      if (decoded.svg) {
        const SkSize size = decoded.svg->containerSize();
        decoded.width = size.width();
        decoded.height = size.height();
        if (decoded.width <= 0 || decoded.height <= 0) {
          decoded.width = decoded.height = 0;
          const std::optional<SkSVGViewBoxType>& box = decoded.svg->getRoot()->getViewBox();
          if (box && box->width() > 0 && box->height() > 0) decoded.ratio = box->width() / box->height();
        } else {
          decoded.ratio = decoded.width / decoded.height;
        }
        // (A root with a view box is as big as it is asked to be drawn: its own width and height are only its natural size.)
        if (decoded.svg->getRoot()->getViewBox()) {
          decoded.svg->getRoot()->setWidth(SkSVGLength(100, SkSVGLength::Unit::kPercentage));
          decoded.svg->getRoot()->setHeight(SkSVGLength(100, SkSVGLength::Unit::kPercentage));
        }
      } else {
        decoded.failed = true;
      }
    } else {
      decoded.raster = SkImages::DeferredFromEncodedData(SkData::MakeWithoutCopy(bytes.data(), bytes.size()));
      if (decoded.raster) {
        decoded.width = static_cast<float>(decoded.raster->width());
        decoded.height = static_cast<float>(decoded.raster->height());
        decoded.ratio = decoded.height > 0 ? decoded.width / decoded.height : 0;
      } else {
        decoded.failed = true;
      }
    }
    if (std::getenv("SOLAR_PAINT_DEBUG")) std::fprintf(stderr, "decode %s: %s (%zu bytes, %gx%g)\n", source->url.c_str(), decoded.failed ? "FAILED" : decoded.svg ? "svg" : "raster", bytes.size(), decoded.width, decoded.height);
    return images.emplace(source.get(), std::move(decoded)).first->second;
  }

  // The picture drawn at a size in pixels: the image itself, or an SVG made into one.
  sk_sp<SkImage> At(Decoded& decoded, int width, int height) {
    if (decoded.raster) return Sampled(decoded, width, height);
    if (!decoded.svg || width <= 0 || height <= 0 || width > 8192 || height > 8192) return nullptr;
    if (decoded.rendered.size() > 6 && !decoded.rendered.count({width, height})) decoded.rendered.clear();
    auto& slot = decoded.rendered[{width, height}];
    if (!slot) {
      sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(width, height));
      if (!surface) return nullptr;
      surface->getCanvas()->clear(SK_ColorTRANSPARENT);
      decoded.svg->setContainerSize(SkSize::Make(static_cast<float>(width), static_cast<float>(height)));
      decoded.svg->render(surface->getCanvas());
      slot = surface->makeImageSnapshot();
    }
    return slot;
  }


  // The raster image to draw at a size in pixels: one decoded smaller when it is drawn at half its size or less, else the image itself (decoded whole by Skia
  // when it is first drawn: an image that is not on the screen is never decoded).
  sk_sp<SkImage> Sampled(Decoded& decoded, int width, int height) {
    const sk_sp<SkImage>& whole = decoded.raster;
    if (decoded.unsampled || !whole->isLazyGenerated() || width <= 0 || height <= 0 || width * 2 > whole->width() || height * 2 > whole->height()) return whole;
    if (std::getenv("SOLAR_IMAGE_WHOLE")) return whole;
    const std::string& bytes = *decoded.source->bytes;
    std::unique_ptr<SkAndroidCodec> codec = SkAndroidCodec::MakeFromData(SkData::MakeWithoutCopy(bytes.data(), bytes.size()));
    // (The whole image is turned the way its file says; a smaller decode is not: such a one is drawn from the whole.)
    if (!codec || codec->codec()->getOrigin() != kTopLeft_SkEncodedOrigin || codec->getInfo().width() != whole->width() || codec->getInfo().height() != whole->height()) {
      decoded.unsampled = true;
      return whole;
    }
    SkISize wanted = SkISize::Make(width, height);
    const int sample = codec->computeSampleSize(&wanted);
    if (sample <= 1) return whole;
    if (const auto found = decoded.sampled.find(sample); found != decoded.sampled.end()) return found->second;
    const SkColorType type = codec->computeOutputColorType(kN32_SkColorType);
    const SkAlphaType alpha = codec->computeOutputAlphaType(false);
    const SkImageInfo info = SkImageInfo::Make(codec->getSampledDimensions(sample), type, alpha, codec->computeOutputColorSpace(type, nullptr));
    if (sampledBytes + info.computeMinByteSize() > kSampledBudget) {
      for (auto& [key, each] : images) each.sampled.clear();
      sampledBytes = 0;
    }
    SkBitmap bitmap;
    if (!bitmap.tryAllocPixels(info)) return whole;
    SkAndroidCodec::AndroidOptions options;
    options.fSampleSize = sample;
    const SkCodec::Result result = codec->getAndroidPixels(info, bitmap.getPixels(), bitmap.rowBytes(), &options);
    if (result != SkCodec::kSuccess && result != SkCodec::kIncompleteInput && result != SkCodec::kErrorInInput) {
      decoded.unsampled = true;
      return whole;
    }
    bitmap.setImmutable();
    sk_sp<SkImage> image = bitmap.asImage();
    if (!image) return whole;
    sampledBytes += info.computeMinByteSize();
    if (std::getenv("SOLAR_PAINT_DEBUG")) std::fprintf(stderr, "decode %s at 1/%d: %dx%d for %dx%d\n", decoded.source->url.c_str(), sample, image->width(), image->height(), width, height);
    return decoded.sampled[sample] = image;
  }

  // ---- Gradients ----

  sk_sp<SkShader> GradientShader(const Gradient& g, const SkRect& t) {
    const float w = t.width(), h = t.height();
    const float cx = t.left() + g.centerX.Of(w), cy = t.top() + g.centerY.Of(h);
    // The geometry first: how long the line is that the stops are along (a percent of a turn for a conic one).
    SkPoint start{0, 0}, end{0, 0};
    float length = 1, rx = 1, ry = 1;
    float startAngle = 0;
    if (g.kind == Gradient::Kind::Linear) {
      float dx, dy;
      if (g.toCorner) {
        const float n = std::hypot(h, w);
        dx = g.cornerX * h / n;
        dy = g.cornerY * w / n;
      } else {
        const float a = g.angle * static_cast<float>(M_PI) / 180;
        dx = std::sin(a);
        dy = -std::cos(a);
      }
      length = std::fabs(w * dx) + std::fabs(h * dy);
      const float mx = t.centerX(), my = t.centerY();
      start = {mx - dx * length / 2, my - dy * length / 2};
      end = {mx + dx * length / 2, my + dy * length / 2};
    } else if (g.kind == Gradient::Kind::Radial) {
      const float left = cx - t.left(), right = t.right() - cx, top = cy - t.top(), bottom = t.bottom() - cy;
      const float nearX = std::min(std::fabs(left), std::fabs(right)), farX = std::max(std::fabs(left), std::fabs(right));
      const float nearY = std::min(std::fabs(top), std::fabs(bottom)), farY = std::max(std::fabs(top), std::fabs(bottom));
      switch (g.extent) {
        case Gradient::Extent::Lengths:
          rx = g.radiusX.Of(w);
          ry = g.circle ? rx : g.radiusY.Of(h);
          break;
        case Gradient::Extent::ClosestSide:
          if (g.circle) rx = ry = std::min(nearX, nearY); else { rx = nearX; ry = nearY; }
          break;
        case Gradient::Extent::FarthestSide:
          if (g.circle) rx = ry = std::max(farX, farY); else { rx = farX; ry = farY; }
          break;
        case Gradient::Extent::ClosestCorner:
          if (g.circle) rx = ry = std::hypot(nearX, nearY); else { rx = nearX * 1.41421356f; ry = nearY * 1.41421356f; }
          break;
        case Gradient::Extent::FarthestCorner:
          if (g.circle) rx = ry = std::hypot(farX, farY); else { rx = farX * 1.41421356f; ry = farY * 1.41421356f; }
          break;
      }
      rx = std::max(rx, 0.001f);
      ry = std::max(ry, 0.001f);
      length = rx;
    } else {
      length = 100;  // (positions are percents of the turn)
      startAngle = g.angle - 90;
    }
    // The stops, as fractions of the line: those with no position are spread between the ones around them, and none goes back.
    const size_t n = g.stops.size();
    std::vector<float> pos(n, std::nanf(""));
    for (size_t i = 0; i < n; ++i) {
      if (g.stops[i].positioned) pos[i] = g.kind == Gradient::Kind::Conic ? g.stops[i].position.percent / 100 : g.stops[i].position.px / length + g.stops[i].position.percent / 100;
    }
    if (std::isnan(pos.front())) pos.front() = 0;
    if (std::isnan(pos.back())) pos.back() = std::max(1.0f, pos[n - 2] == pos[n - 2] ? pos[n - 2] : 1.0f);
    for (size_t i = 1; i < n; ++i) {
      if (!std::isnan(pos[i])) continue;
      size_t j = i;
      while (std::isnan(pos[j])) ++j;
      for (size_t k = i; k < j; ++k) pos[k] = pos[i - 1] + (pos[j] - pos[i - 1]) * static_cast<float>(k - i + 1) / static_cast<float>(j - i + 1);
      i = j;
    }
    for (size_t i = 1; i < n; ++i) pos[i] = std::max(pos[i], pos[i - 1]);
    std::vector<SkColor4f> colors;
    for (const ColorStop& stop : g.stops) colors.push_back(SkColor4f::FromColor(ToSk(stop.color)));
    SkGradient::Interpolation interpolation;
    interpolation.fInPremul = SkGradient::Interpolation::InPremul::kYes;
    float t0 = 0, t1 = 1;
    SkTileMode mode = SkTileMode::kClamp;
    if (g.repeating) {
      t0 = pos.front();
      t1 = pos.back();
      if (t1 - t0 < 1e-5f) return SkShaders::Color(colors.back(), nullptr);
      for (float& p : pos) p = (p - t0) / (t1 - t0);
      mode = SkTileMode::kRepeat;
    }
    const SkGradient gradient(SkGradient::Colors(colors, pos, mode), interpolation);
    if (g.kind == Gradient::Kind::Linear) {
      const SkPoint points[2] = {{start.x() + (end.x() - start.x()) * t0, start.y() + (end.y() - start.y()) * t0}, {start.x() + (end.x() - start.x()) * t1, start.y() + (end.y() - start.y()) * t1}};
      return SkShaders::LinearGradient(points, gradient);
    }
    if (g.kind == Gradient::Kind::Radial) {
      SkMatrix scale = SkMatrix::Translate(cx, cy);
      scale.preScale(1, ry / rx);
      scale.preTranslate(-cx, -cy);
      if (g.repeating && t0 > 0) return SkShaders::TwoPointConicalGradient({cx, cy}, rx * t0, {cx, cy}, rx * t1, gradient, &scale);
      return SkShaders::RadialGradient({cx, cy}, rx * t1, gradient, &scale);
    }
    return SkShaders::SweepGradient({cx, cy}, startAngle, startAngle + 360, gradient);
  }

  void DrawTile(SkCanvas& canvas, Decoded& decoded, const SkRect& destination, bool pixelated) {
    if (destination.width() <= 0 || destination.height() <= 0) return;
    const float scale = std::max(1.0f, canvas.getLocalToDevice().rc(0, 0));
    sk_sp<SkImage> image = At(decoded, static_cast<int>(std::ceil(destination.width() * scale)), static_cast<int>(std::ceil(destination.height() * scale)));
    if (!image) return;
    const SkSamplingOptions sampling = pixelated ? SkSamplingOptions(SkFilterMode::kNearest) : SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear);
    canvas.drawImageRect(image, destination, sampling);
  }

  void DrawLayer(SkCanvas& canvas, const ImageLayer& layer) {
    Decoded* decoded = nullptr;
    if (layer.image && layer.image->bytes) {
      if (canvas.quickReject(ToSk(layer.clip).getBounds())) return;  // (off the screen: not even looked at, let alone decoded)
      decoded = &DecodedOf(layer.image);
      if (decoded->failed) return;
    } else if (!layer.gradient) {
      return;
    }
    const RectF o = layer.origin;
    if (o.width <= 0 || o.height <= 0) return;
    // How large one picture is.
    float w = 0, h = 0;
    const float iw = decoded ? decoded->width : 0, ih = decoded ? decoded->height : 0, ratio = decoded ? decoded->ratio : 0;
    switch (layer.size) {
      case ImageLayer::Size::Cover:
      case ImageLayer::Size::Contain: {
        const float rr = ratio > 0 ? ratio : (o.height > 0 ? o.width / o.height : 1);
        const bool wider = o.width / o.height > rr;  // the area is wider than the picture
        const bool fitWidth = (layer.size == ImageLayer::Size::Contain) ? !wider : wider;
        if (fitWidth) { w = o.width; h = w / rr; } else { h = o.height; w = h * rr; }
        break;
      }
      case ImageLayer::Size::Lengths: {
        const bool autoW = layer.width.automatic, autoH = layer.height.automatic;
        w = autoW ? 0 : layer.width.Of(o.width);
        h = autoH ? 0 : layer.height.Of(o.height);
        if (autoW && autoH) { w = iw; h = ih; }
        else if (autoW) w = ratio > 0 ? h * ratio : iw;
        else if (autoH) h = ratio > 0 ? w / ratio : ih;
        break;
      }
      default:
        w = iw;
        h = ih;
        if (w <= 0 && h <= 0) { w = o.width; h = ratio > 0 ? w / ratio : o.height; }
        else if (w <= 0) w = ratio > 0 ? h * ratio : o.width;
        else if (h <= 0) h = ratio > 0 ? w / ratio : o.height;
        break;
    }
    if (!decoded) {  // (a gradient has no size of its own: it is as large as the area)
      if (w <= 0) w = o.width;
      if (h <= 0) h = o.height;
    }
    if (w <= 0 || h <= 0) return;
    // `round` makes the picture fit a whole number of times, `space` spreads the whole ones.
    float gapX = 0, gapY = 0;
    if (layer.repeatX == Repeat::Round) w = o.width / std::max(1.0f, std::round(o.width / w));
    if (layer.repeatY == Repeat::Round) h = o.height / std::max(1.0f, std::round(o.height / h));
    float x = layer.x.Of(o.width - w), y = layer.y.Of(o.height - h);
    Repeat repeatX = layer.repeatX, repeatY = layer.repeatY;
    if (repeatX == Repeat::Space) {
      const int n = static_cast<int>(std::floor(o.width / w));
      if (n >= 2) { gapX = (o.width - n * w) / (n - 1); x = 0; } else repeatX = Repeat::NoRepeat;
    }
    if (repeatY == Repeat::Space) {
      const int n = static_cast<int>(std::floor(o.height / h));
      if (n >= 2) { gapY = (o.height - n * h) / (n - 1); y = 0; } else repeatY = Repeat::NoRepeat;
    }
    const SkRRect clip = ToSk(layer.clip);
    const SkRect bounds = clip.getBounds();
    const float stepX = w + gapX, stepY = h + gapY;
    // The tiles that are in the area.
    int firstX = 0, lastX = 0, firstY = 0, lastY = 0;
    const float startX = o.x + x, startY = o.y + y;
    if (repeatX != Repeat::NoRepeat) {
      firstX = static_cast<int>(std::floor((bounds.left() - startX) / stepX));
      lastX = static_cast<int>(std::ceil((bounds.right() - startX) / stepX));
    }
    if (repeatY != Repeat::NoRepeat) {
      firstY = static_cast<int>(std::floor((bounds.top() - startY) / stepY));
      lastY = static_cast<int>(std::ceil((bounds.bottom() - startY) / stepY));
    }
    if (static_cast<long>(lastX - firstX + 1) * (lastY - firstY + 1) > 20000) return;
    canvas.save();
    if (clip.isRect()) canvas.clipRect(bounds, true);
    else canvas.clipRRect(clip, true);
    for (int j = firstY; j <= lastY; ++j) {
      for (int i = firstX; i <= lastX; ++i) {
        const SkRect tile = SkRect::MakeXYWH(startX + i * stepX, startY + j * stepY, w, h);
        if (decoded) {
          DrawTile(canvas, *decoded, tile, layer.pixelated);
        } else {
          SkPaint paint;
          paint.setAntiAlias(false);
          paint.setShader(GradientShader(*layer.gradient, tile));
          canvas.drawRect(tile, paint);
        }
      }
    }
    canvas.restore();
  }

  // The current picture of a video, as an image (made again only when the player has moved on).
  struct VideoPicture {
    // The frame the image was made of: held, so that its pixels are there until the GPU has taken them, and so that another is never at its address.
    std::shared_ptr<const media::VideoFrame> frame;
    sk_sp<SkImage> image;
    uint64_t drawn = 0;  // the last of the painter's drawings that showed it
  };
  std::unordered_map<const media::VideoSource*, VideoPicture> videoPictures;
  uint64_t drawings = 0;
  // (A video that is no longer drawn, one that was taken off the page above all (a preview, an advertisement), gives back its last picture and the textures made of it: kept, a
  // feed's every video held a picture of the card's and two textures until the page was closed.)
  void ForgetUnshownVideos() {
    static const bool keep = std::getenv("SOLAR_KEEP_VIDEO_PICTURES") != nullptr;
    if (keep || videoPictures.empty()) return;
    if (std::erase_if(videoPictures, [&](const auto& entry) { return entry.second.drawn + 64 < drawings; })) letGo = true;
  }

  // A frame in planes becomes textures whose colors the GPU makes as it draws; without a GPU (or if that fails) it is drawn from B G R A.
  static sk_sp<SkImage> VideoImage(SkCanvas& canvas, const std::shared_ptr<const media::VideoFrame>& frame) {
    const int w = frame->width, h = frame->height;
    if (frame->format != media::VideoFrame::Format::Bgra && canvas.recordingContext() && frame->pixels.size() == media::VideoFrame::Bytes(frame->format, w, h)) {
      const int cw = (w + 1) / 2, ch = (h + 1) / 2;
      SkYUVColorSpace colors = frame->fullRange ? kJPEG_Full_SkYUVColorSpace : kRec601_Limited_SkYUVColorSpace;
      if (frame->matrix == media::VideoFrame::Matrix::Bt709) colors = frame->fullRange ? kRec709_Full_SkYUVColorSpace : kRec709_Limited_SkYUVColorSpace;
      if (frame->matrix == media::VideoFrame::Matrix::Bt2020) colors = frame->fullRange ? kBT2020_8bit_Full_SkYUVColorSpace : kBT2020_8bit_Limited_SkYUVColorSpace;
      const bool nv12 = frame->format == media::VideoFrame::Format::Nv12;
      const SkYUVAInfo info({w, h}, nv12 ? SkYUVAInfo::PlaneConfig::kY_UV : SkYUVAInfo::PlaneConfig::kY_U_V, SkYUVAInfo::Subsampling::k420, colors);
      const SkImageInfo luma = SkImageInfo::Make(w, h, kGray_8_SkColorType, kOpaque_SkAlphaType), chroma = SkImageInfo::Make(cw, ch, kGray_8_SkColorType, kOpaque_SkAlphaType);
      const uint8_t* y = frame->pixels.data();
      const uint8_t* u = y + static_cast<size_t>(w) * h;
      SkPixmap planes[SkYUVAInfo::kMaxPlanes] = {{luma, y, static_cast<size_t>(w)}, {chroma, u, static_cast<size_t>(cw)}, {chroma, u + static_cast<size_t>(cw) * ch, static_cast<size_t>(cw)}, {}};
      if (nv12) {
        planes[1] = SkPixmap(SkImageInfo::Make(cw, ch, kR8G8_unorm_SkColorType, kOpaque_SkAlphaType), u, static_cast<size_t>(cw) * 2);
        planes[2] = SkPixmap();
      }
      if (sk_sp<SkImage> image = SkImages::TextureFromYUVAPixmaps(canvas.recordingContext(), SkYUVAPixmaps::FromExternalPixmaps(info, planes))) return image;
    }
    const uint8_t* bgra = frame->Bgra();
    if (!bgra) return nullptr;
    auto* keep = new std::shared_ptr<const media::VideoFrame>(frame);
    sk_sp<SkData> data = SkData::MakeWithProc(bgra, media::VideoFrame::Bytes(media::VideoFrame::Format::Bgra, w, h), [](const void*, void* context) { delete static_cast<std::shared_ptr<const media::VideoFrame>*>(context); }, keep);
    return SkImages::RasterFromData(SkImageInfo::Make(w, h, kBGRA_8888_SkColorType, kOpaque_SkAlphaType), data, static_cast<size_t>(w) * 4);
  }


  // The controls of a video that has the attribute (https://html.spec.whatwg.org/multipage/media.html#user-interface): a bar over the bottom of the picture, with play or pause,
  // the position (and what is buffered), the time, the sound with its slider, and full screen. Where each part is, is media/Controls.h's, which the script that takes the
  // clicks (src/web-api/js/media.js) asks for as well.
  sk_sp<SkTypeface> controlsTypeface;
  bool controlsTypefaceTried = false;

  sk_sp<SkTypeface> ControlsTypeface() {
    if (!controlsTypefaceTried) {
      controlsTypefaceTried = true;
      font::Request request;
      request.families = {"system-ui", "sans-serif"};
      request.weight = 400;
      if (std::shared_ptr<font::Face> face = font::Database::System().Match(request)) controlsTypeface = TypefaceOf(face);
    }
    return controlsTypeface;
  }

  static std::string ClockText(double seconds) {
    if (std::isnan(seconds) || std::isinf(seconds) || seconds < 0) return "0:00";
    const long total = static_cast<long>(seconds);
    char buffer[32];
    if (total >= 3600) std::snprintf(buffer, sizeof buffer, "%ld:%02ld:%02ld", total / 3600, (total / 60) % 60, total % 60);
    else std::snprintf(buffer, sizeof buffer, "%ld:%02ld", total / 60, total % 60);
    return buffer;
  }

  void DrawControls(SkCanvas& canvas, const SkRect& box, const media::PlayerState& state) {
    const media::ControlsLayout layout = media::LayoutControls(box.width(), box.height());
    if (!layout.any) return;
    if (state.playing && !state.controlsVisible) return;
    const float left = box.left(), bottom = box.bottom(), top = bottom - layout.bar, cy = top + layout.bar / 2;
    // A shade that rises from the picture: the bar is on it.
    {
      const float shade = std::min(box.height(), layout.bar + 36);
      SkPaint paint;
      const SkColor4f colors[] = {{0, 0, 0, 0}, {0, 0, 0, 0.72f}};
      const float positions[] = {0, 1};
      const SkPoint points[] = {{0, bottom - shade}, {0, bottom}};
      const SkGradient gradient(SkGradient::Colors(SkSpan<const SkColor4f>(colors), SkSpan<const float>(positions), SkTileMode::kClamp), SkGradient::Interpolation());
      paint.setShader(SkShaders::LinearGradient(points, gradient));
      canvas.drawRect(SkRect::MakeLTRB(left, bottom - shade, box.right(), bottom), paint);
    }
    SkPaint white;
    white.setAntiAlias(true);
    white.setColor(SK_ColorWHITE);
    SkPaint stroke = white;
    stroke.setStyle(SkPaint::kStroke_Style);
    stroke.setStrokeWidth(2);
    stroke.setStrokeCap(SkPaint::kRound_Cap);
    stroke.setStrokeJoin(SkPaint::kRound_Join);
    SkPaint fill = white;
    fill.setStyle(SkPaint::kStrokeAndFill_Style);
    fill.setStrokeWidth(2);
    fill.setStrokeJoin(SkPaint::kRound_Join);

    // Play, or pause.
    if (layout.play.shown) {
      const float x = left + (layout.play.from + layout.play.to) / 2;
      if (state.playing) {
        canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x - 7, cy - 8, 5, 16), 1.5f, 1.5f), white);
        canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x + 2, cy - 8, 5, 16), 1.5f, 1.5f), white);
      } else {
        SkPathBuilder triangle;
        triangle.moveTo(x - 5, cy - 8).lineTo(x - 5, cy + 8).lineTo(x + 8, cy).close();
        canvas.drawPath(triangle.detach(), fill);
      }
    }
    // The position: the track, what is buffered on it, what is played, and the thumb.
    if (layout.progress.shown) {
      const float from = left + layout.progress.from, to = left + layout.progress.to, width = to - from;
      SkPaint track;
      track.setAntiAlias(true);
      track.setColor(SkColorSetARGB(80, 255, 255, 255));
      canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(from, cy - 1.5f, width, 3), 1.5f, 1.5f), track);
      const double duration = state.duration;
      float played = from;
      if (!std::isnan(duration) && duration > 0 && !std::isinf(duration)) {
        SkPaint buffered;
        buffered.setAntiAlias(true);
        buffered.setColor(SkColorSetARGB(130, 255, 255, 255));
        for (const media::TimeRange& range : state.buffered) {
          const float a = from + width * static_cast<float>(std::clamp(range.start / duration, 0.0, 1.0)), b = from + width * static_cast<float>(std::clamp(range.end / duration, 0.0, 1.0));
          if (b > a) canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(a, cy - 1.5f, b, cy + 1.5f), 1.5f, 1.5f), buffered);
        }
        played = from + width * static_cast<float>(std::clamp(state.currentTime / duration, 0.0, 1.0));
        if (played > from) canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(from, cy - 1.5f, played, cy + 1.5f), 1.5f, 1.5f), white);
      }
      canvas.drawCircle(played, cy, 6.5f, white);
    }
    // The time: what is played, in white, and "/ the whole" in grey, to the right of the position.
    if (layout.time.shown) {
      if (sk_sp<SkTypeface> typeface = ControlsTypeface()) {
        SkFont font(typeface, 13);
        font.setEdging(SkFont::Edging::kAntiAlias);
        font.setSubpixel(true);
        const std::string played = ClockText(state.currentTime), whole = " / " + ClockText(state.duration);
        const float wholeWidth = font.measureText(whole.data(), whole.size(), SkTextEncoding::kUTF8), playedWidth = font.measureText(played.data(), played.size(), SkTextEncoding::kUTF8);
        const float x = left + layout.time.to - wholeWidth - playedWidth, y = cy + 4.5f;
        SkPaint shadow;
        shadow.setColor(SkColorSetARGB(110, 0, 0, 0));
        canvas.drawSimpleText(played.data(), played.size(), SkTextEncoding::kUTF8, x + 0.5f, y + 1, font, shadow);
        canvas.drawSimpleText(whole.data(), whole.size(), SkTextEncoding::kUTF8, x + playedWidth + 0.5f, y + 1, font, shadow);
        canvas.drawSimpleText(played.data(), played.size(), SkTextEncoding::kUTF8, x, y, font, white);
        SkPaint grey = white;
        grey.setColor(SkColorSetARGB(190, 255, 255, 255));
        canvas.drawSimpleText(whole.data(), whole.size(), SkTextEncoding::kUTF8, x + playedWidth, y, font, grey);
      }
    }
    // The sound: a speaker with waves (crossed out when it is off), and the slider.
    if (layout.mute.shown) {
      const float sx = left + (layout.mute.from + layout.mute.to) / 2 - 9;
      SkPathBuilder speaker;
      speaker.moveTo(sx, cy - 3.5f).lineTo(sx + 4.5f, cy - 3.5f).lineTo(sx + 10, cy - 8).lineTo(sx + 10, cy + 8).lineTo(sx + 4.5f, cy + 3.5f).lineTo(sx, cy + 3.5f).close();
      canvas.drawPath(speaker.detach(), fill);
      const bool off = state.muted || state.volume <= 0;
      if (off) {
        canvas.drawLine(sx + 13, cy - 4, sx + 19, cy + 4, stroke);
        canvas.drawLine(sx + 19, cy - 4, sx + 13, cy + 4, stroke);
      } else {
        canvas.drawArc(SkRect::MakeLTRB(sx + 7, cy - 5, sx + 17, cy + 5), -55, 110, false, stroke);
        if (state.volume > 0.45) canvas.drawArc(SkRect::MakeLTRB(sx + 5, cy - 9, sx + 21, cy + 9), -55, 110, false, stroke);
      }
    }
    if (layout.slider.shown) {
      const float from = left + layout.slider.from, width = layout.slider.to - layout.slider.from;
      const float volume = state.muted ? 0.f : static_cast<float>(std::clamp(state.volume, 0.0, 1.0));
      SkPaint track;
      track.setAntiAlias(true);
      track.setColor(SkColorSetARGB(80, 255, 255, 255));
      canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(from, cy - 1.5f, width, 3), 1.5f, 1.5f), track);
      if (volume > 0) canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(from, cy - 1.5f, width * volume, 3), 1.5f, 1.5f), white);
      canvas.drawCircle(from + width * volume, cy, 6, white);
    }
    // Picture-in-picture: a screen with a small one in its corner.
    if (layout.pip.shown) {
      const float x = left + (layout.pip.from + layout.pip.to) / 2;
      canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(x - 10, cy - 7.5f, x + 10, cy + 7.5f), 2, 2), stroke);
      canvas.drawRect(SkRect::MakeLTRB(x - 1, cy - 0.5f, x + 7, cy + 4.5f), white);
    }
    // Full screen: four corners, pointing out (or in, when it is on).
    if (layout.fullscreen.shown) {
      const float x = left + (layout.fullscreen.from + layout.fullscreen.to) / 2, h = 8;
      SkPathBuilder corners;
      if (!state.fullscreen) {
        corners.moveTo(x - h, cy - 2).lineTo(x - h, cy - h).lineTo(x - 2, cy - h);
        corners.moveTo(x + 2, cy - h).lineTo(x + h, cy - h).lineTo(x + h, cy - 2);
        corners.moveTo(x + h, cy + 2).lineTo(x + h, cy + h).lineTo(x + 2, cy + h);
        corners.moveTo(x - 2, cy + h).lineTo(x - h, cy + h).lineTo(x - h, cy + 2);
      } else {
        corners.moveTo(x - h, cy - 3).lineTo(x - 3, cy - 3).lineTo(x - 3, cy - h);
        corners.moveTo(x + 3, cy - h).lineTo(x + 3, cy - 3).lineTo(x + h, cy - 3);
        corners.moveTo(x + h, cy + 3).lineTo(x + 3, cy + 3).lineTo(x + 3, cy + h);
        corners.moveTo(x - 3, cy + h).lineTo(x - 3, cy + 3).lineTo(x - h, cy + 3);
      }
      canvas.drawPath(corners.detach(), stroke);
    }
  }

  // Where a video was that is in the picture-in-picture window: dark, with the window's sign and what happened.
  void DrawElsewhere(SkCanvas& canvas, const SkRect& box) {
    SkPaint back;
    back.setColor(SkColorSetRGB(13, 13, 14));
    canvas.drawRect(box, back);
    const float cx = box.centerX(), cy = box.centerY(), sign = std::clamp(std::min(box.width(), box.height()) / 5, 20.f, 72.f);
    SkPaint line;
    line.setAntiAlias(true);
    line.setColor(SkColorSetRGB(235, 235, 238));
    line.setStyle(SkPaint::kStroke_Style);
    line.setStrokeWidth(std::max(2.f, sign / 14));
    line.setStrokeCap(SkPaint::kRound_Cap);
    const float top = cy - sign * 0.75f;
    canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(cx - sign / 2, top, sign, sign * 0.75f), sign / 10, sign / 10), line);
    SkPaint fill = line;
    fill.setStyle(SkPaint::kFill_Style);
    canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(cx + sign * 0.05f, top + sign * 0.36f, sign * 0.36f, sign * 0.28f), 2, 2), fill);
    sk_sp<SkTypeface> typeface = ControlsTypeface();
    if (!typeface || box.width() < 120) return;
    SkFont font(typeface, 14);
    font.setEdging(SkFont::Edging::kAntiAlias);
    // (In one line where it fits, else in two.)
    std::vector<std::string> lines = {"This video is playing in Picture-in-Picture mode."};
    if (font.measureText(lines[0].data(), lines[0].size(), SkTextEncoding::kUTF8) > box.width() - 16) lines = {"This video is playing in", "Picture-in-Picture mode."};
    float baseline = cy + 28;
    for (const std::string& text : lines) {
      const float width = font.measureText(text.data(), text.size(), SkTextEncoding::kUTF8);
      canvas.drawSimpleText(text.data(), text.size(), SkTextEncoding::kUTF8, cx - width / 2, baseline, font, fill);
      baseline += 19;
    }
  }

  // The captions of a video: white lines on a dark band, at the bottom, above the controls when they are there.
  void DrawCaptions(SkCanvas& canvas, const SkRect& box, const std::string& text, bool controls, bool controlsShown) {
    sk_sp<SkTypeface> typeface = ControlsTypeface();
    if (text.empty() || !typeface || box.width() < 40 || box.height() < 30) return;
    const float size = std::clamp(box.height() / 18.0f, 12.0f, 32.0f);
    SkFont font(typeface, size);
    font.setEdging(SkFont::Edging::kAntiAlias);
    std::vector<std::string> lines;
    size_t at = 0;
    while (at <= text.size()) {
      size_t end = text.find('\n', at);
      if (end == std::string::npos) end = text.size();
      if (end > at) lines.push_back(text.substr(at, end - at));
      at = end + 1;
    }
    if (lines.empty()) return;
    const float lineHeight = size * 1.25f;
    float bottom = box.bottom() - std::max(12.0f, box.height() * 0.05f) - (controls && controlsShown ? 48.0f : 0.0f);
    SkPaint back, white;
    back.setColor(SkColorSetARGB(204, 0, 0, 0));
    white.setAntiAlias(true);
    white.setColor(SK_ColorWHITE);
    for (size_t i = lines.size(); i-- > 0;) {
      const float width = font.measureText(lines[i].data(), lines[i].size(), SkTextEncoding::kUTF8);
      const float x = box.centerX() - width / 2, base = bottom - size * 0.25f;
      canvas.drawRect(SkRect::MakeLTRB(x - size * 0.3f, bottom - lineHeight, x + width + size * 0.3f, bottom), back);
      canvas.drawSimpleText(lines[i].data(), lines[i].size(), SkTextEncoding::kUTF8, x, base, font, white);
      bottom -= lineHeight;
    }
  }

  void DrawVideoItem(SkCanvas& canvas, const DrawVideo& item) {
    const SkRRect clip = ToSk(item.clip);
    const SkRect box = clip.getBounds();
    if (box.width() <= 0 || box.height() <= 0) return;
    if (item.elsewhere) {
      DrawElsewhere(canvas, box);
      return;
    }
    std::shared_ptr<const media::VideoFrame> frame = item.player ? item.player->Frame() : nullptr;
    if (!frame || frame->width <= 0 || frame->height <= 0) {
      if (item.poster) {
        DrawImage poster;
        poster.image = item.poster;
        poster.clip = item.clip;
        poster.fit = item.fit;
        poster.x = item.x;
        poster.y = item.y;
        DrawElementImage(canvas, poster);
      }
      if (item.controls && item.player) DrawControls(canvas, box, item.player->State());
      DrawCaptions(canvas, box, item.captions, item.controls, true);
      return;
    }
    VideoPicture& picture = videoPictures[item.player.get()];
    picture.drawn = drawings;
    if (!picture.image || picture.frame != frame) {
      picture.image = VideoImage(canvas, frame);
      picture.frame = frame;
    }
    if (!picture.image) return;
    const float iw = static_cast<float>(frame->width), ih = static_cast<float>(frame->height);
    // (The picture is shown as wide as it is meant to be: the displayed size of the video, not the pixel count.)
    float dw = iw, dh = ih;
    const media::PlayerState state = item.player->State();
    if (state.videoWidth > 0 && state.videoHeight > 0) {
      dw = static_cast<float>(state.videoWidth);
      dh = static_cast<float>(state.videoHeight);
    }
    float w = box.width(), h = box.height();
    const float contain = std::min(box.width() / dw, box.height() / dh), cover = std::max(box.width() / dw, box.height() / dh);
    switch (item.fit) {
      case ObjectFit::Contain: w = dw * contain; h = dh * contain; break;
      case ObjectFit::Cover: w = dw * cover; h = dh * cover; break;
      case ObjectFit::None: w = dw; h = dh; break;
      case ObjectFit::ScaleDown: w = dw * std::min(1.0f, contain); h = dh * std::min(1.0f, contain); break;
      default: break;
    }
    const float x = box.left() + item.x.Of(box.width() - w), y = box.top() + item.y.Of(box.height() - h);
    canvas.save();
    if (clip.isRect()) canvas.clipRect(box, true);
    else canvas.clipRRect(clip, true);
    SkPaint black;
    black.setColor(SK_ColorBLACK);
    canvas.drawRect(box, black);
    canvas.drawImageRect(picture.image, SkRect::MakeXYWH(x, y, w, h), SkSamplingOptions(SkFilterMode::kLinear), nullptr);
    canvas.restore();
    if (item.controls) DrawControls(canvas, box, state);
    DrawCaptions(canvas, box, item.captions, item.controls, !state.playing || state.controlsVisible);
  }

  // A canvas: the picture that was last made of it, fitted into the box.
  void DrawCanvasItem(SkCanvas& canvas, const DrawCanvas& item) {
    if (!item.surface) return;
    sk_sp<SkImage> image = item.surface->Latest();
    if (!image) return;
    const SkRRect clip = ToSk(item.clip);
    const SkRect box = clip.getBounds();
    if (box.width() <= 0 || box.height() <= 0) return;
    const float iw = static_cast<float>(image->width()), ih = static_cast<float>(image->height());
    if (iw <= 0 || ih <= 0) return;
    float w = box.width(), h = box.height();
    const float contain = std::min(box.width() / iw, box.height() / ih), cover = std::max(box.width() / iw, box.height() / ih);
    switch (item.fit) {
      case ObjectFit::Contain: w = iw * contain; h = ih * contain; break;
      case ObjectFit::Cover: w = iw * cover; h = ih * cover; break;
      case ObjectFit::None: w = iw; h = ih; break;
      case ObjectFit::ScaleDown: w = iw * std::min(1.0f, contain); h = ih * std::min(1.0f, contain); break;
      default: break;
    }
    const float x = box.left() + item.x.Of(box.width() - w), y = box.top() + item.y.Of(box.height() - h);
    canvas.save();
    if (clip.isRect()) canvas.clipRect(box, true);
    else canvas.clipRRect(clip, true);
    canvas.drawImageRect(image, SkRect::MakeXYWH(x, y, w, h), item.pixelated ? SkSamplingOptions(SkFilterMode::kNearest) : SkSamplingOptions(SkFilterMode::kLinear), nullptr);
    canvas.restore();
  }

  void DrawElementImage(SkCanvas& canvas, const DrawImage& item) {
    if (!item.image || !item.image->bytes) return;
    if (canvas.quickReject(ToSk(item.clip).getBounds())) return;  // (off the screen: not even looked at, let alone decoded)
    Decoded& decoded = DecodedOf(item.image);
    if (decoded.failed) return;
    const SkRRect clip = ToSk(item.clip);
    const SkRect box = clip.getBounds();
    if (box.width() <= 0 || box.height() <= 0) return;
    float iw = decoded.width, ih = decoded.height;
    if (iw <= 0 || ih <= 0) {
      iw = box.width();
      ih = decoded.ratio > 0 ? iw / decoded.ratio : box.height();
    }
    float w = box.width(), h = box.height();
    const float contain = std::min(box.width() / iw, box.height() / ih), cover = std::max(box.width() / iw, box.height() / ih);
    switch (item.fit) {
      case ObjectFit::Contain: w = iw * contain; h = ih * contain; break;
      case ObjectFit::Cover: w = iw * cover; h = ih * cover; break;
      case ObjectFit::None: w = iw; h = ih; break;
      case ObjectFit::ScaleDown: w = iw * std::min(1.0f, contain); h = ih * std::min(1.0f, contain); break;
      default: break;
    }
    const float x = box.left() + item.x.Of(box.width() - w), y = box.top() + item.y.Of(box.height() - h);
    canvas.save();
    if (clip.isRect()) canvas.clipRect(box, true);
    else canvas.clipRRect(clip, true);
    DrawTile(canvas, decoded, SkRect::MakeXYWH(x, y, w, h), item.pixelated);
    canvas.restore();
  }

  sk_sp<SkTypeface> TypefaceOf(const std::shared_ptr<font::Face>& face) {
    const auto found = typefaces.find(face.get());
    if (found != typefaces.end()) return found->second.typeface;
    sk_sp<SkTypeface> typeface;
    const std::string_view bytes = face->FileData();
    if (!bytes.empty()) {
      sk_sp<SkData> data = SkData::MakeWithoutCopy(bytes.data(), bytes.size());
      typeface = manager->makeFromData(data, static_cast<int>(face->Index()));
      if (typeface && !face->Variations().empty()) {
        std::vector<SkFontArguments::VariationPosition::Coordinate> coordinates;
        for (const font::Face::Axis& axis : face->Variations()) {
          if (axis.tag.size() != 4) continue;
          const SkFourByteTag tag = SkSetFourByteTag(axis.tag[0], axis.tag[1], axis.tag[2], axis.tag[3]);
          coordinates.push_back({tag, static_cast<float>(axis.value)});
        }
        SkFontArguments arguments;
        arguments.setVariationDesignPosition({coordinates.data(), static_cast<int>(coordinates.size())});
        if (sk_sp<SkTypeface> varied = typeface->makeClone(arguments)) typeface = varied;
      }
    }
    typefaces[face.get()] = {face, typeface};
    return typeface;
  }
};

bool SkiaPainter::TakeLetGo() { return std::exchange(impl_->letGo, false); }

void SkiaPainter::Held(size_t& pictures, size_t& decodedBytes, size_t& encodedBytes) const {
  pictures = decodedBytes = encodedBytes = 0;
  for (const auto& [data, decoded] : impl_->images) {
    ++pictures;
    if (decoded.source && decoded.source->bytes) encodedBytes += decoded.source->bytes->size();
    // (A picture decoded lazily has its pixels in Skia's cache, which is counted there; one decoded here, as its bytes.)
    if (decoded.raster && !decoded.raster->isLazyGenerated()) decodedBytes += decoded.raster->imageInfo().computeMinByteSize();
    for (const auto& [size, image] : decoded.rendered) if (image) decodedBytes += image->imageInfo().computeMinByteSize();
    for (const auto& [sample, image] : decoded.sampled) if (image) decodedBytes += image->imageInfo().computeMinByteSize();
  }
}

void SkiaPainter::Forget() {
  impl_->images.clear();
  impl_->sampledBytes = 0;
  impl_->typefaces.clear();
}

SkiaPainter::SkiaPainter() : impl_(std::make_unique<Impl>()) {}
SkiaPainter::~SkiaPainter() = default;

namespace {

// The rounded rectangle moved in on each side by its own amount (negative: out); a corner radius shrinks with the sides it touches.
SkRRect InsetEach(const SkRRect& r, float top, float right, float bottom, float left) {
  const SkRect rect = r.rect();
  SkRect moved = SkRect::MakeLTRB(rect.left() + left, rect.top() + top, rect.right() - right, rect.bottom() - bottom);
  if (moved.right() < moved.left()) moved.fLeft = moved.fRight = (moved.left() + moved.right()) / 2;
  if (moved.bottom() < moved.top()) moved.fTop = moved.fBottom = (moved.top() + moved.bottom()) / 2;
  const auto shrink = [](SkVector v, float dx, float dy) { return SkVector{std::max(0.f, v.fX - dx), std::max(0.f, v.fY - dy)}; };
  SkVector radii[4] = {shrink(r.radii(SkRRect::kUpperLeft_Corner), left, top), shrink(r.radii(SkRRect::kUpperRight_Corner), right, top),
                       shrink(r.radii(SkRRect::kLowerRight_Corner), right, bottom), shrink(r.radii(SkRRect::kLowerLeft_Corner), left, bottom)};
  SkRRect out;
  out.setRectRadii(moved, radii);
  return out;
}

SkColor Shade(const Color& c, bool dark) {
  if (!dark) return ToSk(c);
  return SkColorSetARGB(c.a, c.r / 3, c.g / 3, c.b / 3);
}

// A side of a border: the part of the ring between the outer and the inner edge that is toward that side, cut along the diagonals of the corners.
void DrawBorderSide(SkCanvas& canvas, const DrawBorder& b, int side, const SkRRect& outer, const SkRRect& inner) {
  const Color color = b.colors[side];
  const LineStyle style = b.styles[side];
  const float w = b.widths[side];
  if (w <= 0 || style == LineStyle::None || style == LineStyle::Hidden || color.Transparent()) return;
  const SkRect o = outer.rect(), i = inner.rect();
  SkPathBuilder region;
  switch (side) {
    case 0: region.moveTo(o.left(), o.top()).lineTo(o.right(), o.top()).lineTo(i.right(), i.top()).lineTo(i.left(), i.top()).close(); break;
    case 1: region.moveTo(o.right(), o.top()).lineTo(o.right(), o.bottom()).lineTo(i.right(), i.bottom()).lineTo(i.right(), i.top()).close(); break;
    case 2: region.moveTo(o.right(), o.bottom()).lineTo(o.left(), o.bottom()).lineTo(i.left(), i.bottom()).lineTo(i.right(), i.bottom()).close(); break;
    default: region.moveTo(o.left(), o.bottom()).lineTo(o.left(), o.top()).lineTo(i.left(), i.top()).lineTo(i.left(), i.bottom()).close(); break;
  }
  const float tw = b.widths[0], rw = b.widths[1], bw = b.widths[2], lw = b.widths[3];
  SkPaint paint;
  paint.setAntiAlias(true);
  paint.setColor(ToSk(color));
  canvas.save();
  canvas.clipPath(region.detach(), true);
  const auto ring = [&](const SkRRect& a, const SkRRect& c, SkColor fill) {
    paint.setColor(fill);
    canvas.drawDRRect(a, c, paint);
  };
  const bool topLeft = side == 0 || side == 3;
  switch (style) {
    case LineStyle::Dotted:
    case LineStyle::Dashed: {
      const SkRRect mid = InsetEach(outer, tw / 2, rw / 2, bw / 2, lw / 2);
      SkPathBuilder pathBuilder;
      pathBuilder.addRRect(mid);
      const SkPath path = pathBuilder.detach();
      const bool dots = style == LineStyle::Dotted;
      const float on = dots ? 0.001f : std::max(2 * w, 3.f), off = dots ? w : std::max(w, 2.f);
      const float dash[2] = {on, dots ? w : off};
      paint.setStyle(SkPaint::kStroke_Style);
      paint.setStrokeWidth(w);
      if (dots) paint.setStrokeCap(SkPaint::kRound_Cap);
      // Whole dashes along the side: the interval is stretched to fit when the side is straight.
      const float length = side % 2 == 0 ? o.width() : o.height();
      const float period = dash[0] + dash[1];
      const float count = std::max(1.f, std::round(length / period));
      const float scale = length / (count * period);
      const float scaled[2] = {dash[0] * scale, dash[1] * scale};
      paint.setPathEffect(SkDashPathEffect::Make(scaled, 0));
      canvas.drawPath(path, paint);
      break;
    }
    case LineStyle::Double: {
      if (w < 3) {
        ring(outer, inner, ToSk(color));
        break;
      }
      const float t = w / 3;
      ring(outer, InsetEach(outer, tw > 0 ? t : 0, rw > 0 ? t : 0, bw > 0 ? t : 0, lw > 0 ? t : 0), ToSk(color));
      ring(InsetEach(inner, tw > 0 ? -t : 0, rw > 0 ? -t : 0, bw > 0 ? -t : 0, lw > 0 ? -t : 0), inner, ToSk(color));
      break;
    }
    case LineStyle::Groove:
    case LineStyle::Ridge:
    case LineStyle::Inset:
    case LineStyle::Outset: {
      const bool inward = style == LineStyle::Groove || style == LineStyle::Inset;
      if (style == LineStyle::Inset || style == LineStyle::Outset) {
        ring(outer, inner, Shade(color, topLeft == inward));
      } else {
        const SkRRect mid = InsetEach(outer, tw / 2, rw / 2, bw / 2, lw / 2);
        ring(outer, mid, Shade(color, topLeft == inward));
        ring(mid, inner, Shade(color, topLeft != inward));
      }
      break;
    }
    default: ring(outer, inner, ToSk(color)); break;
  }
  canvas.restore();
}

// Where the items of each layer of opacity draw, in the coordinates the layer is made in: a layer is made no larger than that (without it each is of the whole
// picture, however small what is in it, and a page with a few half-seen boxes took tens of milliseconds a frame), and one that is out of the picture is not drawn at all.
struct LayerExtent {
  SkRect bounds = SkRect::MakeEmpty();
  bool known = false;  // false: what is in it may draw anywhere (a filter, a mask, a matrix that is not of the plane, something that moves with the scroll)
  size_t end = 0;      // the PopLayer of it
};

std::vector<LayerExtent> LayerExtents(const DisplayList& list) {
  struct Open {
    size_t item;  // the PushLayer
    SkRect bounds;
    bool known;
    size_t matrices;  // how many there were when it was made
  };
  std::vector<LayerExtent> out;
  std::vector<Open> open;
  std::vector<SkMatrix> matrices{SkMatrix::I()};  // of each transform, clip, mask and layer there is, which are popped in turn
  const auto rectOf = [](const RectF& r) { return SkRect::MakeXYWH(r.x, r.y, r.width, r.height); };
  const auto unknown = [&] {
    for (Open& layer : open) layer.known = false;
  };
  const auto add = [&](SkRect local) {
    if (open.empty()) return;
    local.outset(2, 2);  // (room for the edges that are smoothed)
    SkRect moved;
    matrices.back().mapRect(&moved, local);
    open.back().bounds.join(moved);
  };
  for (size_t i = 0; i < list.items.size(); ++i) {
    const Item& item = list.items[i];
    if (const auto* layer = std::get_if<PushLayer>(&item)) {
      if (out.empty()) out.resize(list.items.size());
      if (!layer->filter.empty()) unknown();
      open.push_back({i, SkRect::MakeEmpty(), layer->filter.empty(), matrices.size()});
      matrices.push_back(SkMatrix::I());  // (what is in the layer is measured in the coordinates it is made in)
    } else if (std::holds_alternative<PushClip>(item)) {
      matrices.push_back(matrices.back());
    } else if (const auto* transform = std::get_if<PushTransform>(&item)) {
      const float* m = transform->matrix.m;
      SkMatrix next = matrices.back();
      if (transform->followsScroll || transform->sticky.valid || m[2] != 0 || m[3] != 0 || m[6] != 0 || m[7] != 0) unknown();
      else next.preConcat(SkMatrix::MakeAll(m[0], m[4], m[12], m[1], m[5], m[13], 0, 0, 1));
      matrices.push_back(next);
    } else if (std::holds_alternative<PushMask>(item)) {
      unknown();
      matrices.push_back(matrices.back());
    } else if (std::holds_alternative<PopClip>(item) || std::holds_alternative<PopTransform>(item) || std::holds_alternative<PopMask>(item)) {
      if (matrices.size() > 1) matrices.pop_back();
    } else if (std::holds_alternative<PopLayer>(item)) {
      if (open.empty()) continue;
      const Open done = open.back();
      open.pop_back();
      matrices.resize(done.matrices);
      out[done.item] = {done.bounds, done.known, i};
      if (!done.known) unknown();
      else add(done.bounds);
    } else if (open.empty()) {
      continue;
    } else if (const auto* fill = std::get_if<FillRoundedRect>(&item)) {
      add(rectOf(fill->rect.rect));
    } else if (const auto* border = std::get_if<DrawBorder>(&item)) {
      add(rectOf(border->outer.rect));
    } else if (const auto* glyphs = std::get_if<DrawGlyphs>(&item)) {
      float left = 0, right = 0, top = 0, bottom = 0;
      for (size_t k = 0; k + 1 < glyphs->offsets.size(); k += 2) {
        left = std::min(left, glyphs->offsets[k]);
        right = std::max(right, glyphs->offsets[k]);
        top = std::min(top, glyphs->offsets[k + 1]);
        bottom = std::max(bottom, glyphs->offsets[k + 1]);
      }
      // (A glyph reaches past where it is put: two sizes of the font are allowed on every side.)
      const float room = glyphs->size * 2;
      const SkRect run = SkRect::MakeLTRB(glyphs->x + left - room, glyphs->y + top - room, glyphs->x + right + room, glyphs->y + bottom + room);
      add(run);
      for (const Shadow& shadow : glyphs->shadows) add(run.makeOffset(shadow.dx, shadow.dy).makeOutset(shadow.blur * 2, shadow.blur * 2));
    } else if (const auto* box = std::get_if<DrawBoxShadow>(&item)) {
      SkRect shape = rectOf(box->shape.rect);
      const float reach = box->shadow.blur * 2 + std::fabs(box->shadow.spread);
      if (!box->shadow.inset) shape = shape.makeOffset(box->shadow.dx, box->shadow.dy).makeOutset(reach, reach);
      add(shape);
    } else if (const auto* outline = std::get_if<DrawOutline>(&item)) {
      const float reach = std::max(0.0f, outline->offset + outline->width);
      add(rectOf(outline->shape.rect).makeOutset(reach, reach));
    } else if (const auto* image = std::get_if<DrawImage>(&item)) {
      add(rectOf(image->clip.rect));
    } else if (const auto* background = std::get_if<DrawImageLayer>(&item)) {
      add(rectOf(background->layer.clip.rect));
    } else if (const auto* video = std::get_if<DrawVideo>(&item)) {
      add(rectOf(video->clip.rect));
    } else if (const auto* canvas = std::get_if<DrawCanvas>(&item)) {
      add(rectOf(canvas->clip.rect));
    }
  }
  return out;
}

}  // namespace

void SkiaPainter::Draw(const DisplayList& list, SkCanvas& canvas) { Draw(list, canvas, list.scrollX, list.scrollY); }

void SkiaPainter::Draw(const DisplayList& list, SkCanvas& canvas, double scrollX, double scrollY) {
  ++impl_->drawings;
  impl_->ForgetUnshownVideos();
  impl_->ForgetReleasedImages();
  if (impl_->images.size() > 700) {
    impl_->images.clear();
    impl_->sampledBytes = 0;
  }
  // The document is moved by how far the viewport is scrolled.
  canvas.save();
  canvas.translate(static_cast<float>(-scrollX), static_cast<float>(-scrollY));
  struct Restore {
    SkCanvas& canvas;
    ~Restore() { canvas.restore(); }
  } restore{canvas};
  const std::vector<LayerExtent> extents = LayerExtents(list);  // (empty where there is no layer)
  for (size_t at = 0; at < list.items.size(); ++at) {
    const Item& item = list.items[at];
    if (const auto* fill = std::get_if<FillRoundedRect>(&item)) {
      SkPaint paint;
      paint.setAntiAlias(true);
      paint.setColor(ToSk(fill->color));
      if (fill->rect.Rounded()) canvas.drawRRect(ToSk(fill->rect), paint);
      else canvas.drawRect(SkRect::MakeXYWH(fill->rect.rect.x, fill->rect.rect.y, fill->rect.rect.width, fill->rect.rect.height), paint);
    } else if (const auto* border = std::get_if<DrawBorder>(&item)) {
      const SkRRect outer = ToSk(border->outer), inner = ToSk(border->inner);
      // The same on every side: one ring.
      bool same = true;
      for (int i = 1; i < 4; ++i) {
        same = same && border->widths[i] == border->widths[0] && border->styles[i] == border->styles[0] && border->colors[i].r == border->colors[0].r &&
               border->colors[i].g == border->colors[0].g && border->colors[i].b == border->colors[0].b && border->colors[i].a == border->colors[0].a;
      }
      if (same) {
        if (border->widths[0] > 0 && border->styles[0] == LineStyle::Solid && !border->colors[0].Transparent()) {
          SkPaint paint;
          paint.setAntiAlias(true);
          paint.setColor(ToSk(border->colors[0]));
          canvas.drawDRRect(outer, inner, paint);
        } else {
          for (int side = 0; side < 4; ++side) DrawBorderSide(canvas, *border, side, outer, inner);
        }
      } else {
        for (int side = 0; side < 4; ++side) DrawBorderSide(canvas, *border, side, outer, inner);
      }
    } else if (const auto* glyphs = std::get_if<DrawGlyphs>(&item)) {
      if (glyphs->glyphs.empty() || !glyphs->face) continue;
      sk_sp<SkTypeface> typeface = impl_->TypefaceOf(glyphs->face);
      if (!typeface) continue;
      SkFont font(typeface, glyphs->size);
      font.setEdging(SkFont::Edging::kAntiAlias);
      font.setSubpixel(true);
      font.setHinting(SkFontHinting::kNone);
      SkTextBlobBuilder builder;
      const size_t count = glyphs->glyphs.size();
      const SkTextBlobBuilder::RunBuffer& run = builder.allocRunPos(font, static_cast<int>(count));
      for (size_t i = 0; i < count; ++i) {
        run.glyphs[i] = static_cast<SkGlyphID>(std::min<uint32_t>(glyphs->glyphs[i], 0xFFFF));
        run.pos[2 * i] = glyphs->offsets[2 * i];
        run.pos[2 * i + 1] = glyphs->offsets[2 * i + 1];
      }
      sk_sp<SkTextBlob> blob = builder.make();
      if (!blob) continue;
      // The first shadow is the top one: they are drawn from the last.
      for (size_t i = glyphs->shadows.size(); i-- > 0;) {
        const Shadow& shadow = glyphs->shadows[i];
        if (shadow.color.Transparent()) continue;
        SkPaint under;
        under.setAntiAlias(true);
        under.setColor(ToSk(shadow.color));
        under.setMaskFilter(BlurOf(shadow.blur));
        canvas.drawTextBlob(blob, glyphs->x + shadow.dx, glyphs->y + shadow.dy, under);
      }
      SkPaint paint;
      paint.setAntiAlias(true);
      paint.setColor(ToSk(glyphs->color));
      canvas.drawTextBlob(blob, glyphs->x, glyphs->y, paint);
    } else if (const auto* clip = std::get_if<PushClip>(&item)) {
      canvas.save();
      if (clip->rect.Rounded()) canvas.clipRRect(ToSk(clip->rect), true);
      else canvas.clipRect(SkRect::MakeXYWH(clip->rect.rect.x, clip->rect.rect.y, clip->rect.rect.width, clip->rect.rect.height), true);
    } else if (std::holds_alternative<PopClip>(item) || std::holds_alternative<PopLayer>(item) || std::holds_alternative<PopTransform>(item)) {
      canvas.restore();
    } else if (const auto* box = std::get_if<DrawBoxShadow>(&item)) {
      const SkRRect shape = ToSk(box->shape);
      const Shadow& shadow = box->shadow;
      SkPaint paint;
      paint.setAntiAlias(true);
      paint.setColor(ToSk(shadow.color));
      paint.setMaskFilter(BlurOf(shadow.blur));
      canvas.save();
      if (!shadow.inset) {
        // Outside the box only: what is under the box is its own.
        canvas.clipRRect(shape, SkClipOp::kDifference, true);
        SkRRect cast = Outset(shape, shadow.spread);
        cast.offset(shadow.dx, shadow.dy);
        canvas.drawRRect(cast, paint);
      } else {
        // Inside only: the ring between a far edge and the box moved and made smaller.
        canvas.clipRRect(shape, true);
        SkRRect hole = Outset(shape, -shadow.spread);
        hole.offset(shadow.dx, shadow.dy);
        const float reach = shadow.blur * 2 + std::fabs(shadow.dx) + std::fabs(shadow.dy) + std::fabs(shadow.spread) + 16;
        canvas.drawDRRect(SkRRect::MakeRect(shape.rect().makeOutset(reach, reach)), hole, paint);
      }
      canvas.restore();
    } else if (const auto* outline = std::get_if<DrawOutline>(&item)) {
      const SkRRect shape = ToSk(outline->shape);
      SkPaint paint;
      paint.setAntiAlias(true);
      paint.setColor(ToSk(outline->color));
      canvas.drawDRRect(Outset(shape, outline->offset + outline->width), Outset(shape, outline->offset), paint);
    } else if (const auto* layers = std::get_if<DrawImageLayer>(&item)) {
      impl_->DrawLayer(canvas, layers->layer);
    } else if (const auto* image = std::get_if<DrawImage>(&item)) {
      impl_->DrawElementImage(canvas, *image);
    } else if (const auto* video = std::get_if<DrawVideo>(&item)) {
      impl_->DrawVideoItem(canvas, *video);
    } else if (const auto* canvasItem = std::get_if<DrawCanvas>(&item)) {
      impl_->DrawCanvasItem(canvas, *canvasItem);
    } else if (std::holds_alternative<PushMask>(item)) {
      canvas.saveLayer(nullptr, nullptr);
    } else if (const auto* mask = std::get_if<PopMask>(&item)) {
      // The pictures of the mask are drawn on a layer that is put on what was drawn so as to keep only what they cover.
      SkPaint keep;
      keep.setBlendMode(SkBlendMode::kDstIn);
      canvas.saveLayer(SkCanvas::SaveLayerRec(nullptr, &keep));
      for (const ImageLayer& one : mask->layers) impl_->DrawLayer(canvas, one);
      canvas.restore();
      canvas.restore();
    } else if (const auto* layer = std::get_if<PushLayer>(&item)) {
      if (layer->filter.empty()) {
        const LayerExtent& extent = extents[at];
        if (extent.known && (extent.bounds.isEmpty() || canvas.quickReject(extent.bounds))) {
          at = extent.end;  // (nothing of it is in the picture: it, and its end, are passed over)
          continue;
        }
        canvas.saveLayerAlphaf(extent.known ? &extent.bounds : nullptr, layer->opacity);
      } else {
        SkPaint paint;
        paint.setAlphaf(layer->opacity);
        paint.setImageFilter(FilterOf(layer->filter));
        canvas.saveLayer(nullptr, &paint);
      }
    } else if (const auto* transform = std::get_if<PushTransform>(&item)) {
      canvas.save();
      if (transform->followsScroll) {
        canvas.translate(static_cast<float>(scrollX), static_cast<float>(scrollY));
        continue;
      }
      const float* m = transform->matrix.m;
      if (transform->sticky.valid) {
        double dx = 0, dy = 0;
        ComputeSticky(transform->sticky, scrollX, scrollY, dx, dy);
        canvas.translate(static_cast<float>(dx), static_cast<float>(dy));
      }
      canvas.concat(SkM44(m[0], m[4], m[8], m[12], m[1], m[5], m[9], m[13], m[2], m[6], m[10], m[14], m[3], m[7], m[11], m[15]));
    }
  }
}

}  // namespace solar::paint
