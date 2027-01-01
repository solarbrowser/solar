#include <atomic>
#include <cstdint>
/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/font/Face.h"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <zlib.h>

#include <hb-ot.h>
#include <hb.h>

namespace solar::font {

std::string UnwrapWoff2(const std::string& woff);

namespace {

uint32_t Be32(const std::string& s, size_t at) {
  if (at + 4 > s.size()) return 0;
  return (static_cast<uint32_t>(static_cast<uint8_t>(s[at])) << 24) | (static_cast<uint32_t>(static_cast<uint8_t>(s[at + 1])) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s[at + 2])) << 8) | static_cast<uint32_t>(static_cast<uint8_t>(s[at + 3]));
}

void Put32(std::string& s, uint32_t v) {
  s.push_back(static_cast<char>(v >> 24));
  s.push_back(static_cast<char>(v >> 16));
  s.push_back(static_cast<char>(v >> 8));
  s.push_back(static_cast<char>(v));
}

void Put16(std::string& s, uint16_t v) {
  s.push_back(static_cast<char>(v >> 8));
  s.push_back(static_cast<char>(v));
}

// A WOFF file as the sfnt it wraps (https://www.w3.org/TR/WOFF/); empty if it is not a good one.
std::string UnwrapWoff(const std::string& woff) {
  if (woff.size() < 44 || woff.compare(0, 4, "wOFF") != 0) return "";
  const uint32_t flavor = Be32(woff, 4);
  const uint32_t tables = (static_cast<uint8_t>(woff[12]) << 8) | static_cast<uint8_t>(woff[13]);
  struct Entry {
    uint32_t tag, offset, compressed, original, checksum;
  };
  std::vector<Entry> entries;
  for (uint32_t i = 0; i < tables; ++i) {
    const size_t at = 44 + i * 20;
    if (at + 20 > woff.size()) return "";
    entries.push_back({Be32(woff, at), Be32(woff, at + 4), Be32(woff, at + 8), Be32(woff, at + 12), Be32(woff, at + 16)});
  }
  std::string out;
  Put32(out, flavor);
  Put16(out, static_cast<uint16_t>(tables));
  uint16_t searchRange = 1, entrySelector = 0;
  while (searchRange * 2 <= tables) {
    searchRange *= 2;
    ++entrySelector;
  }
  Put16(out, static_cast<uint16_t>(searchRange * 16));
  Put16(out, entrySelector);
  Put16(out, static_cast<uint16_t>(tables * 16 - searchRange * 16));
  std::vector<std::string> bodies;
  for (const Entry& e : entries) {
    if (static_cast<uint64_t>(e.offset) + e.compressed > woff.size()) return "";
    std::string body;
    if (e.compressed < e.original) {
      body.resize(e.original);
      uLongf size = e.original;
      if (uncompress(reinterpret_cast<Bytef*>(body.data()), &size, reinterpret_cast<const Bytef*>(woff.data() + e.offset), e.compressed) != Z_OK || size != e.original) return "";
    } else {
      body = woff.substr(e.offset, e.original);
    }
    bodies.push_back(std::move(body));
  }
  size_t offset = 12 + tables * 16;
  for (size_t i = 0; i < entries.size(); ++i) {
    Put32(out, entries[i].tag);
    Put32(out, entries[i].checksum);
    Put32(out, static_cast<uint32_t>(offset));
    Put32(out, entries[i].original);
    offset += (bodies[i].size() + 3) & ~size_t(3);
  }
  for (const std::string& body : bodies) {
    out += body;
    out.append((4 - body.size() % 4) % 4, '\0');
  }
  return out;
}

std::string Tag(hb_tag_t tag) {
  char text[4];
  hb_tag_to_string(tag, text);
  return std::string(text, 4);
}

std::string NameOf(hb_face_t* face, hb_ot_name_id_t id) {
  unsigned size = 0;
  size = hb_ot_name_get_utf8(face, id, HB_LANGUAGE_INVALID, nullptr, nullptr);
  if (size == 0) return "";
  std::string text(size + 1, '\0');
  unsigned capacity = size + 1;
  hb_ot_name_get_utf8(face, id, HB_LANGUAGE_INVALID, &capacity, text.data());
  text.resize(capacity);
  return text;
}

}  // namespace

