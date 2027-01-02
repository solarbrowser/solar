/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// A font file read and used (HarfBuzz does the reading and the shaping): its names and style, its vertical metrics, and
// text measured in it.
namespace solar::font {

// Vertical metrics, as fractions of the font size.
struct Metrics {
  double ascent = 0.8;
  double descent = 0.2;
  double lineGap = 0;
  double xHeight = 0.5;
  double capHeight = 0.7;
  double underlinePosition = -0.1;
  double underlineThickness = 0.05;
  double strikeoutPosition = 0.3;
  double strikeoutThickness = 0.05;
  double unitsPerEm = 1000;
  // The height of a line the font asks for: ascent, descent and gap.
  double LineHeight() const { return ascent + descent + lineGap; }
};

// What a face says of itself, for matching it to what a style asks for.
struct Description {
  std::string family;       // the family the font is part of (typographic when it has one)
  std::string legacyFamily; // name id 1: the family a style group of four goes by
  std::string fullName;
  std::string postScriptName;
  double weight = 400;      // 1 to 1000
  double width = 100;       // a percentage: 100 is normal
  bool italic = false;
  double slant = 0;         // degrees, when oblique
  bool variable = false;    // has axes
  double weightMin = 400, weightMax = 400;  // what a variable font spans on its wght axis (else the weight)
  double widthMin = 100, widthMax = 100;
  double slantMin = 0, slantMax = 0;        // slnt axis, in degrees
};

struct ShapeOptions {
  bool rightToLeft = false;
  std::string script;    // an ISO 15924 tag such as "Latn"; empty: guessed from the text
  std::string language;  // BCP 47; empty: none
  bool kerning = true;
  bool ligatures = true;
  struct Feature {
    std::string tag;
    uint32_t value = 1;
  };
  std::vector<Feature> features;
  double letterSpacing = 0;  // added after each glyph, in em
};

// (24 bytes: the glyphs of every line are kept with the layout, a million on a long page. The offsets are only drawn, and drawn in floats; the advance, which
// layout adds up, stays a double.)
struct Glyph {
  uint32_t id = 0;
  uint32_t cluster = 0;  // byte offset in the text of the first character it stands for
  double advance = 0;  // along the line, in em
  float xOffset = 0;
  float yOffset = 0;
};
static_assert(sizeof(Glyph) == 24);

class Face : public std::enable_shared_from_this<Face> {
 public:
  // `data` is a font file: TrueType, OpenType, a collection (`index` picks the font in it), or WOFF / WOFF2. Nothing if it is not a font.
  static std::shared_ptr<Face> Open(std::string data, unsigned index = 0);
  ~Face();
  Face(const Face&) = delete;
  Face& operator=(const Face&) = delete;

  const Description& description() const { return description_; }
  const Metrics& metrics() const { return metrics_; }
  // How many fonts a collection holds.
  static unsigned CountIn(const std::string& data);

  bool HasGlyph(char32_t codePoint) const;
  // Which blocks of code points the font has a character in, for telling the fonts that cannot have one from those that might without opening
  // them: bit n of the words (little end first) is the block of kCoverageBlockSize code points from n * kCoverageBlockSize, for the first
  // kCoverageBlocks blocks (planes 0 to 3; what is above is not told).
  static constexpr size_t kCoverageBlockSize = 256, kCoverageBlocks = 1024;
  std::vector<uint64_t> CoveredBlocks() const;
  uint32_t GlyphFor(char32_t codePoint) const;
  // The glyph a character below kPlainLimit (ASCII, and the Latin letters of Latin-1 and Latin Extended-A and -B: those of English, Turkish and the
  // other languages of Europe that are written in Latin) is by itself, and its advance in em as a float: what shaping gives such a character where nothing
  // (a ligature, kerning, a mark, spacing) changed it. A piece of a line that is only that keeps no glyphs of its own (see layout::TextPiece::plain).
  static constexpr char32_t kPlainLimit = 0x250;
  struct PlainGlyph {
    uint32_t id = 0;
    float advance = 0;
  };
  const PlainGlyph& PlainAt(char32_t c) const;
  // The advance of the glyph a character is, in em.
  double Advance(char32_t codePoint) const;
  // The text, a UTF-8 string, as the glyphs it comes to.
  std::vector<Glyph> Shape(std::string_view text, const ShapeOptions& options = {}) const;
  std::vector<Glyph> ShapeUncached(std::string_view text, const ShapeOptions& options) const;
  // The text shaped whole (Shape may shape it a word at a time).
  std::vector<Glyph> ShapeWhole(std::string_view text, const ShapeOptions& options) const;
  // Its width, in em.
  double Measure(std::string_view text, const ShapeOptions& options = {}) const;

  // The outline of a glyph as path commands in em (y up): M x y, L x y, Q x1 y1 x y, C x1 y1 x2 y2 x y, Z.
  std::string Outline(uint32_t glyph) const;
  // The face at the given values of its variation axes (wght, wdth, slnt, ital...); the face itself when it has none to set.
  struct Axis {
    std::string tag;
    double value;
  };
  std::shared_ptr<Face> WithVariations(const std::vector<Axis>& axes) const;
  // The font file itself (for a painter that draws the glyphs with its own rasterizer), which index of it this is, and the values of its axes when it is a variation.
  std::string_view FileData() const;
  // What the faces there are hold (for SOLAR_MEMORY): how many, the bytes of the fonts kept in memory (not read from a file mapped), and of what was shaped and kept.
  static void Held(size_t& faces, size_t& dataBytes, size_t& shapedBytes);
  unsigned Index() const;
  const std::vector<Axis>& Variations() const { return variations_; }
  // A face of a file on disk (mapped, not copied).
  static std::shared_ptr<Face> OpenFile(const std::string& path, unsigned index = 0);
  // The file it was opened from (a variation of one has its parent's), empty for a face made of bytes (a web font).
  const std::string& SourcePath() const { return parent_ ? parent_->SourcePath() : path_; }

 private:
  Face() = default;
  struct Impl;
  static std::shared_ptr<Face> Finish(std::shared_ptr<Face> face);
  void ReadMetrics();
  // A glyph as HarfBuzz gives it, in font units (what Shape keeps of a text, packed, and makes the glyphs again from).
  struct UnitGlyph {
    uint32_t id, cluster;
    int32_t advance, xOffset, yOffset;
  };
  void ShapeUnits(std::string_view text, const ShapeOptions& options, std::vector<UnitGlyph>& out) const;
  std::vector<Glyph> FromUnits(const std::vector<UnitGlyph>& units, const ShapeOptions& options) const;
  std::shared_ptr<const Face> parent_;  // the face a variation is of
  std::vector<Axis> variations_;
  std::string data_;
  std::string path_;
  Description description_;
  Metrics metrics_;
  std::unique_ptr<Impl> impl_;
};

}  // namespace solar::font