struct Face::Impl {
  hb_blob_t* blob = nullptr;
  hb_face_t* face = nullptr;
  hb_font_t* font = nullptr;  // at units per em, so that positions are in font units
  unsigned upem = 1000;
  std::once_flag plainOnce;
  PlainGlyph plain[kPlainLimit];
  // The glyphs a text came to (what is shaped is the same text again and again: the title of a thousand cards): by the options and the text.
  // Kept packed, 10 bytes a glyph rather than the 24 of a Glyph (the units HarfBuzz gives are integers, and the glyph made again from them is the same to
  // the bit), and up to a number of bytes rather than of texts: 8192 texts at 24 bytes a glyph held a third of the texts of a long article, which shaped
  // each of them again at every layout, a dozen times in all.
  struct Packed {
    uint16_t id, cluster;
    int16_t advance, xOffset, yOffset;
  };
  std::mutex shapedMutex;
  std::unordered_map<std::string, std::vector<Packed>> shaped;
  size_t shapedBytes = 0;
  // Where a text may be shaped a word at a time (see Face::Shape): which of the characters below U+0250 a lookup that has the space in it applies to (bit set),
  // and whether the face may be shaped so at all.
  std::once_flag wordsChecked;
  bool words = false;
  bool pairsTried = false;  // a lookup of positions has the space in what it moves (kerning with the space): whether a character kerns with the space is tried, the first time it is met
  uint64_t sensitive[0x250 / 64] = {};
  std::atomic<uint64_t> tried[0x250 / 64] = {}, kerned[0x250 / 64] = {};
  // The words (and runs of spaces) of what was shaped a word at a time, in one open table: a word's key and glyphs are kept in two arrays, and the table holds where.
  // (Under shapedMutex. Hundreds of thousands of words looked up in an unordered_map of strings were slower than the paragraphs they came from looked up whole.)
  struct WordEntry {
    uint64_t hash;
    uint32_t key, keyLength, glyphs, glyphCount, prefix;
  };
  struct Words {
    std::vector<std::string> prefixes;  // the options a word was shaped with (see Face::Shape), by number
    std::vector<WordEntry> entries;
    std::string keys;
    std::vector<Packed> glyphs;
    std::vector<uint32_t> slots;  // entry + 1, 0 for none; a power of two, at most half full
    void Clear() {
      entries.clear();
      keys.clear();
      glyphs.clear();
      slots.assign(slots.size(), 0);
    }
  } wordCache;
};

namespace {
uint64_t WordHash(uint32_t prefix, std::string_view word) {
  uint64_t h = 0x9E3779B97F4A7C15ull ^ (uint64_t{prefix} * 0xBF58476D1CE4E5B9ull) ^ word.size();
  for (const char c : word) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001B3ull;
  return h ^ (h >> 29);
}
}  // namespace

namespace {
// The faces there are, for what they hold (SOLAR_MEMORY): added when one is finished, taken off when it goes.
std::mutex& FacesLock() {
  static std::mutex lock;
  return lock;
}
std::vector<const Face*>& Faces() {
  static std::vector<const Face*> faces;
  return faces;
}
const bool g_countFaces = std::getenv("SOLAR_MEMORY") != nullptr;
}  // namespace

Face::~Face() {
  if (g_countFaces) {
    std::lock_guard registry(FacesLock());
    std::erase(Faces(), this);
  }
  if (!impl_) return;
  if (impl_->font) hb_font_destroy(impl_->font);
  if (impl_->face) hb_face_destroy(impl_->face);
  if (impl_->blob) hb_blob_destroy(impl_->blob);
}

unsigned Face::CountIn(const std::string& data) {
  hb_blob_t* blob = hb_blob_create(data.data(), static_cast<unsigned>(data.size()), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
  const unsigned count = hb_face_count(blob);
  hb_blob_destroy(blob);
  return count;
}

std::shared_ptr<Face> Face::Open(std::string data, unsigned index) {
  if (data.size() >= 4 && data.compare(0, 4, "wOFF") == 0) data = UnwrapWoff(data);
  else if (data.size() >= 4 && data.compare(0, 4, "wOF2") == 0) data = UnwrapWoff2(data);
  if (data.size() < 12) return nullptr;
  std::shared_ptr<Face> result(new Face());
  result->data_ = std::move(data);
  result->impl_ = std::make_unique<Impl>();
  result->impl_->blob = hb_blob_create(result->data_.data(), static_cast<unsigned>(result->data_.size()), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
  result->impl_->face = hb_face_create(result->impl_->blob, index);
  return Finish(std::move(result));
}

std::shared_ptr<Face> Face::OpenFile(const std::string& path, unsigned index) {
  hb_blob_t* blob = hb_blob_create_from_file_or_fail(path.c_str());
  if (!blob) return nullptr;
  std::shared_ptr<Face> result(new Face());
  result->impl_ = std::make_unique<Impl>();
  result->impl_->blob = blob;
  result->impl_->face = hb_face_create(blob, index);
  result->path_ = path;
  return Finish(std::move(result));
}


void Face::Held(size_t& faces, size_t& dataBytes, size_t& shapedBytes) {
  faces = dataBytes = shapedBytes = 0;
  std::lock_guard registry(FacesLock());
  for (const Face* face : Faces()) {
    ++faces;
    dataBytes += face->data_.capacity();
    std::lock_guard lock(face->impl_->shapedMutex);
    shapedBytes += face->impl_->shapedBytes;
  }
}

std::shared_ptr<Face> Face::Finish(std::shared_ptr<Face> result) {
  Impl& impl = *result->impl_;
  // An empty face is what HarfBuzz gives for what is not a font.
  if (hb_face_get_glyph_count(impl.face) == 0) return nullptr;
  if (g_countFaces) {
    std::lock_guard registry(FacesLock());
    Faces().push_back(result.get());
  }
  impl.upem = std::max(1u, hb_face_get_upem(impl.face));
  impl.font = hb_font_create(impl.face);
  hb_font_set_scale(impl.font, static_cast<int>(impl.upem), static_cast<int>(impl.upem));
  hb_ot_font_set_funcs(impl.font);

  Description& d = result->description_;
  d.legacyFamily = NameOf(impl.face, HB_OT_NAME_ID_FONT_FAMILY);
  d.family = NameOf(impl.face, HB_OT_NAME_ID_TYPOGRAPHIC_FAMILY);
  if (d.family.empty()) d.family = d.legacyFamily;
  d.fullName = NameOf(impl.face, HB_OT_NAME_ID_FULL_NAME);
  d.postScriptName = NameOf(impl.face, HB_OT_NAME_ID_POSTSCRIPT_NAME);
  d.weight = hb_style_get_value(impl.font, HB_STYLE_TAG_WEIGHT);
  d.width = hb_style_get_value(impl.font, HB_STYLE_TAG_WIDTH);
  d.italic = hb_style_get_value(impl.font, HB_STYLE_TAG_ITALIC) >= 0.5f;
  d.slant = -hb_style_get_value(impl.font, HB_STYLE_TAG_SLANT_ANGLE);
  if (d.weight <= 0) d.weight = 400;
  if (d.width <= 0) d.width = 100;
  d.weightMin = d.weightMax = d.weight;
  d.widthMin = d.widthMax = d.width;
  d.slantMin = d.slantMax = d.slant;
  unsigned axes = hb_ot_var_get_axis_count(impl.face);
  d.variable = axes > 0;
  if (axes > 0) {
    hb_ot_var_axis_info_t infos[16];
    unsigned count = 16;
    hb_ot_var_get_axis_infos(impl.face, 0, &count, infos);
    for (unsigned i = 0; i < count; ++i) {
      if (infos[i].tag == HB_TAG('w', 'g', 'h', 't')) { d.weightMin = infos[i].min_value; d.weightMax = infos[i].max_value; }
      else if (infos[i].tag == HB_TAG('w', 'd', 't', 'h')) { d.widthMin = infos[i].min_value; d.widthMax = infos[i].max_value; }
      else if (infos[i].tag == HB_TAG('s', 'l', 'n', 't')) { d.slantMin = -infos[i].max_value; d.slantMax = -infos[i].min_value; }
    }
  }

  result->ReadMetrics();
  return result;
}

void Face::ReadMetrics() {
  Impl& impl = *impl_;
  Metrics& m = metrics_;

  m.unitsPerEm = impl.upem;
  const double upem = impl.upem;
  hb_position_t value;
  // The metrics of the horizontal line: the typographic ones when the font says to use them, else hhea.
  if (hb_ot_metrics_get_position(impl.font, HB_OT_METRICS_TAG_HORIZONTAL_ASCENDER, &value)) m.ascent = value / upem;
  if (hb_ot_metrics_get_position(impl.font, HB_OT_METRICS_TAG_HORIZONTAL_DESCENDER, &value)) m.descent = -value / upem;
  if (hb_ot_metrics_get_position(impl.font, HB_OT_METRICS_TAG_HORIZONTAL_LINE_GAP, &value)) m.lineGap = value / upem;
  if (m.ascent + m.descent <= 0) {
    m.ascent = 0.8;
    m.descent = 0.2;
  }
  if (hb_ot_metrics_get_position(impl.font, HB_OT_METRICS_TAG_X_HEIGHT, &value) && value > 0) m.xHeight = value / upem;
  else {
    hb_codepoint_t glyph;
    hb_glyph_extents_t extents;
    if (hb_font_get_nominal_glyph(impl.font, 'x', &glyph) && hb_font_get_glyph_extents(impl.font, glyph, &extents)) m.xHeight = extents.y_bearing / upem;
  }
  if (hb_ot_metrics_get_position(impl.font, HB_OT_METRICS_TAG_CAP_HEIGHT, &value) && value > 0) m.capHeight = value / upem;
  else {
    hb_codepoint_t glyph;
    hb_glyph_extents_t extents;
    if (hb_font_get_nominal_glyph(impl.font, 'H', &glyph) && hb_font_get_glyph_extents(impl.font, glyph, &extents)) m.capHeight = extents.y_bearing / upem;
  }
  if (hb_ot_metrics_get_position(impl.font, HB_OT_METRICS_TAG_UNDERLINE_OFFSET, &value)) m.underlinePosition = value / upem;
  if (hb_ot_metrics_get_position(impl.font, HB_OT_METRICS_TAG_UNDERLINE_SIZE, &value)) m.underlineThickness = value / upem;
  if (hb_ot_metrics_get_position(impl.font, HB_OT_METRICS_TAG_STRIKEOUT_OFFSET, &value)) m.strikeoutPosition = value / upem;
  if (hb_ot_metrics_get_position(impl.font, HB_OT_METRICS_TAG_STRIKEOUT_SIZE, &value)) m.strikeoutThickness = value / upem;
}

bool Face::HasGlyph(char32_t codePoint) const {
  hb_codepoint_t glyph;
  return hb_font_get_nominal_glyph(impl_->font, codePoint, &glyph);
}

std::vector<uint64_t> Face::CoveredBlocks() const {
  std::vector<uint64_t> words(kCoverageBlocks / 64, 0);
  hb_set_t* set = hb_set_create();
  hb_face_collect_unicodes(impl_->face, set);
  for (hb_codepoint_t c = HB_SET_VALUE_INVALID; hb_set_next(set, &c);) {
    const size_t block = c / kCoverageBlockSize;
    if (block >= kCoverageBlocks) break;
    words[block / 64] |= uint64_t{1} << (block % 64);
  }
  hb_set_destroy(set);
  return words;
}

uint32_t Face::GlyphFor(char32_t codePoint) const {
  hb_codepoint_t glyph = 0;
  hb_font_get_nominal_glyph(impl_->font, codePoint, &glyph);
  return glyph;
}

const Face::PlainGlyph& Face::PlainAt(char32_t c) const {
  std::call_once(impl_->plainOnce, [this] {
    for (char32_t i = 0; i < kPlainLimit; ++i) impl_->plain[i] = {GlyphFor(i), static_cast<float>(Advance(i))};
  });
  return impl_->plain[c < kPlainLimit ? c : 0];
}

double Face::Advance(char32_t codePoint) const {
  hb_codepoint_t glyph = 0;
  if (!hb_font_get_nominal_glyph(impl_->font, codePoint, &glyph)) glyph = 0;
  return hb_font_get_glyph_h_advance(impl_->font, glyph) / static_cast<double>(impl_->upem);
}

namespace {

// The lookups of the features HarfBuzz applies to Latin text by default (more than are on for a text: a feature that is off only takes lookups away).
void DefaultLookups(hb_face_t* face, hb_tag_t table, hb_set_t* out) {
  static const hb_tag_t gsub[] = {HB_TAG('c', 'c', 'm', 'p'), HB_TAG('l', 'o', 'c', 'l'), HB_TAG('r', 'l', 'i', 'g'), HB_TAG('l', 'i', 'g', 'a'), HB_TAG('c', 'l', 'i', 'g'),
                                  HB_TAG('c', 'a', 'l', 't'), HB_TAG('r', 'c', 'l', 't'), HB_TAG('r', 'v', 'r', 'n'), HB_TAG('f', 'r', 'a', 'c'), HB_TAG('n', 'u', 'm', 'r'),
                                  HB_TAG('d', 'n', 'o', 'm'), HB_TAG_NONE};
  static const hb_tag_t gpos[] = {HB_TAG('k', 'e', 'r', 'n'), HB_TAG('m', 'a', 'r', 'k'), HB_TAG('m', 'k', 'm', 'k'), HB_TAG('c', 'u', 'r', 's'), HB_TAG('d', 'i', 's', 't'),
                                  HB_TAG('a', 'b', 'v', 'm'), HB_TAG('b', 'l', 'w', 'm'), HB_TAG_NONE};
  // (Of the Latin script and the default one, which a text of Latin letters and signs is shaped in: an Arabic ligature of the space, DejaVu Sans has one, is not met.)
  static const hb_tag_t scripts[] = {HB_TAG('l', 'a', 't', 'n'), HB_TAG('D', 'F', 'L', 'T'), HB_TAG_NONE};
  hb_ot_layout_collect_lookups(face, table, scripts, nullptr, table == HB_OT_TAG_GSUB ? gsub : gpos, out);
}

// A text that may be shaped as its words and spaces: Latin letters and the signs of the first pages of Unicode, left to right, words with spaces between (no
// marks to combine, no control, no space of another kind). latin: it has a letter, which is what HarfBuzz would have guessed its script from.
template <typename Bad>
bool WordShapeable(std::string_view text, const ShapeOptions& options, const Bad& bad, bool& latin) {
  if (!options.features.empty() || options.rightToLeft || text.size() < 3) return false;
  bool space = false, other = false;
  latin = false;
  for (size_t i = 0; i < text.size();) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      if (c < 0x20 || c == 0x7F || bad(c)) return false;
      if (c == ' ') space = true;
      else other = true;
      if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') latin = true;
      ++i;
      continue;
    }
    if ((c & 0xE0) != 0xC0 || i + 1 >= text.size()) return false;
    const unsigned char d = static_cast<unsigned char>(text[i + 1]);
    if ((d & 0xC0) != 0x80) return false;
    const char32_t cp = (static_cast<char32_t>(c & 0x1F) << 6) | (d & 0x3F);
    if (cp < 0xC0 || cp >= 0x250 || cp == 0xD7 || cp == 0xF7 || bad(cp)) return false;  // (letters only: no sign, no space of another kind, no soft hyphen)
    latin = true;
    other = true;
    i += 2;
  }
  return space && other;
}

}  // namespace

std::vector<Glyph> Face::Shape(std::string_view text, const ShapeOptions& options) const {
  static const bool byWords = std::getenv("SOLAR_SHAPE_WHOLE") == nullptr, verify = std::getenv("SOLAR_SHAPE_VERIFY") != nullptr;
  if (!byWords || text.size() < 3) return ShapeWhole(text, options);
  // A text is mostly words that come again and again, and seldom the whole of it again: shaped a word at a time, each word is shaped once for the page (the
  // paragraphs of a page were each shaped whole, and kept whole, a page's worth of glyphs in the cache of the face). That comes to the same glyphs where no lookup of
  // the face that the text meets has the space in it: one that has it in what it looks at around (a contextual alternate after a space) is found by the characters it
  // applies to, which the text then must not have; a face whose lookups change the space, or that has kerning or shaping tables of another kind, is shaped whole.
  std::call_once(impl_->wordsChecked, [this] {
    hb_face_t* face = impl_->face;
    hb_codepoint_t space = 0;
    if (!face || !impl_->font || !hb_font_get_nominal_glyph(impl_->font, ' ', &space)) return;
    for (const hb_tag_t table : {HB_TAG('m', 'o', 'r', 'x'), HB_TAG('m', 'o', 'r', 't'), HB_TAG('k', 'e', 'r', 'x')}) {
      hb_blob_t* blob = hb_face_reference_table(face, table);
      const unsigned length = hb_blob_get_length(blob);
      hb_blob_destroy(blob);
      if (length > 0) return;
    }
    hb_set_t* sensitiveGlyphs = hb_set_create();
    hb_set_t* sets[4] = {hb_set_create(), hb_set_create(), hb_set_create(), hb_set_create()};
    hb_set_t* lookups = hb_set_create();
    bool changesSpace = false;
    for (const hb_tag_t table : {HB_OT_TAG_GSUB, HB_OT_TAG_GPOS}) {
      hb_set_clear(lookups);
      DefaultLookups(face, table, lookups);
      for (hb_codepoint_t lookup = HB_SET_VALUE_INVALID; hb_set_next(lookups, &lookup) && !changesSpace;) {
        for (hb_set_t* set : sets) hb_set_clear(set);
        hb_ot_layout_lookup_collect_glyphs(face, table, lookup, sets[0], sets[1], sets[2], sets[3]);
        if (hb_set_has(sets[1], space) || hb_set_has(sets[3], space)) {
          // (A substitution of the space is shaped whole; a positioning of it is kerning with what is beside it, found for each character by trying.)
          if (table == HB_OT_TAG_GSUB) changesSpace = true;
          else impl_->pairsTried = true;
        } else if (hb_set_has(sets[0], space) || hb_set_has(sets[2], space)) {
          hb_set_union(sensitiveGlyphs, sets[1]);
        }
      }
    }
    // (A kerning table of the old kind is pairs too: tried in the same way.)
    {
      hb_blob_t* blob = hb_face_reference_table(face, HB_TAG('k', 'e', 'r', 'n'));
      if (hb_blob_get_length(blob) > 0) impl_->pairsTried = true;
      hb_blob_destroy(blob);
    }
    if (!changesSpace) {
      for (char32_t cp = 0; cp < 0x250; ++cp) {
        hb_codepoint_t glyph = 0;
        if (hb_font_get_nominal_glyph(impl_->font, cp, &glyph) && hb_set_has(sensitiveGlyphs, glyph)) impl_->sensitive[cp >> 6] |= uint64_t{1} << (cp & 63);
      }
      impl_->words = true;
    }
    hb_set_destroy(lookups);
    for (hb_set_t* set : sets) hb_set_destroy(set);
    hb_set_destroy(sensitiveGlyphs);
  });
  // Whether a character is one that a lookup around the space applies to, or (in a face that kerns with the space) one that kerns with it: shaped beside a space, and alone with
  // the space alone, to see whether they come to the same.
  const auto sensitive = [&](char32_t cp) { return ((impl_->sensitive[cp >> 6] >> (cp & 63)) & 1) != 0; };
  const auto kernsWithSpace = [&](char32_t cp) {
    if (!impl_->pairsTried || cp == ' ') return false;
    const uint64_t bit = uint64_t{1} << (cp & 63);
    if (impl_->tried[cp >> 6].load(std::memory_order_acquire) & bit) return (impl_->kerned[cp >> 6].load(std::memory_order_relaxed) & bit) != 0;
    char c[4];
    size_t n = 0;
    if (cp < 0x80) c[n++] = static_cast<char>(cp);
    else { c[n++] = static_cast<char>(0xC0 | (cp >> 6)); c[n++] = static_cast<char>(0x80 | (cp & 0x3F)); }
    const std::string one(c, n), before = " " + one, after = one + " ";
    ShapeOptions plain;
    std::vector<UnitGlyph> space, alone, pair;
    ShapeUnits(" ", plain, space);
    ShapeUnits(one, plain, alone);
    const auto same = [](const UnitGlyph& a, const UnitGlyph& b) { return a.id == b.id && a.advance == b.advance && a.xOffset == b.xOffset && a.yOffset == b.yOffset; };
    bool kerns = false;
    for (const std::string* text : {&before, &after}) {
      ShapeUnits(*text, plain, pair);
      const bool spaceFirst = text == &before;
      if (pair.size() != space.size() + alone.size()) { kerns = true; break; }
      for (size_t i = 0; i < pair.size() && !kerns; ++i) {
        const bool inSpace = spaceFirst ? i < space.size() : i >= alone.size();
        const UnitGlyph& want = inSpace ? space[spaceFirst ? i : i - alone.size()] : alone[spaceFirst ? i - space.size() : i];
        kerns = !same(pair[i], want);
      }
      if (kerns) break;
    }
    if (kerns) impl_->kerned[cp >> 6].fetch_or(bit, std::memory_order_relaxed);
    impl_->tried[cp >> 6].fetch_or(bit, std::memory_order_release);
    return kerns;
  };
  bool latin = false;
  if (!impl_->words || !WordShapeable(text, options, sensitive, latin)) return ShapeWhole(text, options);
  ShapeOptions part = options;
  if (part.script.empty() && latin) part.script = "Latn";
  // The text in its words and runs of spaces; a word stays with the space beside it where the letter beside the space kerns with it (" A", "T "), which is a pair.
  const auto charAt = [&](size_t i) -> char32_t {  // the character that starts at byte i
    const unsigned char c = static_cast<unsigned char>(text[i]);
    return c < 0x80 ? c : (static_cast<char32_t>(c & 0x1F) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3F);
  };
  const auto charBefore = [&](size_t i) -> char32_t {  // the character that ends at byte i
    return static_cast<unsigned char>(text[i - 1]) < 0x80 ? static_cast<unsigned char>(text[i - 1]) : charAt(i - 2);
  };
  std::vector<Glyph> out;
  out.reserve(text.size());
  size_t from = 0;
  // (The parts are found in the face's table of words under one lock; a part that is not there is shaped, and put there.)
  static const bool noCache = std::getenv("SOLAR_NO_SHAPE_CACHE") != nullptr;
  std::unique_lock<std::mutex> lock(impl_->shapedMutex);
  Impl::Words& words = impl_->wordCache;
  uint32_t prefix = 0;
  {
    thread_local std::string key;
    key.clear();
    key.push_back(part.kerning ? 'k' : '-');
    key.push_back(part.ligatures ? 'g' : '-');
    key.append(reinterpret_cast<const char*>(&part.letterSpacing), sizeof part.letterSpacing);
    key.append(part.script).push_back('\0');
    key.append(part.language);
    const auto known = std::find(words.prefixes.begin(), words.prefixes.end(), key);
    prefix = static_cast<uint32_t>(known - words.prefixes.begin());
    if (known == words.prefixes.end()) words.prefixes.push_back(key);
  }
  const double upem = impl_->upem;
  std::vector<UnitGlyph> units;
  const auto shapePart = [&](size_t end) {
    const std::string_view piece = text.substr(from, end - from);
    const uint64_t hash = WordHash(prefix, piece);
    if (!noCache && !words.slots.empty()) {
      const size_t mask = words.slots.size() - 1;
      for (size_t at = hash & mask; words.slots[at]; at = (at + 1) & mask) {
        const Impl::WordEntry& e = words.entries[words.slots[at] - 1];
        if (e.hash != hash || e.prefix != prefix || std::string_view(words.keys).substr(e.key, e.keyLength) != piece) continue;
        for (uint32_t i = 0; i < e.glyphCount; ++i) {
          const Impl::Packed& p = words.glyphs[e.glyphs + i];
          Glyph g;
          g.id = p.id;
          g.cluster = p.cluster + static_cast<uint32_t>(from);
          g.advance = p.advance / upem + part.letterSpacing;
          g.xOffset = static_cast<float>(p.xOffset / upem);
          g.yOffset = static_cast<float>(p.yOffset / upem);
          out.push_back(g);
        }
        from = end;
        return;
      }
    }
    // (Shaped without the lock: HarfBuzz's font is safe to share, the table is not.)
    lock.unlock();
    ShapeUnits(piece, part, units);
    lock.lock();
    const auto fits16 = [](int32_t v) { return v >= INT16_MIN && v <= INT16_MAX; };
    bool fits = !noCache;
    for (const UnitGlyph& u : units) fits = fits && u.id <= UINT16_MAX && u.cluster <= UINT16_MAX && fits16(u.advance) && fits16(u.xOffset) && fits16(u.yOffset);
    if (fits) {
      constexpr size_t kBudget = 4u << 20;  // bytes of keys and glyphs, for each face
      if (words.keys.size() + words.glyphs.size() * sizeof(Impl::Packed) > kBudget) words.Clear();
      if ((words.entries.size() + 1) * 2 > words.slots.size()) {
        std::vector<uint32_t> grown(std::max<size_t>(1024, words.slots.size() * 2), 0);
        const size_t mask = grown.size() - 1;
        for (uint32_t i = 0; i < words.entries.size(); ++i) {
          size_t at = words.entries[i].hash & mask;
          while (grown[at]) at = (at + 1) & mask;
          grown[at] = i + 1;
        }
        words.slots = std::move(grown);
      }
      // (Another thread may have put it there while this one shaped: then it is there twice, which only costs the room.)
      const size_t mask = words.slots.size() - 1;
      size_t at = hash & mask;
      while (words.slots[at]) at = (at + 1) & mask;
      // (Grown by a quarter, not doubled: the room a doubling leaves is a third of the table on average.)
      const auto room = [](auto& v, size_t more) { if (v.size() + more > v.capacity()) v.reserve(v.size() + more + v.size() / 4 + 256); };
      room(words.entries, 1);
      room(words.keys, piece.size());
      room(words.glyphs, units.size());
      words.entries.push_back({hash, static_cast<uint32_t>(words.keys.size()), static_cast<uint32_t>(piece.size()), static_cast<uint32_t>(words.glyphs.size()), static_cast<uint32_t>(units.size()), prefix});
      words.slots[at] = static_cast<uint32_t>(words.entries.size());
      words.keys.append(piece);
      for (const UnitGlyph& u : units) {
        words.glyphs.push_back({static_cast<uint16_t>(u.id), static_cast<uint16_t>(u.cluster), static_cast<int16_t>(u.advance), static_cast<int16_t>(u.xOffset), static_cast<int16_t>(u.yOffset)});
      }
    }
    for (Glyph g : FromUnits(units, part)) {
      g.cluster += static_cast<uint32_t>(from);
      out.push_back(g);
    }
    from = end;
  };
  for (size_t at = 0; at < text.size();) {
    const bool spaces = text[at] == ' ';
    size_t end = at;
    while (end < text.size() && (text[end] == ' ') == spaces) ++end;
    if (end < text.size()) {
      // (Between this token and the next: the letter of the word on its side of the space.)
      const char32_t letter = spaces ? charAt(end) : charBefore(end);
      if (!kernsWithSpace(letter)) shapePart(end);
    }
    at = end;
  }
  shapePart(text.size());
  lock.unlock();
  if (verify) {
    const std::vector<Glyph> whole = ShapeUncached(text, options);
    bool same = whole.size() == out.size();
    for (size_t i = 0; same && i < out.size(); ++i) {
      same = whole[i].id == out[i].id && whole[i].cluster == out[i].cluster && whole[i].advance == out[i].advance && whole[i].xOffset == out[i].xOffset &&
             whole[i].yOffset == out[i].yOffset;
    }
    static long checked = 0, differ = 0;
    ++checked;
    if (!same && ++differ <= 20) std::fprintf(stderr, "shape by words differs (%ld of %ld): \"%.*s\"\n", differ, checked, static_cast<int>(std::min<size_t>(text.size(), 80)), text.data());
    if (checked == 1 || checked % 2000 == 0) std::fprintf(stderr, "shape by words: %ld checked, %ld differ\n", checked, differ);
    if (!same) return whole;
  }
  return out;
}

std::vector<Glyph> Face::ShapeWhole(std::string_view text, const ShapeOptions& options) const {
  static const bool noCache = std::getenv("SOLAR_NO_SHAPE_CACHE") != nullptr;
  std::string key;
  // (Up to 1 KB: a paragraph of a comment is measured for its min and max content and again for its lines.)
  const bool cacheable = !noCache && text.size() <= 1024 && options.features.empty();
  if (cacheable) {
    key.reserve(text.size() + options.script.size() + options.language.size() + 16);
    key.push_back(options.rightToLeft ? 'r' : 'l');
    key.push_back(options.kerning ? 'k' : '-');
    key.push_back(options.ligatures ? 'g' : '-');
    key.append(reinterpret_cast<const char*>(&options.letterSpacing), sizeof options.letterSpacing);
    key.append(options.script).push_back('\0');
    key.append(options.language).push_back('\0');
    key.append(text);
    std::lock_guard<std::mutex> lock(impl_->shapedMutex);
    const auto found = impl_->shaped.find(key);
    if (found != impl_->shaped.end()) {
      const double upem = impl_->upem;
      std::vector<Glyph> glyphs(found->second.size());
      for (size_t i = 0; i < glyphs.size(); ++i) {
        const Impl::Packed& p = found->second[i];
        Glyph& g = glyphs[i];
        g.id = p.id;
        g.cluster = p.cluster;
        g.advance = p.advance / upem + options.letterSpacing;
        g.xOffset = static_cast<float>(p.xOffset / upem);
        g.yOffset = static_cast<float>(p.yOffset / upem);
      }
      return glyphs;
    }
  }
  std::vector<UnitGlyph> units;
  ShapeUnits(text, options, units);
  if (cacheable) {
    std::vector<Impl::Packed> packed;
    packed.reserve(units.size());
    const auto fits16 = [](int32_t v) { return v >= INT16_MIN && v <= INT16_MAX; };
    bool fits = true;
    for (const UnitGlyph& u : units) {
      if (u.id > UINT16_MAX || u.cluster > UINT16_MAX || !fits16(u.advance) || !fits16(u.xOffset) || !fits16(u.yOffset)) {
        fits = false;
        break;
      }
      packed.push_back({static_cast<uint16_t>(u.id), static_cast<uint16_t>(u.cluster), static_cast<int16_t>(u.advance), static_cast<int16_t>(u.xOffset),
                        static_cast<int16_t>(u.yOffset)});
    }
    if (fits) {
      constexpr size_t kBudget = 12u << 20;  // bytes of keys and glyphs, for each face
      const size_t bytes = key.size() + packed.size() * sizeof(Impl::Packed) + 64;
      std::lock_guard<std::mutex> lock(impl_->shapedMutex);
      if (impl_->shapedBytes + bytes > kBudget) {
        impl_->shaped.clear();
        impl_->shapedBytes = 0;
      }
      if (impl_->shaped.emplace(std::move(key), std::move(packed)).second) impl_->shapedBytes += bytes;
    }
  }
  return FromUnits(units, options);
}

void Face::ShapeUnits(std::string_view text, const ShapeOptions& options, std::vector<UnitGlyph>& out) const {
  hb_buffer_t* buffer = hb_buffer_create();
  hb_buffer_add_utf8(buffer, text.data(), static_cast<int>(text.size()), 0, static_cast<int>(text.size()));
  hb_buffer_set_direction(buffer, options.rightToLeft ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
  if (!options.script.empty()) hb_buffer_set_script(buffer, hb_script_from_string(options.script.c_str(), static_cast<int>(options.script.size())));
  if (!options.language.empty()) hb_buffer_set_language(buffer, hb_language_from_string(options.language.c_str(), static_cast<int>(options.language.size())));
  hb_buffer_guess_segment_properties(buffer);
  std::vector<hb_feature_t> features;
  const auto add = [&](const char* tag, uint32_t value) {
    hb_feature_t feature;
    feature.tag = hb_tag_from_string(tag, 4);
    feature.value = value;
    feature.start = HB_FEATURE_GLOBAL_START;
    feature.end = HB_FEATURE_GLOBAL_END;
    features.push_back(feature);
  };
  if (!options.kerning) add("kern", 0);
  if (!options.ligatures) {
    add("liga", 0);
    add("clig", 0);
  }
  for (const ShapeOptions::Feature& f : options.features) {
    if (f.tag.size() == 4) add(f.tag.c_str(), f.value);
  }
  hb_shape(impl_->font, buffer, features.data(), static_cast<unsigned>(features.size()));
  unsigned count = 0;
  const hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(buffer, &count);
  const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions(buffer, &count);
  out.resize(count);
  for (unsigned i = 0; i < count; ++i) out[i] = {infos[i].codepoint, infos[i].cluster, positions[i].x_advance, positions[i].x_offset, positions[i].y_offset};
  hb_buffer_destroy(buffer);
}

std::vector<Glyph> Face::FromUnits(const std::vector<UnitGlyph>& units, const ShapeOptions& options) const {
  std::vector<Glyph> glyphs;
  glyphs.reserve(units.size());
  const double upem = impl_->upem;
  for (const UnitGlyph& u : units) {
    Glyph g;
    g.id = u.id;
    g.cluster = u.cluster;
    g.advance = u.advance / upem + options.letterSpacing;
    g.xOffset = static_cast<float>(u.xOffset / upem);
    g.yOffset = static_cast<float>(u.yOffset / upem);
    glyphs.push_back(g);
  }
  return glyphs;
}

std::vector<Glyph> Face::ShapeUncached(std::string_view text, const ShapeOptions& options) const {
  std::vector<UnitGlyph> units;
  ShapeUnits(text, options, units);
  return FromUnits(units, options);
}

double Face::Measure(std::string_view text, const ShapeOptions& options) const {
  double width = 0;
  for (const Glyph& g : Shape(text, options)) width += g.advance;
  return width;
}

std::string_view Face::FileData() const {
  unsigned length = 0;
  const char* data = hb_blob_get_data(impl_->blob, &length);
  return std::string_view(data ? data : "", length);
}

unsigned Face::Index() const { return hb_face_get_index(impl_->face); }

std::shared_ptr<Face> Face::WithVariations(const std::vector<Axis>& axes) const {
  if (!description_.variable || axes.empty()) return std::const_pointer_cast<Face>(shared_from_this());
  std::shared_ptr<Face> result(new Face());
  result->parent_ = shared_from_this();
  result->variations_ = axes;
  result->description_ = description_;
  result->impl_ = std::make_unique<Impl>();
  Impl& impl = *result->impl_;
  impl.blob = hb_blob_reference(impl_->blob);
  impl.face = hb_face_reference(impl_->face);
  impl.upem = impl_->upem;
  impl.font = hb_font_create(impl.face);
  hb_font_set_scale(impl.font, static_cast<int>(impl.upem), static_cast<int>(impl.upem));
  hb_ot_font_set_funcs(impl.font);
  std::vector<hb_variation_t> variations;
  for (const Axis& axis : axes) {
    if (axis.tag.size() != 4) continue;
    hb_variation_t v;
    v.tag = hb_tag_from_string(axis.tag.c_str(), 4);
    v.value = static_cast<float>(axis.value);
    variations.push_back(v);
  }
  hb_font_set_variations(impl.font, variations.data(), static_cast<unsigned>(variations.size()));
  result->ReadMetrics();
  return result;
}

std::string Face::Outline(uint32_t glyph) const {
  struct State {
    std::string out;
    double upem;
  } state;
  state.upem = impl_->upem;
  static hb_draw_funcs_t* funcs = [] {
    hb_draw_funcs_t* f = hb_draw_funcs_create();
    hb_draw_funcs_set_move_to_func(f, [](hb_draw_funcs_t*, void* data, hb_draw_state_t*, float x, float y, void*) {
      State* s = static_cast<State*>(data);
      s->out += "M " + std::to_string(x / s->upem) + " " + std::to_string(y / s->upem) + " ";
    }, nullptr, nullptr);
    hb_draw_funcs_set_line_to_func(f, [](hb_draw_funcs_t*, void* data, hb_draw_state_t*, float x, float y, void*) {
      State* s = static_cast<State*>(data);
      s->out += "L " + std::to_string(x / s->upem) + " " + std::to_string(y / s->upem) + " ";
    }, nullptr, nullptr);
    hb_draw_funcs_set_quadratic_to_func(f, [](hb_draw_funcs_t*, void* data, hb_draw_state_t*, float cx, float cy, float x, float y, void*) {
      State* s = static_cast<State*>(data);
      s->out += "Q " + std::to_string(cx / s->upem) + " " + std::to_string(cy / s->upem) + " " + std::to_string(x / s->upem) + " " + std::to_string(y / s->upem) + " ";
    }, nullptr, nullptr);
    hb_draw_funcs_set_cubic_to_func(f, [](hb_draw_funcs_t*, void* data, hb_draw_state_t*, float c1x, float c1y, float c2x, float c2y, float x, float y, void*) {
      State* s = static_cast<State*>(data);
      s->out += "C " + std::to_string(c1x / s->upem) + " " + std::to_string(c1y / s->upem) + " " + std::to_string(c2x / s->upem) + " " + std::to_string(c2y / s->upem) + " " +
                std::to_string(x / s->upem) + " " + std::to_string(y / s->upem) + " ";
    }, nullptr, nullptr);
    hb_draw_funcs_set_close_path_func(f, [](hb_draw_funcs_t*, void* data, hb_draw_state_t*, void*) { static_cast<State*>(data)->out += "Z "; }, nullptr, nullptr);
    hb_draw_funcs_make_immutable(f);
    return f;
  }();
  hb_font_draw_glyph(impl_->font, glyph, funcs, &state);
  return state.out;
}

}  // namespace solar::font
