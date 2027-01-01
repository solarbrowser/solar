/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// Inline layout (https://www.w3.org/TR/CSS22/visuren.html#inline-formatting, https://www.w3.org/TR/css-text-3/): the text and inline boxes of a
// block container, broken into lines and placed on them.
#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>

#include "solar/layout/Internal.h"
#include "solar/css/Fonts.h"
#include "solar/css/Tokenizer.h"
#include "solar/text/Unicode.h"

namespace solar::layout {

namespace {

constexpr double kEpsilon = 0.0005;

// ---- Text ----

char32_t DecodeAt(const std::string& s, size_t& i) {
  const unsigned char c = static_cast<unsigned char>(s[i]);
  char32_t cp;
  int extra;
  if (c < 0x80) { cp = c; extra = 0; }
  else if ((c >> 5) == 6) { cp = c & 0x1f; extra = 1; }
  else if ((c >> 4) == 14) { cp = c & 0x0f; extra = 2; }
  else if ((c >> 3) == 30) { cp = c & 0x07; extra = 3; }
  else { ++i; return 0xFFFD; }
  ++i;
  for (int k = 0; k < extra && i < s.size(); ++k, ++i) cp = (cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3f);
  return cp;
}

void AppendCp(std::string& out, char32_t c) { solar::css::AppendUtf8(out, c); }

bool IsCjk(char32_t c) {
  return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0x20000 && c <= 0x3FFFF) ||
         (c >= 0x3000 && c <= 0x30FF);
}
bool IsClosingPunct(char32_t c) {
  switch (c) {
    case 0x3001: case 0x3002: case 0xFF0C: case 0xFF0E: case 0xFF1A: case 0xFF1B: case 0xFF01: case 0xFF1F: case 0xFF09: case 0x300D: case 0x300F: case 0x3011:
    case 0x3009: case 0x300B: case 0x30FC: case 0x3005: return true;
    default: return false;
  }
}
bool IsOpeningPunct(char32_t c) {
  switch (c) { case 0xFF08: case 0x300C: case 0x300E: case 0x3010: case 0x3008: case 0x300A: return true; default: return false; }
}
bool IsCombining(char32_t c) {
  return (c >= 0x300 && c <= 0x36F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) || (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE00 && c <= 0xFE0F) ||
         (c >= 0xFE20 && c <= 0xFE2F) || c == 0x200D || (c >= 0x0900 && c <= 0x0903) || (c >= 0x093A && c <= 0x094F);
}
bool IsAlnum(char32_t c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0xC0; }
bool IsSpaceChar(char32_t c) { return c == ' ' || c == '\t' || c == 0x1680 || (c >= 0x2000 && c <= 0x2006) || (c >= 0x2008 && c <= 0x200A) || c == 0x205F || c == 0x3000; }

char32_t ToUpper(char32_t c) {
  if (c >= 'a' && c <= 'z') return c - 32;
  if ((c >= 0xE0 && c <= 0xFE && c != 0xF7)) return c - 32;
  if (c >= 0x100 && c <= 0x17F && (c & 1) && c != 0x131 && c != 0x138 && c != 0x149) return c - 1;
  if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 32;
  if (c >= 0x430 && c <= 0x44F) return c - 32;
  if (c >= 0x450 && c <= 0x45F) return c - 80;
  return c;
}
char32_t ToLower(char32_t c) {
  if (c >= 'A' && c <= 'Z') return c + 32;
  if ((c >= 0xC0 && c <= 0xDE && c != 0xD7)) return c + 32;
  if (c >= 0x100 && c <= 0x17F && !(c & 1) && c != 0x130 && c != 0x138) return c + 1;
  if (c >= 0x391 && c <= 0x3A9) return c + 32;
  if (c >= 0x410 && c <= 0x42F) return c + 32;
  if (c >= 0x400 && c <= 0x40F) return c + 80;
  return c;
}

std::string Transform(const std::string& text, TextTransform transform, const std::string& language) {
  switch (transform) {
    case TextTransform::Uppercase: return text::ChangeCase(text, text::CaseMode::Upper, language);
    case TextTransform::Lowercase: return text::ChangeCase(text, text::CaseMode::Lower, language);
    case TextTransform::Capitalize: return text::ChangeCase(text, text::CaseMode::Title, language);
    default: return text;
  }
}

// ---- Fonts ----

struct FontSet {
  std::vector<std::shared_ptr<font::Face>> faces;
  font::Request request;
  std::unordered_map<char32_t, std::shared_ptr<font::Face>> characters;  // which font each character that was asked for is drawn with
  // The same for the ASCII characters, without the search (the entries of `characters`, which do not move).
  const std::shared_ptr<font::Face>* ascii[128] = {};
};

struct FontKey {
  std::string family;
  int weight;
  bool italic;
  int stretch;
  bool operator<(const FontKey& o) const { return std::tie(family, weight, italic, stretch) < std::tie(o.family, o.weight, o.italic, o.stretch); }
};

struct Metrics {
  double ascent = 0, descent = 0, lineGap = 0, xHeight = 0;
};

// The fonts asked for in one document, kept until what answers for its fonts changes (looked at when the document has changed: a change of the elements alone leaves them, and
// finding them again at each was a sixth of the layouts of a page that changes all the time).
struct FontCache {
  std::map<FontKey, std::shared_ptr<FontSet>> sets;
  uint64_t stamp = 0;
  uint64_t arrivals = 0;
  std::map<std::pair<const font::Face*, int>, Metrics> metrics;
  dom::Document* document = nullptr;
  uint64_t version = 0;
  // The set asked for last: the boxes of a paragraph ask for the same one, over and over (the metrics of each piece of a line ask it).
  const FontKey* lastKey = nullptr;
  const std::shared_ptr<FontSet>* lastSet = nullptr;
};

FontCache& Cache() {
  static FontCache cache;
  return cache;
}

// (The set is held in the cache until the fonts of the document change, which a font fetched for a character can do: a caller that asks for a face for a
// character holds the set with a copy.)
const std::shared_ptr<FontSet>& FontsOf(LayoutContext& lc, const BoxStyle& style) {
  FontCache& cache = Cache();
  dom::Document* document = lc.tree.root ? static_cast<dom::Document*>(lc.tree.root->node) : nullptr;
  const uint64_t version = dom::DocumentVersion();
  if (cache.document != document || cache.version != version || cache.arrivals != solar::css::FontArrivals()) {
    cache.arrivals = solar::css::FontArrivals();
    const uint64_t stamp = document ? solar::css::DocumentFontsStamp(document) : 0;
    if (cache.document != document || cache.stamp != stamp) {
      cache.sets.clear();
      cache.lastKey = nullptr;
      cache.lastSet = nullptr;
    }
    cache.document = document;
    cache.version = version;
    cache.stamp = stamp;
  }
  if (const FontKey* last = cache.lastKey; last && last->weight == style.fontWeight && last->italic == style.italic && last->stretch == static_cast<int>(style.fontStretch) &&
      last->family == style.fontFamily) {
    return *cache.lastSet;
  }
  const FontKey key{style.fontFamily, style.fontWeight, style.italic, static_cast<int>(style.fontStretch)};
  auto found = cache.sets.find(key);
  if (found != cache.sets.end()) {
    cache.lastKey = &found->first;
    cache.lastSet = &found->second;
    return found->second;
  }
  auto set = std::make_shared<FontSet>();
  set->request = solar::css::MakeFontRequest(style.fontFamily, style.fontWeight, style.fontStretch, style.italic);
  const solar::css::LayoutFontLoads unwaited;
  set->faces = solar::css::FontsForRequest(document, set->request);
  // (The fonts were looked for with script let run, which may have asked for sets and cleared them: what is put in is found again.)
  const auto placed = cache.sets.emplace(key, std::move(set)).first;
  cache.lastKey = &placed->first;
  cache.lastSet = &placed->second;
  return placed->second;
}

// The font a character of text in these is drawn with: one of the families named, else any that has it. (Held by the caller: a font that is fetched for it lets script run,
// which may ask for fonts again.)
const std::shared_ptr<font::Face>& FaceFor(FontSet& set, dom::Document* document, char32_t codePoint) {
  if (codePoint < 128 && set.ascii[codePoint]) return *set.ascii[codePoint];
  if (const auto known = set.characters.find(codePoint); known != set.characters.end()) {
    if (codePoint < 128) set.ascii[codePoint] = &known->second;
    return known->second;
  }
  const solar::css::LayoutFontLoads unwaited;
  std::shared_ptr<font::Face> face = solar::css::FaceForCharacter(document, set.request, codePoint);
  if (!face) {
    for (const auto& f : set.faces) {
      if (f->HasGlyph(codePoint)) { face = f; break; }
    }
  }
  if (!face) face = font::Database::System().Fallback(codePoint, set.request);
  if (!face && !set.faces.empty()) face = set.faces[0];
  const auto placed = set.characters.emplace(codePoint, std::move(face)).first;
  if (codePoint < 128) set.ascii[codePoint] = &placed->second;
  return placed->second;
}

// The metrics of the primary font at the style's size, with ascent and descent rounded as the engines that sized the tests do.
Metrics MetricsFor(const font::Face* face, double size) {
  Metrics m;
  if (!face) {
    m.ascent = std::round(size * 0.8);
    m.descent = std::round(size * 0.2);
    m.xHeight = size * 0.5;
    return m;
  }
  const font::Metrics& fm = face->metrics();
  m.ascent = std::round(fm.ascent * size);
  m.descent = std::round(fm.descent * size);
  m.lineGap = fm.lineGap * size;
  m.xHeight = fm.xHeight * size;
  return m;
}

// ---- Items ----

struct Run {
  size_t begin, end;  // byte range in the text box's processed text
  bool rtl = false;   // shaped right to left
  std::shared_ptr<font::Face> face;
  std::vector<font::Glyph> glyphs;  // clusters relative to the processed text
  // The order of the clusters of the glyphs, found when it is first asked (the glyphs of a word are looked for in a run that holds a paragraph: by search and not by going through all of it).
  int8_t clusterOrder = 0;  // 0 not looked at, 1 ascending, 2 descending, 3 neither
  int8_t ClusterOrder() {
    if (clusterOrder == 0) {
      bool up = true, down = true;
      for (size_t i = 1; i < glyphs.size() && (up || down); ++i) {
        if (glyphs[i].cluster < glyphs[i - 1].cluster) up = false;
        if (glyphs[i].cluster > glyphs[i - 1].cluster) down = false;
      }
      clusterOrder = up ? 1 : down ? 2 : 3;
    }
    return clusterOrder;
  }
};

struct TextData {
  Box* box = nullptr;
  std::vector<uint8_t> levels;  // the bidi level of each byte of the processed text; empty when the paragraph has no bidirectional text
  std::vector<Run> runs;
  double size = 16;
  double letterSpacing = 0, wordSpacing = 0;
  // The width of the glyphs before each byte, made when the first width is asked (the runs do not change after they are shaped): any [b, e) is then a difference.
  mutable std::vector<double> widthBefore;
};

// How wide [b, e) of the box's text is.
double WidthOf(const TextData& data, size_t b, size_t e) {
  if (data.widthBefore.empty()) {
    const size_t size = data.box ? data.box->processed.size() : 0;
    std::vector<double> before(size + 2, 0);
    for (const Run& run : data.runs) {
      for (const font::Glyph& g : run.glyphs) {
        if (g.cluster <= size) before[g.cluster + 1] += g.advance * data.size;
      }
    }
    for (size_t i = 1; i < before.size(); ++i) before[i] += before[i - 1];
    data.widthBefore = std::move(before);
  }
  const size_t last = data.widthBefore.size() - 1;
  const size_t from = std::min(b, last), to = std::min(e, last);
  return to > from ? static_cast<double>(data.widthBefore[to] - data.widthBefore[from]) : 0;
}

struct Atom {
  enum class Kind { Text, Open, Close, Atomic, Break, OutOfFlow } kind = Kind::Text;
  Box* box = nullptr;
  TextData* data = nullptr;
  size_t begin = 0, end = 0;
  double width = 0;           // all of it
  double trailing = 0;        // the spaces at its end that go when it ends a line
  size_t trailingBytes = 0;
  bool breakAfter = false;    // a line may end after it
  bool forced = false;        // a line must end after it
  uint8_t level = 0;          // its bidi level (for a text atom: see its TextData)
  bool controlled = false;    // (Open/Close) the box has bidi controls of its own, and so is a boundary of runs
  double leading = 0;         // (Open/Close) the edges
};

// What is known about a position in the text for breaking.
struct IfcText {
  std::string all;
  std::vector<char> breakAfter;  // by byte offset of the end of a character: a line may end there
};

struct Collector {
  LayoutContext& lc;
  Box& container;
  std::vector<std::unique_ptr<TextData>> texts;
  std::vector<Atom> atoms;
  // processing state
  bool lastWasSpace = true;
  std::string all;                 // the concatenation, for break opportunities
  struct Mark { size_t atomIndex; size_t offset; };
  std::vector<size_t> atomStart;   // offset in `all` of each atom's start
  std::vector<Box*> floatsAndOthers;
  bool bidiActive = false;         // the paragraph has text of both directions, or explicit directions
  uint8_t paragraphLevel = 0;

  Collector(LayoutContext& l, Box& c) : lc(l), container(c) {}

  // The text after white space processing.
  // Whether collapsing leaves the text as it is (no tab, newline, return or form feed, no two spaces together, no space at its start after one), as most text is: then it is
  // not made again, a byte at a time with where each came from.
  bool CollapsesToItself(const std::string& in) const {
    static const bool off = std::getenv("SOLAR_NO_SAME_TEXT") != nullptr;
    if (off || (lastWasSpace && !in.empty() && in[0] == ' ')) return false;
    char before = 0;
    for (const char c : in) {
      if (c == '\t' || c == '\n' || c == '\r' || c == '\f' || (c == ' ' && before == ' ')) return false;
      before = c;
    }
    return true;
  }

  // The text as it is laid out; `same` when that is the box's text as it is.
  std::string Process(Box& text, bool& same) {
    const BoxStyle& s = *text.style;
    std::string transformed;
    const bool transforms = s.textTransform == TextTransform::Uppercase || s.textTransform == TextTransform::Lowercase || s.textTransform == TextTransform::Capitalize;
    same = false;
    if (!transforms && s.whiteSpaceCollapse == WhiteSpaceCollapse::Collapse && CollapsesToItself(text.text.str())) {
      if (!text.text.str().empty()) lastWasSpace = text.text.str().back() == ' ';
      text.processedSource.reset();
      same = true;
      return std::string();
    }
    if (transforms) transformed = Transform(text.text, s.textTransform, s.lang);
    const std::string& in = transforms ? transformed : text.text.str();
    std::string out;
    out.reserve(in.size());
    // (Made in a vector of the collector's, and kept in the box only when it is not each byte to itself.)
    std::vector<uint32_t>& source = sourceScratch;
    source.clear();
    source.reserve(in.size() + 1);
    switch (s.whiteSpaceCollapse) {
      case WhiteSpaceCollapse::Collapse:
        for (size_t i = 0; i < in.size();) {
          const char c = in[i];
          if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
            if (!lastWasSpace) {
              out += ' ';
              source.push_back(static_cast<uint32_t>(i));
            }
            lastWasSpace = true;
            ++i;
          } else {
            size_t j = i;
            const char32_t cp = DecodeAt(in, j);
            (void)cp;
            out.append(in, i, j - i);
            for (size_t k = i; k < j; ++k) source.push_back(static_cast<uint32_t>(k));
            i = j;
            lastWasSpace = false;
          }
        }
        break;
      case WhiteSpaceCollapse::PreserveBreaks:
        for (size_t i = 0; i < in.size();) {
          const char c = in[i];
          if (c == '\n') {
            while (!out.empty() && out.back() == ' ') {
              out.pop_back();
              source.pop_back();
            }
            out += '\n';
            source.push_back(static_cast<uint32_t>(i));
            lastWasSpace = true;
            ++i;
          } else if (c == ' ' || c == '\t' || c == '\r' || c == '\f') {
            if (!lastWasSpace) {
              out += ' ';
              source.push_back(static_cast<uint32_t>(i));
            }
            lastWasSpace = true;
            ++i;
          } else {
            size_t j = i;
            DecodeAt(in, j);
            out.append(in, i, j - i);
            for (size_t k = i; k < j; ++k) source.push_back(static_cast<uint32_t>(k));
            i = j;
            lastWasSpace = false;
          }
        }
        break;
      case WhiteSpaceCollapse::PreserveSpaces:
        for (size_t k = 0; k < in.size(); ++k) {
          out += (in[k] == '\n' || in[k] == '\r') ? ' ' : in[k];
          source.push_back(static_cast<uint32_t>(k));
        }
        lastWasSpace = false;
        break;
      default:
        for (size_t k = 0; k < in.size(); ++k) {
          if (in[k] == '\r') continue;
          out += in[k];
          source.push_back(static_cast<uint32_t>(k));
        }
        lastWasSpace = false;
        break;
    }
    source.push_back(static_cast<uint32_t>(in.size()));
    // (The bytes it came from only go up: as many as there were is each byte from itself.)
    if (source.size() == in.size() + 1 && out.size() == in.size()) text.processedSource.reset();
    else text.processedSource = std::make_unique<std::vector<uint32_t>>(source.begin(), source.end());
    return out;
  }
  std::vector<uint32_t> sourceScratch;

  void Collect(Box& parent) {
    for (auto& childPtr : parent.children) {
      Box& child = *childPtr;
      if (child.outsideMarker) continue;
      if (child.IsOutOfFlow()) {
        Atom a;
        a.kind = Atom::Kind::OutOfFlow;
        a.box = &child;
        atomStart.push_back(all.size());
        atoms.push_back(a);
        continue;
      }
      switch (child.kind) {
        case Box::Kind::Text: AddText(child); break;
        case Box::Kind::LineBreak: {
          Atom a;
          a.kind = Atom::Kind::Break;
          a.box = &child;
          a.breakAfter = true;
          a.forced = true;
          atomStart.push_back(all.size());
          all += '\n';
          atoms.push_back(a);
          lastWasSpace = true;
          break;
        }
        case Box::Kind::Inline: {
          Atom open;
          open.kind = Atom::Kind::Open;
          open.box = &child;
          atomStart.push_back(all.size());
          atoms.push_back(open);
          Collect(child);
          Atom close;
          close.kind = Atom::Kind::Close;
          close.box = &child;
          atomStart.push_back(all.size());
          atoms.push_back(close);
          break;
        }
        case Box::Kind::Block: {
          // An atomic inline.
          Atom a;
          a.kind = Atom::Kind::Atomic;
          a.box = &child;
          atomStart.push_back(all.size());
          AppendCp(all, 0xFFFC);
          atoms.push_back(a);
          lastWasSpace = false;
          break;
        }
      }
    }
  }

  void AddText(Box& box) {
    bool same = false;
    std::string made = Process(box, same);
    if (same || made == box.text.str()) box.processed = box.text;  // (the characters are shared: nothing was collapsed or transformed, as in most text)
    else box.processed = std::move(made);
    if (box.processed.empty()) return;
    auto data = std::make_unique<TextData>();
    data->box = &box;
    data->size = box.style->fontSize;
    data->letterSpacing = box.style->letterSpacing;
    data->wordSpacing = box.style->wordSpacing;
    // One atom for the whole text for now; it is split at break opportunities once those are known.
    Atom a;
    a.kind = Atom::Kind::Text;
    a.box = &box;
    a.data = data.get();
    a.begin = 0;
    a.end = box.processed.size();
    atomStart.push_back(all.size());
    all += box.processed;
    atoms.push_back(a);
    texts.push_back(std::move(data));
  }

  // What the paragraph's text is once the whole of it has been collected: its bidi levels, and then the shapes.
  void Finish() {
    AnalyzeBidi();
    for (auto& text : texts) Shape(*text);
  }

  // The control characters of UAX #9 that a box with this unicode-bidi stands for at its start and its end.
  static void BoxControls(const BoxStyle& s, std::u32string& open, std::u32string& close) {
    const bool rtl = s.direction == Direction::Rtl;
    switch (s.unicodeBidi) {
      case UnicodeBidi::Normal: break;
      case UnicodeBidi::Embed: open += rtl ? U'\u202B' : U'\u202A'; close += U'\u202C'; break;
      case UnicodeBidi::Isolate: open += rtl ? U'\u2067' : U'\u2066'; close += U'\u2069'; break;
      case UnicodeBidi::BidiOverride: open += rtl ? U'\u202E' : U'\u202D'; close += U'\u202C'; break;
      case UnicodeBidi::IsolateOverride:
        open += rtl ? U'\u2067' : U'\u2066';
        open += rtl ? U'\u202E' : U'\u202D';
        close += U'\u202C';
        close += U'\u2069';
        break;
      case UnicodeBidi::Plaintext: open += U'\u2068'; close += U'\u2069'; break;
    }
  }

  void AnalyzeBidi() {
    const BoxStyle& cs = *container.style;
    // (Only something right to left makes the levels other than all even: an embedding, an isolate or an override that is left to right, over text with
    // no character of a right-to-left class and no control, leaves every character at an even level, which is the order and the direction of text
    // without them. The HTML sheet makes nearly every block an isolate — p, div, li, td — and every paragraph of a page was resolved for that.)
    bool need = cs.direction == Direction::Rtl;
    for (size_t i = 0; i < atoms.size() && !need; ++i) {
      const Atom& a = atoms[i];
      if (a.kind == Atom::Kind::Open && a.box->style->unicodeBidi != UnicodeBidi::Normal && a.box->style->direction == Direction::Rtl) need = true;
      if (a.kind != Atom::Kind::Text) continue;
      const std::string& t = a.box->processed;
      for (size_t k = 0; k < t.size() && !need;) {
        if (static_cast<unsigned char>(t[k]) < 0x80) {
          ++k;
          continue;
        }
        const char32_t cp = DecodeAt(t, k);
        const text::BidiClass c = text::BidiClassOf(cp);
        if (c == text::BidiClass::R || c == text::BidiClass::AL || c == text::BidiClass::AN || (c >= text::BidiClass::LRE && c <= text::BidiClass::PDI && c != text::BidiClass::BN)) need = true;
      }
    }
    if (!need) return;
    // The paragraph as code points, with the controls the boxes stand for.
    std::u32string paragraph;
    struct Source {
      int atom;
      size_t byte;
      size_t length;
    };
    std::vector<Source> source;
    const auto push = [&](char32_t c, int atom, size_t byte, size_t length) {
      paragraph += c;
      source.push_back({atom, byte, length});
    };
    std::vector<long> firstControl(atoms.size(), -1), lastControl(atoms.size(), -1), nextChar(atoms.size(), -1);
    const bool containerRtl = cs.direction == Direction::Rtl;
    if (cs.unicodeBidi == UnicodeBidi::BidiOverride || cs.unicodeBidi == UnicodeBidi::IsolateOverride) push(containerRtl ? U'\u202E' : U'\u202D', -1, 0, 0);
    for (size_t i = 0; i < atoms.size(); ++i) {
      const Atom& a = atoms[i];
      nextChar[i] = static_cast<long>(paragraph.size());
      switch (a.kind) {
        case Atom::Kind::Open: {
          std::u32string open, close;
          BoxControls(*a.box->style, open, close);
          for (size_t c = 0; c < open.size(); ++c) {
            if (c == 0) firstControl[i] = static_cast<long>(paragraph.size());
            push(open[c], -1, 0, 0);
          }
          break;
        }
        case Atom::Kind::Close: {
          std::u32string open, close;
          BoxControls(*a.box->style, open, close);
          for (size_t c = 0; c < close.size(); ++c) {
            if (c == 0) firstControl[i] = static_cast<long>(paragraph.size());
            push(close[c], -1, 0, 0);
            lastControl[i] = static_cast<long>(paragraph.size()) - 1;
          }
          break;
        }
        case Atom::Kind::Text: {
          const std::string& t = a.box->processed;
          for (size_t k = 0; k < t.size();) {
            const size_t start = k;
            const char32_t cp = DecodeAt(t, k);
            push(cp, static_cast<int>(i), start, k - start);
          }
          break;
        }
        case Atom::Kind::Atomic: push(0xFFFC, static_cast<int>(i), 0, 0); break;
        case Atom::Kind::Break: push(0x2028, static_cast<int>(i), 0, 0); break;
        case Atom::Kind::OutOfFlow: break;
      }
    }
    if (paragraph.empty()) return;
    const int base = cs.unicodeBidi == UnicodeBidi::Plaintext ? 2 : containerRtl ? 1 : 0;
    const text::BidiResult resolved = text::ResolveBidi(paragraph, base);
    bidiActive = true;
    paragraphLevel = resolved.paragraphLevel;
    for (auto& text : texts) text->levels.assign(text->box->processed.size(), resolved.paragraphLevel);
    std::unordered_map<const Box*, TextData*> dataOf;
    for (auto& text : texts) dataOf[text->box] = text.get();
    for (size_t j = 0; j < source.size(); ++j) {
      const Source& src = source[j];
      if (src.atom < 0) continue;
      Atom& a = atoms[static_cast<size_t>(src.atom)];
      if (a.kind == Atom::Kind::Text) {
        TextData* data = a.data;
        for (size_t b = 0; b < src.length && src.byte + b < data->levels.size(); ++b) data->levels[src.byte + b] = resolved.levels[j];
      } else {
        a.level = resolved.levels[j];
      }
    }
    // The edges of a box are at the embedding level it is in.
    for (size_t i = 0; i < atoms.size(); ++i) {
      Atom& a = atoms[i];
      if (a.kind != Atom::Kind::Open && a.kind != Atom::Kind::Close) continue;
      long at = -1;
      if (a.kind == Atom::Kind::Open) at = firstControl[i] >= 0 ? firstControl[i] : (nextChar[i] < static_cast<long>(paragraph.size()) ? nextChar[i] : -1);
      else at = lastControl[i] >= 0 ? lastControl[i] : (nextChar[i] > 0 ? nextChar[i] - 1 : -1);
      a.level = at >= 0 ? resolved.explicitLevels[static_cast<size_t>(at)] : resolved.paragraphLevel;
      a.controlled = a.kind == Atom::Kind::Open ? firstControl[i] >= 0 : lastControl[i] >= 0;
      // A control stands for the box itself: the level outside it.
      if (a.kind == Atom::Kind::Close && lastControl[i] >= 0) a.level = resolved.levels[static_cast<size_t>(lastControl[i])];
      if (a.kind == Atom::Kind::Open && firstControl[i] >= 0) a.level = resolved.levels[static_cast<size_t>(firstControl[i])];
    }
  }

  void Shape(TextData& data) {
    Box& box = *data.box;
    const std::shared_ptr<FontSet> held = FontsOf(lc, *box.style);
    const FontSet& set = *held;
    const std::string& text = box.processed;
    dom::Document* document = lc.tree.root ? static_cast<dom::Document*>(lc.tree.root->node) : nullptr;
    // Split into runs by the face that has the character.
    size_t runBegin = 0;
    std::shared_ptr<font::Face> runFace;
    bool runRtl = false;
    const auto flush = [&](size_t end) {
      if (end <= runBegin || !runFace) return;
      font::ShapeOptions options;
      options.kerning = true;
      options.rightToLeft = runRtl;
      Run run;
      run.begin = runBegin;
      run.end = end;
      run.rtl = runRtl;
      run.face = runFace;
      run.glyphs = runFace->Shape(std::string_view(text).substr(runBegin, end - runBegin), options);
      for (font::Glyph& g : run.glyphs) g.cluster += static_cast<uint32_t>(runBegin);
      // tabs and word spacing
      data.runs.push_back(std::move(run));
    };
    const bool levels = !data.levels.empty();
    for (size_t i = 0; i < text.size();) {
      const size_t start = i;
      // (A printable ASCII character with its face known, in left to right text: what is below comes to that face, and the run goes on while it is the same.)
      if (const unsigned char b = static_cast<unsigned char>(text[i]); b >= 0x20 && b < 0x7F && set.ascii[b] && !levels) {
        const std::shared_ptr<font::Face>* face = set.ascii[b];
        if (*face != runFace || runRtl) {
          flush(start);
          runBegin = start;
          runFace = *face;
          runRtl = false;
        }
        ++i;
        continue;
      }
      const char32_t cp = DecodeAt(text, i);
      // (A mark or a line's end is drawn with the first font; a mark then with what is before it, below.)
      // (By reference: a face for each character was a count up and down of it.)
      const std::shared_ptr<font::Face>* face = (IsCombining(cp) || cp == '\n') && !set.faces.empty() ? &set.faces[0] : &FaceFor(*held, document, cp);
      // Combining marks and joiners stay with the face of the character before them.
      if (IsCombining(cp) && runFace) face = &runFace;
      const bool rtl = !data.levels.empty() && start < data.levels.size() && (data.levels[start] & 1);
      if (*face != runFace || (runFace && rtl != runRtl)) {
        flush(start);
        runBegin = start;
        runFace = *face;
        runRtl = rtl;
      }
    }
    flush(text.size());
    // Letter spacing goes on every glyph and word spacing on the spaces: in the advances, so that what is measured is what is drawn.
    if (data.letterSpacing != 0 || data.wordSpacing != 0) {
      for (Run& run : data.runs) {
        for (font::Glyph& g : run.glyphs) {
          g.advance += data.letterSpacing / data.size;
          if (g.cluster < text.size() && (text[g.cluster] == ' ' || static_cast<unsigned char>(text[g.cluster]) == 0xA0)) g.advance += data.wordSpacing / data.size;
        }
      }
    }
  }
};

void FindBreaks(const std::string& all, const BoxStyle& containerStyle, std::vector<char>& breakAfter) {
  text::LineBreakOptions options;
  options.strictness = containerStyle.lineBreak == 1 ? text::LineBreakOptions::Strictness::Loose : containerStyle.lineBreak == 2 ? text::LineBreakOptions::Strictness::Strict :
                       containerStyle.lineBreak == 3 ? text::LineBreakOptions::Strictness::Anywhere : text::LineBreakOptions::Strictness::Normal;
  options.words = containerStyle.wordBreak == WordBreak::BreakAll ? text::LineBreakOptions::Words::BreakAll : containerStyle.wordBreak == WordBreak::KeepAll ? text::LineBreakOptions::Words::KeepAll :
                  text::LineBreakOptions::Words::Normal;
  options.japaneseOrChinese = containerStyle.lang.rfind("ja", 0) == 0 || containerStyle.lang.rfind("zh", 0) == 0;
  breakAfter = text::FindLineBreaks(all, options);
  // Spaces are where lines end when the style keeps them (break-spaces): the algorithm allows a break after the last of a run only.
  if (containerStyle.whiteSpaceCollapse == WhiteSpaceCollapse::BreakSpaces) {
    for (size_t i = 0; i < all.size(); ++i) if (all[i] == ' ') breakAfter[i + 1] = 1;
  }
  // A newline in the text ends the line whatever the algorithm says of it.
  for (size_t i = 0; i < all.size(); ++i) if (all[i] == '\n') breakAfter[i + 1] = 1;
}

// ---- Lines ----

struct StackEntry {
  Box* box;
  double startX;       // where this fragment of the box began on the line
  bool used = false;
  bool continued = false;  // began on an earlier line
};

struct LineBuilder {
  LayoutContext& lc;
  Box& container;
  const BoxStyle& style;
  double width;  // content width

  std::vector<Atom>& atoms;
  size_t next = 0;
  double y = 0;  // top of the next line, in the content box
  bool firstLine = true;

  LineBuilder(LayoutContext& l, Box& c, double w, std::vector<Atom>& a) : lc(l), container(c), style(*c.style), width(w), atoms(a) {}
};

double MarginPx(const BoxStyle& s, int side, double basis) { return s.margin[side].IsAuto() ? 0 : s.margin[side].Resolve(basis); }

// The vertical extents of one inline box or piece, from the line's baseline.
struct Extent {
  double above = 0, below = 0;
  bool top = false, bottom = false;
};

Metrics BoxMetrics(LayoutContext& lc, const BoxStyle& style, double& lineHeight) {
  const FontSet& set = *FontsOf(lc, style);
  Metrics m = MetricsFor(set.faces.empty() ? nullptr : set.faces[0].get(), style.fontSize);
  // Vertical text whose glyphs stand up (or are mixed) sits on the central baseline: as much of the em box on either side.
  if ((style.writingMode == WritingMode::VerticalRl || style.writingMode == WritingMode::VerticalLr) && !style.sidewaysText) {
    const double half = (m.ascent + m.descent) / 2;
    m.ascent = m.descent = half;
  }
  if (style.lineHeight.IsAuto()) lineHeight = m.ascent + m.descent + m.lineGap;
  else lineHeight = style.lineHeight.value;
  return m;
}

}  // namespace

std::shared_ptr<font::Face> PrimaryFace(LayoutContext& lc, const Box& box) {
  const std::shared_ptr<FontSet> held = FontsOf(lc, *box.style);
  const FontSet& set = *held;
  return set.faces.empty() ? nullptr : set.faces[0];
}

std::shared_ptr<font::Face> FaceOf(Quanta::Context& ctx, Tree& tree, const Box& box) {
  if (!box.style) return nullptr;
  LayoutContext lc{ctx, tree, tree.viewportWidth, tree.viewportHeight};
  return PrimaryFace(lc, box);
}

std::shared_ptr<font::Face> FaceForText(Quanta::Context& ctx, Tree& tree, const Box& box, const std::string& text) {
  if (!box.style) return nullptr;
  LayoutContext lc{ctx, tree, tree.viewportWidth, tree.viewportHeight};
  const std::shared_ptr<FontSet> held = FontsOf(lc, *box.style);
  const FontSet& set = *held;
  if (set.faces.empty()) return nullptr;
  // A web font named first in the family list (Roboto, declared with @font-face) that is not loaded has no glyph for anything: the text of a control was
  // drawn with it as boxes, where the text of the page falls back one character at a time.
  char32_t missing = 0;
  for (const auto& face : set.faces) {
    char32_t lacking = 0;
    for (size_t i = 0; i < text.size();) {
      const char32_t cp = DecodeAt(text, i);
      if (cp == '\n' || cp == '\t' || IsCombining(cp)) continue;
      if (!face->HasGlyph(cp)) { lacking = cp; break; }
    }
    if (!lacking) return face;
    if (!missing) missing = lacking;
  }
  return FaceFor(*held, lc.tree.root ? static_cast<dom::Document*>(lc.tree.root->node) : nullptr, missing);
}

namespace {

// Splits each text atom at the break opportunities, makes chunks.
// The atoms of a chunk: a run of the atoms of the content (they come one after another), not a vector of their own — a chunk is mostly
// one word, and a vector each was an allocation for every word at every layout.
struct AtomRange {
  std::vector<Atom>* pool = nullptr;
  uint32_t first = 0, count = 0;
  Atom* begin() const { return pool->data() + first; }
  Atom* end() const { return pool->data() + first + count; }
  size_t size() const { return count; }
  bool empty() const { return count == 0; }
  Atom& operator[](size_t i) const { return (*pool)[first + i]; }
};

struct Chunk {
  AtomRange atoms;
  double width = 0;
  double trailing = 0;
  bool forced = false;
  bool hasContent = false;   // anything that makes a line non-empty
};

void MeasureAtom(LayoutContext& lc, Atom& a, double availableForAtomic) {
  switch (a.kind) {
    case Atom::Kind::Text: {
      a.width = WidthOf(*a.data, a.begin, a.end);
      // trailing collapsible spaces
      const std::string& t = a.box->processed;
      const WhiteSpaceCollapse mode = a.box->style->whiteSpaceCollapse;
      size_t e = a.end;
      double trailing = 0;
      size_t bytes = 0;
      if (mode == WhiteSpaceCollapse::Collapse || mode == WhiteSpaceCollapse::PreserveBreaks) {
        while (e > a.begin && t[e - 1] == ' ') { --e; ++bytes; }
        if (bytes) trailing = WidthOf(*a.data, e, a.end);
      } else if (mode == WhiteSpaceCollapse::Preserve || mode == WhiteSpaceCollapse::PreserveSpaces) {
        // Preserved spaces at the end of a line hang when wrapping, and are kept when not; both do not count for fit.
        if (a.box->style->wrap) {
          while (e > a.begin && t[e - 1] == ' ') { --e; ++bytes; }
          if (bytes) trailing = WidthOf(*a.data, e, a.end);
        }
      }
      a.trailing = trailing;
      a.trailingBytes = bytes;
      break;
    }
    case Atom::Kind::Open: {
      const BoxStyle& s = *a.box->style;
      Box& b = *a.box;
      const double cb = availableForAtomic;
      b.border = {s.border[0], s.border[1], s.border[2], s.border[3]};
      b.padding = {std::max(0.0, s.padding[0].Resolve(cb)), std::max(0.0, s.padding[1].Resolve(cb)), std::max(0.0, s.padding[2].Resolve(cb)), std::max(0.0, s.padding[3].Resolve(cb))};
      b.margin = {s.margin[0].IsAuto() ? 0 : s.margin[0].Resolve(cb), s.margin[1].IsAuto() ? 0 : s.margin[1].Resolve(cb), s.margin[2].IsAuto() ? 0 : s.margin[2].Resolve(cb),
                  s.margin[3].IsAuto() ? 0 : s.margin[3].Resolve(cb)};
      a.width = b.margin.left + b.border.left + b.padding.left;
      break;
    }
    case Atom::Kind::Close: {
      Box& b = *a.box;
      a.width = b.margin.right + b.border.right + b.padding.right;
      break;
    }
    case Atom::Kind::Atomic: {
      const double cbHeight = lc.inlineCbHeight;
      LayoutBlockLevel(lc, *a.box, availableForAtomic, cbHeight, true);
      lc.inlineCbHeight = cbHeight;
      a.width = a.box->margin.left + a.box->width + a.box->margin.right;
      break;
    }
    case Atom::Kind::Break: a.width = 0; break;
    case Atom::Kind::OutOfFlow: a.width = 0; break;
  }
}

}  // namespace

// (A box laid out again has its pieces made again.)
namespace {
// A block container's inline contents before they are broken into lines: processed, shaped, their levels and break opportunities found. Made for the sizes of the
// contents and kept for the layout of the container in the same layout, which is nearly always next (a flex or grid item is measured and then laid out): the text is
// then processed, shaped and gone through for breaks once and not twice. Only for a layout: let go of when it is done, and when a box goes.
struct Prepared {
  std::vector<std::unique_ptr<TextData>> texts;
  std::vector<Atom> atoms;
  std::string all;
  std::vector<size_t> atomStart;
  bool bidiActive = false;
  uint8_t paragraphLevel = 0;
  std::vector<char> breaks;
  size_t bytes = 0;
};

std::unique_ptr<Prepared> Prepare(LayoutContext& lc, Box& container) {
  auto made = std::make_unique<Prepared>();
  Collector collector(lc, container);
  collector.Collect(container);
  if (!collector.atoms.empty()) {
    collector.Finish();
    FindBreaks(collector.all, *container.style, made->breaks);
  }
  made->texts = std::move(collector.texts);
  made->atoms = std::move(collector.atoms);
  made->all = std::move(collector.all);
  made->atomStart = std::move(collector.atomStart);
  made->bidiActive = collector.bidiActive;
  made->paragraphLevel = collector.paragraphLevel;
  size_t bytes = sizeof(Prepared) + made->all.size() * 2 + made->atoms.size() * (sizeof(Atom) + sizeof(size_t));
  for (const auto& t : made->texts) {
    bytes += sizeof(TextData) + t->levels.size();
    for (const Run& r : t->runs) bytes += sizeof(Run) + r.glyphs.size() * sizeof(font::Glyph);
  }
  made->bytes = bytes;
  return made;
}

struct PreparedCache {
  std::unordered_map<const Box*, std::unique_ptr<Prepared>> kept;
  size_t bytes = 0;
};
thread_local PreparedCache g_prepared;
constexpr size_t kPreparedBudget = size_t(8) << 20;  // (a few MB at most at a time: what is kept is let go of as each container is laid out)

// What is kept for the container (taken: the caller has it), or null.
std::unique_ptr<Prepared> TakePrepared(const Box& container) {
  if (!g_preparedTextLive) return nullptr;
  const auto found = g_prepared.kept.find(&container);
  if (found == g_prepared.kept.end()) return nullptr;
  std::unique_ptr<Prepared> taken = std::move(found->second);
  g_prepared.bytes -= taken->bytes;
  g_prepared.kept.erase(found);
  g_preparedTextLive = g_prepared.kept.size();
  return taken;
}

// Whether what the container's inline contents come to is the same in its sizes and its layout: not when ::first-line styles them differently in each.
bool MayKeepPrepared(const Box& container) { return !container.R().firstLineStyle; }
}  // namespace

thread_local size_t g_preparedTextLive = 0;

void ForgetPreparedText(const Box* box) {
  const auto found = g_prepared.kept.find(box);
  if (found == g_prepared.kept.end()) return;
  g_prepared.bytes -= found->second->bytes;
  g_prepared.kept.erase(found);
  g_preparedTextLive = g_prepared.kept.size();
}

void ClearPreparedText() {
  if (!g_preparedTextLive) return;
  g_prepared.kept.clear();
  g_prepared.bytes = 0;
  g_preparedTextLive = 0;
}

static void ClearFragments(Box& box) {
  for (auto& child : box.children) {
    if (child->kind != Box::Kind::Inline && child->kind != Box::Kind::Text) continue;
    child->fragments.clear();
    ClearFragments(*child);
  }
}

namespace {
// The glyphs of [begin, end) of the text, for the piece of a line that it is: from each run it crosses, with the face of each stretch.
void TakeGlyphs(TextData& data, TextPiece& tp) {
  const size_t begin = tp.begin, end = tp.end;
  const auto range = [&](Run& run, auto&& each) {
    const int8_t order = run.ClusterOrder();
    if (order == 1) {
      // (A run is the paragraph, and a word is a few of its glyphs: found by search, not by going through the others.)
      auto at = std::lower_bound(run.glyphs.begin(), run.glyphs.end(), begin, [](const font::Glyph& g, size_t v) { return g.cluster < v; });
      for (; at != run.glyphs.end() && at->cluster < end; ++at) each(*at);
    } else if (order == 2) {
      auto at = std::partition_point(run.glyphs.begin(), run.glyphs.end(), [&](const font::Glyph& g) { return g.cluster >= end; });
      for (; at != run.glyphs.end() && at->cluster >= begin; ++at) each(*at);
    } else {
      for (const font::Glyph& g : run.glyphs) {
        if (g.cluster >= begin && g.cluster < end) each(g);
      }
    }
  };
  size_t count = 0, crossed = 0;
  // (Whether the piece is plain, looked at as the glyphs are counted: each glyph the next character, one below font::Face::kPlainLimit, as the face has it by itself.)
  static const bool noPlain = std::getenv("SOLAR_NO_PLAIN_GLYPHS") != nullptr;
  bool plain = !noPlain && tp.face && data.box && tp.box == data.box && end > begin;
  static const std::string none;
  const std::string& text = data.box ? data.box->processed.str() : none;
  size_t next = begin;  // (the byte the next glyph is to be of)
  std::vector<PieceGlyph> exceptions;  // (the glyphs of a plain piece that are not their characters' own)
  for (Run& run : data.runs) {
    if (run.end <= begin || run.begin >= end) continue;
    const size_t before = count;
    if (plain && run.face != tp.face) plain = false;
    range(run, [&](const font::Glyph& glyph) {
      if (plain) {
        // (The character at a byte, and how many bytes it is; none where it is not one a plain piece can have.)
        const auto character = [&](size_t at, char32_t& c) -> size_t {
          const unsigned char c0 = at < end && at < text.size() ? static_cast<unsigned char>(text[at]) : 0xFF;
          c = c0;
          if (c0 < 0x80) return 1;
          if ((c0 & 0xE0) == 0xC0 && at + 1 < end && at + 1 < text.size() && (static_cast<unsigned char>(text[at + 1]) & 0xC0) == 0x80) {
            c = (static_cast<char32_t>(c0 & 0x1F) << 6) | (static_cast<unsigned char>(text[at + 1]) & 0x3F);
            return c < font::Face::kPlainLimit ? 2 : 0;
          }
          return 0;
        };
        // (The characters before the glyph's that no glyph begins at are of the glyph before, a ligature: kept as covered.)
        if (glyph.cluster < next || glyph.cluster >= end || (glyph.cluster > next && count == 0)) plain = false;
        while (plain && next < glyph.cluster) {
          char32_t c;
          const size_t length = character(next, c);
          if (!length || next - begin > UINT16_MAX) plain = false;
          else exceptions.push_back({0, kCoveredGlyph, static_cast<uint16_t>(next - begin)});
          next += length;
        }
        char32_t c = 0;
        const size_t length = plain ? character(next, c) : 0;
        if (!length || glyph.xOffset != 0 || glyph.yOffset != 0) plain = false;
        else {
          const font::Face::PlainGlyph& own = tp.face->PlainAt(c);
          if (glyph.id != own.id || static_cast<float>(glyph.advance) != own.advance) {
            // (Another glyph for the character, or another advance, as kerning gives a pair: kept as it is, the others made from the text. A line of text
            // in most fonts has a few.)
            const size_t cluster = next - begin;
            if (glyph.id >= kCoveredGlyph || cluster > UINT16_MAX) plain = false;
            else exceptions.push_back({static_cast<float>(glyph.advance), static_cast<uint16_t>(glyph.id), static_cast<uint16_t>(cluster)});
          }
        }
        next += length;
      }
      ++count;
    });
    if (count > before) ++crossed;
  }
  // (What is left after the last glyph is of it.)
  while (plain && count > 0 && next < end) {
    const unsigned char c0 = next < text.size() ? static_cast<unsigned char>(text[next]) : 0xFF;
    size_t length = c0 < 0x80 ? 1 : 0;
    if ((c0 & 0xE0) == 0xC0 && next + 1 < end && next + 1 < text.size() && (static_cast<unsigned char>(text[next + 1]) & 0xC0) == 0x80 &&
        ((static_cast<char32_t>(c0 & 0x1F) << 6) | (static_cast<unsigned char>(text[next + 1]) & 0x3F)) < font::Face::kPlainLimit) length = 2;
    if (!length || next - begin > UINT16_MAX) plain = false;
    else exceptions.push_back({0, kCoveredGlyph, static_cast<uint16_t>(next - begin)});
    next += length;
  }
  // (Plain where what is kept of it is less than its glyphs.)
  if (plain && next == end && crossed == 1 && exceptions.size() * 2 <= count) {
    tp.plain = data.box->processed;
    if (!exceptions.empty()) tp.glyphs.assign(exceptions.begin(), exceptions.end());
    return;
  }
  tp.glyphs.reserve(count);
  bool withExtras = false;
  for (Run& run : data.runs) {
    if (run.end <= begin || run.begin >= end) continue;
    const size_t first = tp.glyphs.size();
    range(run, [&](const font::Glyph& glyph) {
      const uint32_t cluster = glyph.cluster - static_cast<uint32_t>(begin);
      // (The extras are kept only for a piece that needs them: until then each glyph's are made from its PieceGlyph when the first comes.)
      if (!withExtras && (glyph.xOffset != 0 || glyph.yOffset != 0 || glyph.id > UINT16_MAX || cluster > UINT16_MAX)) {
        withExtras = true;
        tp.extras.reserve(count);
        for (const PieceGlyph& before : tp.glyphs) tp.extras.push_back({GlyphOffset{}, before.id, before.cluster});
      }
      if (withExtras) tp.extras.push_back({GlyphOffset{glyph.xOffset, glyph.yOffset}, glyph.id, cluster});
      tp.glyphs.push_back({static_cast<float>(glyph.advance), static_cast<uint16_t>(glyph.id), static_cast<uint16_t>(cluster)});
    });
    // (A piece of one face, the face of the piece, needs no stretches: the painter takes the face of the piece for all of it.)
    if (tp.glyphs.size() > first && !(crossed == 1 && run.face == tp.face)) tp.faceRuns.push_back({run.face, first, tp.glyphs.size()});
  }
}
}  // namespace

double LayoutInlineContentOnce(LayoutContext& lc, Box& container, double width, double& baselineOut) {
  // The height floats resolve their percentages and stretch against: the container's, when it has one.
  const double floatCbHeight = lc.inlineCbHeight;
  container.lines.clear();
  ClearFragments(container);
  baselineOut = -1;
  std::unique_ptr<Prepared> kept = MayKeepPrepared(container) ? TakePrepared(container) : nullptr;
  if (!kept) kept = Prepare(lc, container);
  Prepared& collector = *kept;
  if (collector.atoms.empty()) return 0;
  const std::vector<char>& breaks = collector.breaks;

  // Split text atoms at break opportunities, and measure.
  std::vector<Atom> atoms;
  {
    // (As many as there are opportunities, at most: counted, so that the pieces are not copied each time the list grows.)
    size_t opportunities = 0;
    for (char b : breaks) opportunities += b != 0;
    atoms.reserve(collector.atoms.size() + opportunities + 1);
  }
  for (size_t i = 0; i < collector.atoms.size(); ++i) {
    Atom a = collector.atoms[i];
    if (a.kind == Atom::Kind::Text) {
      const size_t base = collector.atomStart[i];
      size_t from = a.begin;
      const std::string& t = a.box->processed;
      for (size_t k = a.begin; k < a.end; ++k) {
        // k is a byte; the opportunity is at the end of a character.
        const bool atCharEnd = k + 1 >= a.end || (static_cast<unsigned char>(t[k + 1]) & 0xC0) != 0x80;
        if (!atCharEnd) continue;
        const bool brk = breaks[base + (k + 1 - a.begin)];
        const bool newline = t[k] == '\n';
        // Where the direction changes a piece ends too: the pieces of a line are put in order by their direction.
        const std::vector<uint8_t>& levels = a.data->levels;
        const bool levelChange = !levels.empty() && k + 1 < a.end && levels[k + 1] != levels[k];
        if (brk || newline || levelChange) {
          Atom piece = a;
          piece.begin = from;
          piece.end = k + 1;
          piece.breakAfter = brk;
          if (!levels.empty()) piece.level = levels[from];
          // a newline in preserved text is a forced break, not a glyph
          if (newline) {
            piece.end = k;
            piece.forced = true;
            piece.breakAfter = true;
          }
          atoms.push_back(piece);
          from = k + 1;
        }
      }
      if (from < a.end) {
        Atom piece = a;
        piece.begin = from;
        piece.end = a.end;
        piece.breakAfter = false;
        if (!a.data->levels.empty()) piece.level = a.data->levels[from];
        atoms.push_back(piece);
      }
    } else {
      // A break opportunity after an atomic inline and before one, at the Open/Close markers it is carried on the text atoms.
      Atom piece = a;
      if (a.kind == Atom::Kind::Atomic || a.kind == Atom::Kind::Break) {
        const size_t at = collector.atomStart[i] + (a.kind == Atom::Kind::Atomic ? 3 : 1);
        piece.breakAfter = a.kind == Atom::Kind::Break || (at < breaks.size() && breaks[at]);
        if (a.kind == Atom::Kind::Break) piece.forced = true;
      }
      atoms.push_back(piece);
    }
  }
  // Text pieces whose break comes just before an Open/Close marker: the opportunity belongs to the piece, as markers are zero width in the text.
  for (Atom& a : atoms) MeasureAtom(lc, a, width);

  // ---- Chunks: runs of atoms up to a break opportunity ----
  std::vector<Chunk> chunks;
  chunks.reserve(atoms.size());
  {
    Chunk current;
    current.atoms.pool = &atoms;
    for (size_t index = 0; index < atoms.size(); ++index) {
      Atom& a = atoms[index];
      if (current.atoms.empty()) current.atoms.first = static_cast<uint32_t>(index);
      ++current.atoms.count;
      if (a.kind == Atom::Kind::Text || a.kind == Atom::Kind::Atomic) current.hasContent = true;
      if (a.kind == Atom::Kind::Open || a.kind == Atom::Kind::Close) {
        const Box& b = *a.box;
        if (a.width > 0 || b.border.Horizontal() > 0 || b.padding.Horizontal() > 0) current.hasContent = true;
      }
      if (a.kind == Atom::Kind::Break) current.hasContent = true;
      const bool wraps = a.box && a.box->style->wrap;
      if ((a.breakAfter && (wraps || a.forced)) || a.forced) {
        current.forced = a.forced;
        chunks.push_back(current);
        current = Chunk();
        current.atoms.pool = &atoms;
      }
    }
    if (!current.atoms.empty()) chunks.push_back(current);
    for (Chunk& c : chunks) {
      c.width = 0;
      for (const Atom& a : c.atoms) c.width += a.width;
      // trailing spaces: those at the end of the last text atom (or of several, when spaces span boxes)
      c.trailing = 0;
      for (size_t k = c.atoms.size(); k-- > 0;) {
        const Atom& a = c.atoms[k];
        if (a.kind == Atom::Kind::OutOfFlow) continue;
        if (a.kind == Atom::Kind::Close || a.kind == Atom::Kind::Open) {
          if (a.width == 0) continue;
          break;
        }
        if (a.kind == Atom::Kind::Text) {
          c.trailing += a.trailing;
          // When the whole atom is spaces the spaces before it count too.
          if (a.trailingBytes == a.end - a.begin) continue;
        }
        break;
      }
    }
  }

  // ---- Lines ----
  const BoxStyle& cs = *container.style;
  double lineTop = 0;       // in the content box
  double lineHeightStrut = 0;
  double strutAbove = 0, strutBelow = 0;
  Metrics rootMetrics = BoxMetrics(lc, cs, lineHeightStrut);
  double firstStrutAbove = 0, firstStrutBelow = 0;
  {
    const double halfLeading = (lineHeightStrut - (rootMetrics.ascent + rootMetrics.descent)) / 2;
    strutAbove = rootMetrics.ascent + halfLeading;
    strutBelow = rootMetrics.descent + halfLeading;
    // The first line has the strut of its ::first-line.
    firstStrutAbove = strutAbove;
    firstStrutBelow = strutBelow;
    if (container.R().firstLineStyle) {
      double firstLineHeight = 0;
      const Metrics m = BoxMetrics(lc, *container.R().firstLineStyle, firstLineHeight);
      const double half = (firstLineHeight - (m.ascent + m.descent)) / 2;
      firstStrutAbove = m.ascent + half;
      firstStrutBelow = m.descent + half;
    }
  }
  const double indent = cs.textIndent.Resolve(width);
  struct Placed {
    Atom atom;
    double x = 0;
    double width = 0;
  };
  struct Piece {
    LineItem item;
    Box* inlineParent;
    double above = 0, below = 0;
    double shift = 0;  // from the line's baseline, up positive
    bool top = false, bottom = false;
    double relX = 0, relY = 0;  // position: relative on the inline boxes it is in
    TextData* data = nullptr;   // (text) what its glyphs are taken from, once the line is made
    uint8_t level = 0;          // (text) its bidi level
  };
  struct BoxExtent {
    Box* box;
    double xStart, xEnd;
    double lo = 1e300, hi = -1e300;  // the extent of everything of it on the line, as laid out left to right
    double shift;
    double relX = 0, relY = 0;  // position: relative on it and on the inline boxes around it
    double above, below;  // of the inline box (line-height)
    double contentAscent, contentDescent;
    bool top, bottom;
    bool used;
  };
  struct OpenBox {
    Box* box;
    size_t extentIndex;
    double shift;
    double ownX = 0, ownY = 0;  // its own position: relative offset
  };
  // (What each line is worked out in is kept from one line to the next, emptied, not made again: eight vectors a line.)
  std::vector<Chunk*> onLine;
  std::vector<Atom> head, tail;
  std::vector<Placed> placed;
  std::vector<size_t> visualOrder;
  std::vector<uint8_t> levels;
  std::vector<double> atomX;
  std::vector<Piece> pieces;
  std::vector<BoxExtent> extents;
  std::vector<OpenBox> open;
  std::vector<StackEntry> stack;   // inline boxes open at the current point
  bool first = true;
  size_t ci = 0;
  double lastBaselineFromTop = -1;
  std::vector<Box*> deferredFloats;
  const double strutHeight = std::max(1.0, strutAbove + strutBelow);
  const auto placeFloat = [&](Box* f) {
    const FloatRecord rec = PlaceFloat(lc, *f, lc.containerX, width, lc.containerY + lineTop, floatCbHeight);
    f->x = rec.left - lc.containerX + f->margin.left + container.ContentLeft();
    f->y = rec.top - lc.containerY + f->margin.top + container.ContentTop();
  };
  const auto isFloatBox = [](const Box* b) { return b->style->IsFloating() && !b->style->IsOutOfFlow(); };
  while (ci < chunks.size()) {
    const bool isFirstLine = first;
    first = false;
    const double indentHere = (isFirstLine != cs.textIndentHanging) ? indent : 0;
    // Floats that waited for this line go first.
    for (Box* f : deferredFloats) placeFloat(f);
    deferredFloats.clear();
    // The room beside floats.
    double lineOffsetX = 0, availableLine = width;
    const auto updateBand = [&] {
      if (lc.bfc->floats.empty()) return;
      double l, r;
      lc.bfc->Band(lc.containerY + lineTop, strutHeight, l, r);
      ++lc.floatEvents;
      const double left = std::max(lc.containerX, l), right = std::min(lc.containerX + width, r);
      lineOffsetX = left - lc.containerX;
      availableLine = std::max(0.0, right - left);
    };
    updateBand();
    // A line whose first piece does not fit beside the floats goes below the next one's bottom edge.
    for (int tries = 0; tries < 200 && !lc.bfc->floats.empty() && ci < chunks.size(); ++tries) {
      const double w1 = chunks[ci].width - chunks[ci].trailing + indentHere;
      if (w1 <= availableLine + kEpsilon || availableLine >= width - kEpsilon) break;
      const double y = lc.containerY + lineTop;
      const double next = lc.bfc->NextEdge(y, strutHeight);
      if (next <= y + kEpsilon) break;
      lineTop += next - y;
      updateBand();
    }
    double available = std::max(0.0, availableLine - indentHere);
    // Gather chunks for this line.
    onLine.clear();
    double used = 0, trailing = 0;
    bool forced = false;
    while (ci < chunks.size()) {
      Chunk& c = chunks[ci];
      const double fit = used + c.width - c.trailing;
      const bool wrapAllowed = c.atoms.empty() || !c.atoms[0].box || c.atoms[0].box->style->wrap;
      if (!onLine.empty() && wrapAllowed && fit > available + kEpsilon) break;
      onLine.push_back(&c);
      used += c.width;
      trailing = c.trailing;
      ++ci;
      // Floats in the chunk: beside the line if there is room, else below it.
      bool placedFloat = false;
      for (const Atom& a : c.atoms) {
        if (a.kind != Atom::Kind::OutOfFlow || !isFloatBox(a.box)) continue;
        ComputeContentSizes(lc, *a.box);
        const BoxStyle& fs = *a.box->style;
        const double approx = std::min(std::max(double(a.box->minContent), width), double(a.box->maxContent)) + MarginPx(fs, 1, width) + MarginPx(fs, 3, width);
        if (used - c.width > 0 && approx > available - (used - c.width) + kEpsilon) {
          deferredFloats.push_back(a.box);
        } else {
          placeFloat(a.box);
          placedFloat = true;
        }
      }
      if (placedFloat) {
        updateBand();
        available = std::max(0.0, availableLine - indentHere);
      }
      if (c.forced) { forced = true; break; }
    }
    // A chunk that is too wide with the line empty: broken inside if the style allows.
    bool splitLast = false;
    if (onLine.size() == 1 && used - trailing > available + kEpsilon) {
      const Chunk& c = *onLine[0];
      bool emergency = false;
      for (const Atom& a : c.atoms) {
        if (a.kind == Atom::Kind::Text && (a.box->style->overflowWrap != OverflowWrap::Normal || a.box->style->wordBreak == WordBreak::BreakWord) && a.box->style->wrap) emergency = true;
      }
      splitLast = emergency;
    }
    if (splitLast) {
      // Cut the chunk at the last character that fits, and put the rest back as the next chunk.
      Chunk& c = *onLine[0];
      double acc = 0;
      head.clear();
      tail.clear();
      bool cut = false;
      for (Atom& a : c.atoms) {
        if (cut) { tail.push_back(a); continue; }
        if (a.kind != Atom::Kind::Text || acc + a.width - a.trailing <= available + kEpsilon) {
          head.push_back(a);
          acc += a.width;
          continue;
        }
        // Walk the characters of the atom.
        size_t pos = a.begin;
        double w = 0;
        size_t lastFit = a.begin;
        const std::string& t = a.box->processed;
        while (pos < a.end) {
          size_t next = pos;
          DecodeAt(t, next);
          while (next < a.end && IsCombining([&] { size_t j = next; return DecodeAt(t, j); }())) { DecodeAt(t, next); }
          const double cw = WidthOf(*a.data, pos, next);
          if (acc + w + cw > available + kEpsilon && lastFit > a.begin) break;
          if (acc + w + cw > available + kEpsilon && lastFit == a.begin && head.empty() && w == 0) { w += cw; lastFit = next; pos = next; break; }
          w += cw;
          lastFit = next;
          pos = next;
        }
        Atom h = a, rest = a;
        h.end = lastFit;
        h.breakAfter = true;
        h.width = WidthOf(*a.data, h.begin, h.end);
        h.trailing = 0;
        h.trailingBytes = 0;
        rest.begin = lastFit;
        rest.width = WidthOf(*a.data, rest.begin, rest.end);
        head.push_back(h);
        acc += h.width;
        if (rest.begin < rest.end) tail.push_back(rest);
        cut = true;
      }
      if (!tail.empty()) {
        // (The two halves go at the end of the atoms, and the chunks are made runs of them there.)
        Chunk rest;
        c.atoms.first = static_cast<uint32_t>(atoms.size());
        c.atoms.count = static_cast<uint32_t>(head.size());
        atoms.insert(atoms.end(), head.begin(), head.end());
        rest.atoms.pool = &atoms;
        rest.atoms.first = static_cast<uint32_t>(atoms.size());
        rest.atoms.count = static_cast<uint32_t>(tail.size());
        atoms.insert(atoms.end(), tail.begin(), tail.end());
        rest.forced = c.forced;
        rest.hasContent = true;
        for (const Atom& a : rest.atoms) rest.width += a.width;
        for (size_t k = rest.atoms.size(); k-- > 0;) {
          if (rest.atoms[k].kind == Atom::Kind::Text) { rest.trailing = rest.atoms[k].trailing; break; }
          if (rest.atoms[k].width > 0) break;
        }
        c.forced = false;
        c.width = acc;
        c.trailing = 0;
        used = acc;
        trailing = 0;
        forced = false;
        chunks.insert(chunks.begin() + ci, std::move(rest));
        onLine[0] = &chunks[ci - 1];
      }
    }

    // ---- Place the line's atoms ----
    // Trailing spaces that go, and the leading ones of a line (collapsible spaces at its start were removed in processing, except after a break).
    placed.clear();
    for (Chunk* c : onLine) {
      for (const Atom& a : c->atoms) placed.push_back({a, 0, a.width});
    }
    // Trim the trailing collapsible spaces of the last text pieces (and any spaces-only pieces before it).
    {
      bool trimming = true;
      for (size_t k = placed.size(); k-- > 0 && trimming;) {
        Placed& p = placed[k];
        if (p.atom.kind == Atom::Kind::OutOfFlow) continue;
        if (p.atom.kind == Atom::Kind::Close || p.atom.kind == Atom::Kind::Open) {
          if (p.atom.width == 0) continue;
          break;
        }
        if (p.atom.kind == Atom::Kind::Text) {
          if (p.atom.trailingBytes > 0 && p.atom.box->style->wrap) {
            p.atom.end -= p.atom.trailingBytes;
            p.width -= p.atom.trailing;
            const bool wholeAtom = p.atom.end == p.atom.begin;
            p.atom.trailingBytes = 0;
            p.atom.trailing = 0;
            if (!wholeAtom) trimming = false;
            continue;
          }
          trimming = false;
          continue;
        }
        trimming = false;
      }
    }
    // Bidirectional text: the atoms go left to right in the order they are seen in, and the edge a box has first is the one of the side it is
    // on there.
    visualOrder.resize(placed.size());
    for (size_t k = 0; k < placed.size(); ++k) visualOrder[k] = k;
    if (collector.bidiActive) {
      levels.assign(placed.size(), collector.paragraphLevel);
      uint8_t carry = collector.paragraphLevel;
      const auto isContent = [&](size_t k) { return placed[k].atom.kind == Atom::Kind::Text || placed[k].atom.kind == Atom::Kind::Atomic; };
      for (size_t k = 0; k < placed.size(); ++k) {
        Placed& p = placed[k];
        switch (p.atom.kind) {
          case Atom::Kind::Break: levels[k] = collector.paragraphLevel; break;
          case Atom::Kind::OutOfFlow: levels[k] = carry; break;
          case Atom::Kind::Open: case Atom::Kind::Close: {
            levels[k] = p.atom.level;
            if (!p.atom.controlled) {
              // The edges of a box do not part the runs of the text in it: they go with what is next to them.
              const bool open = p.atom.kind == Atom::Kind::Open;
              bool found = false;
              if (open) {
                for (size_t j = k + 1; j < placed.size() && !found; ++j) if (isContent(j)) { levels[k] = placed[j].atom.level; found = true; }
                for (size_t j = k; j-- > 0 && !found;) if (isContent(j)) { levels[k] = placed[j].atom.level; found = true; }
              } else {
                for (size_t j = k; j-- > 0 && !found;) if (isContent(j)) { levels[k] = placed[j].atom.level; found = true; }
                for (size_t j = k + 1; j < placed.size() && !found; ++j) if (isContent(j)) { levels[k] = placed[j].atom.level; found = true; }
              }
            }
            carry = levels[k];
            break;
          }
          default: levels[k] = p.atom.level; carry = levels[k]; break;
        }
        if ((levels[k] & 1) && (p.atom.kind == Atom::Kind::Open || p.atom.kind == Atom::Kind::Close)) {
          const Box& b = *p.atom.box;
          const double left = b.margin.left + b.border.left + b.padding.left, right = b.margin.right + b.border.right + b.padding.right;
          p.width = p.atom.kind == Atom::Kind::Open ? right : left;
          p.atom.width = p.width;
        }
      }
      visualOrder = text::VisualOrder(levels);
    }
    // Is anything on the line?
    bool significant = forced;
    for (const Placed& p : placed) {
      if (p.atom.kind == Atom::Kind::Text && p.atom.end > p.atom.begin) significant = true;
      else if (p.atom.kind == Atom::Kind::Atomic || p.atom.kind == Atom::Kind::Break) significant = true;
      else if ((p.atom.kind == Atom::Kind::Open || p.atom.kind == Atom::Kind::Close) && p.atom.width != 0) significant = true;
    }

    // Open boxes continue on the line: they are on the stack already. Now walk the atoms.
    Line line;
    double lineWidth = 0;
    for (const Placed& p : placed) lineWidth += p.width;
    // Alignment.
    TextAlign align = cs.textAlign;
    const bool lastOfBlock = ci >= chunks.size();
    if (align == TextAlign::MatchParent) align = TextAlign::Start;
    if (align == TextAlign::Justify && (lastOfBlock || forced)) {
      align = cs.textAlignLastAuto ? TextAlign::Start : cs.textAlignLast;
      if (align == TextAlign::MatchParent) align = TextAlign::Start;
    } else if ((lastOfBlock || forced) && !cs.textAlignLastAuto) {
      align = cs.textAlignLast;
    }
    const bool rtl = cs.direction == Direction::Rtl;
    if (align == TextAlign::Start) align = rtl ? TextAlign::Right : TextAlign::Left;
    if (align == TextAlign::End) align = rtl ? TextAlign::Left : TextAlign::Right;
    const double freeSpace = std::max(0.0, available - lineWidth);
    double offset = 0;
    if (align == TextAlign::Right) offset = freeSpace;
    else if (align == TextAlign::Center) offset = freeSpace / 2;
    // With indentation in rtl the indent is from the right.
    double startX = lineOffsetX + (rtl ? 0 : indentHere) + offset;
    atomX.assign(placed.size(), 0);
    {
      double run = 0;
      for (size_t index : visualOrder) {
        atomX[index] = run;
        run += placed[index].width;
      }
    }
    double justifyExtra = 0;
    if (align == TextAlign::Justify && significant) {
      int spaces = 0;
      for (const Placed& p : placed) {
        if (p.atom.kind != Atom::Kind::Text) continue;
        for (size_t k = p.atom.begin; k < p.atom.end; ++k) if (p.atom.box->processed[k] == ' ') ++spaces;
      }
      if (spaces > 0) justifyExtra = (available - lineWidth) / spaces;
      if (justifyExtra < 0) justifyExtra = 0;
    }

    // Positions, and what each box looks like.
    pieces.clear();
    extents.clear();
    // The boxes open at the start of the line continue.
    open.clear();
    // position: relative on an inline box moves what is in it.
    const auto relativeOffset = [&](const Box* b, double& dx, double& dy) {
      dx = dy = 0;
      if (b->style->position != Position::Relative) return;
      const BoxStyle& st = *b->style;
      const auto length = [&](const Length& l, double basis, double& out) {
        if (l.IsAuto() || l.kind == Length::Kind::MinContent || l.kind == Length::Kind::MaxContent || l.kind == Length::Kind::FitContent || l.kind == Length::Kind::Stretch) return false;
        out = l.Resolve(basis);
        return true;
      };
      double left = 0, right = 0, topV = 0, bottomV = 0;
      if (length(st.inset[3], width, left)) dx = left;
      else if (length(st.inset[1], width, right)) dx = -right;
      if (length(st.inset[0], 0.0, topV)) dy = topV;
      else if (length(st.inset[2], 0.0, bottomV)) dy = -bottomV;
    };
    const auto relativeSum = [&](double& sx, double& sy) {
      sx = sy = 0;
      for (const OpenBox& o : open) { sx += o.ownX; sy += o.ownY; }
    };
    const auto metricsOfBox = [&](Box* b, double& lineHeight) { return BoxMetrics(lc, *b->style, lineHeight); };
    const auto shiftOf = [&](Box* b, double parentShift, Box* parentBox, const Metrics& m, double aboveOfBox, double belowOfBox, bool& top, bool& bottom) {
      const BoxStyle& s = *b->style;
      top = bottom = false;
      double lh = 0;
      Metrics pm = metricsOfBox(parentBox, lh);
      switch (s.verticalAlign) {
        case VerticalAlign::Baseline: return parentShift;
        case VerticalAlign::Sub: return parentShift - (parentBox->style->fontSize / 5 + 1);
        case VerticalAlign::Super: return parentShift + (parentBox->style->fontSize / 3 + 1);
        case VerticalAlign::TextTop: return parentShift + pm.ascent - m.ascent;
        case VerticalAlign::TextBottom: return parentShift - pm.descent + m.descent;
        case VerticalAlign::Middle: return parentShift + pm.xHeight / 2 - (aboveOfBox - belowOfBox) / 2;
        case VerticalAlign::Top: top = true; return parentShift;
        case VerticalAlign::Bottom: bottom = true; return parentShift;
        case VerticalAlign::Length: {
          const Length& l = s.verticalAlignLength;
          double v = 0;
          if (l.kind == Length::Kind::Percent) {
            double lhOwn = 0;
            metricsOfBox(b, lhOwn);
            v = lhOwn * l.value / 100;
          } else {
            v = l.Resolve(0);
          }
          return parentShift + v;
        }
      }
      return parentShift;
    };
    // The root inline box: the container itself.
    const double rootShift = 0;
    // Re-open the boxes that continue from the previous line.
    double x = startX;
    for (const StackEntry& e : stack) {
      BoxExtent be;
      be.box = e.box;
      be.xStart = x;
      be.xEnd = x;
      double lh = 0;
      const Metrics m = metricsOfBox(e.box, lh);
      const double half = (lh - (m.ascent + m.descent)) / 2;
      be.above = m.ascent + half;
      be.below = m.descent + half;
      be.contentAscent = m.ascent;
      be.contentDescent = m.descent;
      Box* parentBox = open.empty() ? &container : open.back().box;
      const double parentShift = open.empty() ? rootShift : open.back().shift;
      be.shift = shiftOf(e.box, parentShift, parentBox, m, be.above, be.below, be.top, be.bottom);
      be.used = false;
      extents.push_back(be);
      open.push_back({e.box, extents.size() - 1, be.shift});
      relativeOffset(e.box, open.back().ownX, open.back().ownY);
      relativeSum(extents.back().relX, extents.back().relY);
    }
    stack.clear();
    const auto markUsed = [&] {
      for (OpenBox& o : open) extents[o.extentIndex].used = true;
    };
    const auto touch = [&](double left, double right) {
      for (OpenBox& o : open) {
        extents[o.extentIndex].lo = std::min(extents[o.extentIndex].lo, left);
        extents[o.extentIndex].hi = std::max(extents[o.extentIndex].hi, right);
      }
    };
    for (size_t placedIndex = 0; placedIndex < placed.size(); ++placedIndex) {
      Placed& p = placed[placedIndex];
      const Atom& a = p.atom;
      x = startX + atomX[placedIndex];
      switch (a.kind) {
        case Atom::Kind::Open: {
          BoxExtent be;
          be.box = a.box;
          be.xStart = x;
          be.xEnd = x;
          double lh = 0;
          const Metrics m = metricsOfBox(a.box, lh);
          const double half = (lh - (m.ascent + m.descent)) / 2;
          be.above = m.ascent + half;
          be.below = m.descent + half;
          be.contentAscent = m.ascent;
          be.contentDescent = m.descent;
          Box* parentBox = open.empty() ? &container : open.back().box;
          const double parentShift = open.empty() ? rootShift : open.back().shift;
          be.shift = shiftOf(a.box, parentShift, parentBox, m, be.above, be.below, be.top, be.bottom);
          be.used = p.width != 0 || a.box->border.Horizontal() > 0 || a.box->padding.Horizontal() > 0;
          extents.push_back(be);
          open.push_back({a.box, extents.size() - 1, be.shift});
          relativeOffset(a.box, open.back().ownX, open.back().ownY);
          relativeSum(extents.back().relX, extents.back().relY);
          extents.back().lo = x;
          extents.back().hi = x + p.width;
          touch(x, x + p.width);
          x += p.width;
          break;
        }
        case Atom::Kind::Close: {
          touch(x, x + p.width);
          x += p.width;
          if (!open.empty() && open.back().box == a.box) {
            BoxExtent& be = extents[open.back().extentIndex];
            be.xEnd = x;
            if (p.width != 0) be.used = true;
            open.pop_back();
          } else {
            // closing a box opened on an earlier line that is not on top: find it
            for (size_t k = open.size(); k-- > 0;) {
              if (open[k].box == a.box) {
                extents[open[k].extentIndex].xEnd = x;
                open.erase(open.begin() + k);
                break;
              }
            }
          }
          break;
        }
        case Atom::Kind::Text: {
          if (a.end <= a.begin) break;
          markUsed();
          Box* parentBox = open.empty() ? &container : open.back().box;
          const double shift = open.empty() ? rootShift : open.back().shift;
          double w = p.width;
          if (justifyExtra > 0) {
            int spaces = 0;
            for (size_t k = a.begin; k < a.end; ++k) if (a.box->processed[k] == ' ') ++spaces;
            w += spaces * justifyExtra;
          }
          double relX = 0, relY = 0;
          relativeSum(relX, relY);
          // The words of a text that follow each other on the line, left to right, are one piece: a piece for each word was most of what a page of text kept
          // in memory after layout (with its glyphs, its fragment and its faces), and drawn and measured one by one.
          if (justifyExtra == 0 && !(a.level & 1) && !pieces.empty()) {
            Piece& last = pieces.back();
            TextPiece& lt = last.item.text;
            if (last.item.kind == LineItem::Kind::Text && last.data == a.data && lt.end == a.begin && last.level == a.level && last.inlineParent == parentBox && last.shift == shift &&
                last.relX == relX && last.relY == relY && std::fabs(lt.x + lt.width - x) < 0.01) {
              lt.end = a.end;
              lt.width = x + w - lt.x;
              last.item.rect.width = lt.width;
              touch(x, x + w);
              x += w;
              break;
            }
          }
          Piece piece;
          piece.item.kind = LineItem::Kind::Text;
          piece.item.box = a.box;
          piece.data = a.data;
          piece.level = a.level;
          TextPiece& tp = piece.item.text;
          tp.box = a.box;
          tp.begin = a.begin;
          tp.end = a.end;
          tp.x = x;
          tp.fontSize = a.box->style->fontSize;
          if (a.data->runs.empty()) {
            const std::shared_ptr<FontSet> held = FontsOf(lc, *a.box->style);
            if (!held->faces.empty()) tp.face = held->faces[0];
          } else {
            tp.face = a.data->runs[0].face;
          }
          tp.width = w;
          touch(x, x + w);
          piece.item.rect = {x, 0, w, 0};
          piece.inlineParent = parentBox;
          piece.shift = shift;
          piece.relX = relX;
          piece.relY = relY;
          double lh = 0;
          const Metrics m = metricsOfBox(parentBox, lh);
          const double half = (lh - (m.ascent + m.descent)) / 2;
          piece.above = m.ascent + half;
          piece.below = m.descent + half;
          pieces.push_back(std::move(piece));
          x += w;
          break;
        }
        case Atom::Kind::Atomic: {
          markUsed();
          Box& b = *a.box;
          Piece piece;
          piece.item.kind = LineItem::Kind::Atomic;
          piece.item.box = &b;
          const double ml = b.margin.left;
          touch(x, x + p.width);
          piece.item.rect = {x + ml, 0, b.width, b.height};
          piece.inlineParent = open.empty() ? &container : open.back().box;
          relativeSum(piece.relX, piece.relY);
          const double parentShift = open.empty() ? rootShift : open.back().shift;
          // The baseline of the atomic inline: its own, or the bottom margin edge.
          // (An inline-block has the baseline of its last line, a flex or grid container the first one of its items.)
          const bool firstOnes = b.style->display == Display::InlineFlex || b.style->display == Display::InlineGrid || b.style->display == Display::InlineTable;
          const double ownBaseline = firstOnes && b.firstBaseline >= 0 ? b.firstBaseline : b.baseline;
          const double baselineInBox = ownBaseline >= 0 && b.style->overflowY == Overflow::Visible && !b.style->containLayout ? ownBaseline : b.height;
          // (On the central baseline of vertical text, a box that has none of its own has it in the middle of its margin box.)
          const BoxStyle& lineStyle = *piece.inlineParent->style;
          const bool central = (lineStyle.writingMode == WritingMode::VerticalRl || lineStyle.writingMode == WritingMode::VerticalLr) && !lineStyle.sidewaysText && !(ownBaseline >= 0);
          const double middle = (b.margin.top + b.height + b.margin.bottom) / 2;
          const double aboveBase = central ? middle + b.R().rubyOver : b.margin.top + baselineInBox + b.R().rubyOver;
          const double belowBase = central ? b.margin.top + b.height + b.margin.bottom - middle + b.R().rubyUnder : b.height - baselineInBox + b.margin.bottom + b.R().rubyUnder;
          double shift = parentShift;
          const BoxStyle& s = *b.style;
          double lh = 0;
          Metrics pm = metricsOfBox(piece.inlineParent, lh);
          switch (s.verticalAlign) {
            case VerticalAlign::Baseline: break;
            case VerticalAlign::Sub: shift -= piece.inlineParent->style->fontSize / 5 + 1; break;
            case VerticalAlign::Super: shift += piece.inlineParent->style->fontSize / 3 + 1; break;
            case VerticalAlign::TextTop: shift += pm.ascent - aboveBase; break;
            case VerticalAlign::TextBottom: shift += -pm.descent + belowBase; break;
            case VerticalAlign::Middle: shift += pm.xHeight / 2 - (aboveBase - belowBase) / 2; break;
            case VerticalAlign::Top: piece.top = true; break;
            case VerticalAlign::Bottom: piece.bottom = true; break;
            case VerticalAlign::Length: {
              const Length& l = s.verticalAlignLength;
              shift += l.kind == Length::Kind::Percent ? (s.lineHeight.IsAuto() ? (pm.ascent + pm.descent + pm.lineGap) : s.lineHeight.value) * l.value / 100 : l.Resolve(0);
              break;
            }
          }
          piece.shift = shift;
          piece.above = aboveBase;
          piece.below = belowBase;
          pieces.push_back(std::move(piece));
          x += p.width;
          break;
        }
        case Atom::Kind::Break: {
          markUsed();
          break;
        }
        case Atom::Kind::OutOfFlow: {
          if (a.box->style->IsOutOfFlow()) {
            a.box->staticX = container.ContentLeft() + x;
            a.box->staticY = container.ContentTop() + lineTop;
          }
          break;
        }
      }
    }
    // Boxes still open at the end of the line continue on the next.
    for (OpenBox& o : open) {
      extents[o.extentIndex].xEnd = x;
      stack.push_back({o.box, 0, false, true});
    }
    for (BoxExtent& be : extents) {
      if (be.lo <= be.hi) {
        be.xStart = be.lo;
        be.xEnd = be.hi;
      }
    }
    // When a line was trimmed, the pieces end where the last one does.
    const double endX = x;

    if (!significant) {
      // A line with nothing on it takes no height; boxes open across it stay open.
      continue;
    }

    // ---- Vertical ----
    double above = isFirstLine ? firstStrutAbove : strutAbove, below = isFirstLine ? firstStrutBelow : strutBelow;
    for (const BoxExtent& be : extents) {
      if (!be.used || be.top || be.bottom) continue;
      above = std::max(above, be.shift + be.above);
      below = std::max(below, -be.shift + be.below);
    }
    for (const Piece& p : pieces) {
      if (p.top || p.bottom) continue;
      if (p.item.kind == LineItem::Kind::Text) continue;  // (the box that holds the text has been counted)
      above = std::max(above, p.shift + p.above);
      below = std::max(below, -p.shift + p.below);
    }
    double topTall = 0, bottomTall = 0;
    for (const BoxExtent& be : extents) {
      if (!be.used) continue;
      if (be.top) topTall = std::max(topTall, be.above + be.below);
      if (be.bottom) bottomTall = std::max(bottomTall, be.above + be.below);
    }
    for (const Piece& p : pieces) {
      if (p.item.kind != LineItem::Kind::Atomic) continue;
      if (p.top) topTall = std::max(topTall, p.above + p.below);
      if (p.bottom) bottomTall = std::max(bottomTall, p.above + p.below);
    }
    // top-aligned things extend the bottom of the line; bottom-aligned ones the top (when both, the line is as tall as the taller).
    if (topTall > above + below) below = topTall - above;
    if (bottomTall > above + below) above = bottomTall - below;
    const double lineHeight = above + below;
    const double baselineY = above;

    line.rect = {container.ContentLeft() + lineOffsetX, container.ContentTop() + lineTop, availableLine, lineHeight};
    line.baseline = baselineY;
    const double originX = container.ContentLeft(), originY = container.ContentTop() + lineTop;
    // Fragments of the inline boxes.
    for (BoxExtent& be : extents) {
      if (!be.used) continue;
      Box& b = *be.box;
      double top;
      double heightOfContent = be.contentAscent + be.contentDescent;
      if (be.top) top = 0 + 0;
      else if (be.bottom) top = lineHeight - be.above - be.below;
      else top = baselineY - be.shift - be.contentAscent;
      if (be.top) top = (be.above + be.below - heightOfContent) / 2;
      if (be.bottom) top = lineHeight - (be.above + be.below) + (be.above + be.below - heightOfContent) / 2;
      // The border box includes the padding and border of the box on the ends that this fragment has.
      Rect r;
      r.x = originX + be.xStart + b.margin.left * 0 + be.relX;
      r.width = be.xEnd - be.xStart;
      // the margin is outside the border box: drop it from the ends this fragment has
      r.y = originY + top - b.padding.top - b.border.top + be.relY;
      r.height = heightOfContent + b.padding.Vertical() + b.border.Vertical();
      // (Open's width included the left margin; Close's the right.)
      b.fragments.push_back(r);
    }
    // Items.
    line.items.reserve(pieces.size());
    for (Piece& p : pieces) {
      LineItem item = std::move(p.item);
      if (item.kind == LineItem::Kind::Text) {
        TakeGlyphs(*p.data, item.text);
        double lh = 0;
        const Metrics m = metricsOfBox(p.inlineParent, lh);
        double top;
        if (p.top) top = 0;
        else if (p.bottom) top = lineHeight - (m.ascent + m.descent);
        else top = baselineY - p.shift - m.ascent;
        item.rect.x += originX + p.relX;
        item.rect.y = originY + top + p.relY;
        item.rect.height = m.ascent + m.descent;
        item.text.x = item.rect.x;
        item.text.baselineShift = p.shift;
        item.box->fragments.push_back(item.rect);
      } else {
        double top;
        if (p.top) top = 0;
        else if (p.bottom) top = lineHeight - (p.above + p.below);
        else top = baselineY - p.shift - p.above;
        // `above` holds the margin top plus baseline offset; the border box starts after the margin.
        item.rect.x += originX;
        // (what a ruby has over it is outside its box: the box starts below that)
        item.rect.y = originY + top + item.box->margin.top + item.box->R().rubyOver;
        // position: relative moves it (and its contents with it) from where it was put.
        item.rect.x += p.relX;
        item.rect.y += p.relY;
        item.box->x = item.rect.x + item.box->ShiftX();
        item.box->y = item.rect.y + item.box->ShiftY();
        // (relative to the container's border box)
      }
      line.items.push_back(std::move(item));
    }
    (void)endX;
    // Strut-only lines (a line with just a <br>) are as tall as the strut.
    lastBaselineFromTop = lineTop + baselineY;
    container.lines.push_back(std::move(line));
    lineTop += lineHeight;
  }
  for (Box* f : deferredFloats) placeFloat(f);
  baselineOut = lastBaselineFromTop;
  return lineTop;
}

namespace {
// What the min-width and max-width (in px) of an atom that is as wide as it is told do to the widths it counts for in a line.
void ClampToWidthLimits(const Box& b, double& mn, double& mx) {
  const BoxStyle& s = *b.style;
  const double edges = b.padding.Horizontal() + b.border.Horizontal();
  const auto content = [&](double v) { return s.boxSizing == BoxSizing::BorderBox ? std::max(0.0, v - edges) : v; };
  if (s.maxWidth.kind == Length::Kind::Px) {
    mn = std::min(mn, content(s.maxWidth.value));
    mx = std::min(mx, content(s.maxWidth.value));
  }
  if (s.minWidth.kind == Length::Kind::Px) {
    mn = std::max(mn, content(s.minWidth.value));
    mx = std::max(mx, content(s.minWidth.value));
  }
}
}  // namespace

void InlineContentSizesOnce(LayoutContext& lc, Box& container, double& minContent, double& maxContent, double* firstWord) {
  // (Kept for the layout of the container, unless this is the first line's sizes: see FirstLine.)
  const bool mayKeep = !firstWord && MayKeepPrepared(container);
  std::unique_ptr<Prepared> made;
  Prepared* found = nullptr;
  if (mayKeep && g_preparedTextLive) {
    const auto at = g_prepared.kept.find(&container);
    if (at != g_prepared.kept.end()) found = at->second.get();
  }
  if (!found) {
    made = Prepare(lc, container);
    found = made.get();
  }
  const Prepared& collector = *found;
  if (made && mayKeep && !made->atoms.empty() && g_prepared.bytes + made->bytes <= kPreparedBudget) {
    g_prepared.bytes += made->bytes;
    g_prepared.kept[&container] = std::move(made);
    g_preparedTextLive = g_prepared.kept.size();
  }
  minContent = maxContent = 0;
  if (collector.atoms.empty()) return;
  const std::vector<char>& breaks = collector.breaks;
  double line = 0, word = 0;  // the max-content line so far, the min-content unbreakable piece so far
  double hanging = 0;         // the collapsible space at the end of the line so far: it does not count when the line ends
  bool firstDone = false;
  const auto flushWord = [&] {
    if (firstWord && !firstDone) *firstWord = word;
    firstDone = true;
    minContent = std::max(minContent, word);
  };
  for (size_t i = 0; i < collector.atoms.size(); ++i) {
    Atom a = collector.atoms[i];
    const size_t base = collector.atomStart[i];
    if (a.kind == Atom::Kind::Text) {
      const std::string& t = a.box->processed;
      size_t from = a.begin;
      for (size_t k = a.begin; k < a.end; ++k) {
        const bool charEnd = k + 1 >= a.end || (static_cast<unsigned char>(t[k + 1]) & 0xC0) != 0x80;
        if (!charEnd) continue;
        const bool brk = breaks[base + (k + 1 - a.begin)];
        const bool newline = t[k] == '\n';
        const bool wraps = a.box->style->wrap;
        if (brk || newline || k + 1 == a.end) {
          size_t end = newline ? k : k + 1;
          double w = WidthOf(*a.data, from, end);
          // trailing spaces do not count at the end of a word
          size_t e2 = end;
          double trailing = 0;
          const WhiteSpaceCollapse mode = a.box->style->whiteSpaceCollapse;
          if (mode != WhiteSpaceCollapse::BreakSpaces) {
            while (e2 > from && t[e2 - 1] == ' ' && (mode == WhiteSpaceCollapse::Collapse || mode == WhiteSpaceCollapse::PreserveBreaks || wraps)) --e2;
            trailing = e2 < end ? WidthOf(*a.data, e2, end) : 0;
          }
          line += w;
          word += w - trailing;
          const bool inMarker = a.box->pseudo == "marker";
          const bool removed = (mode == WhiteSpaceCollapse::Collapse || mode == WhiteSpaceCollapse::PreserveBreaks) && !inMarker;  // (preserved spaces, and those of a marker, are in the width of the line)
          hanging = !removed ? 0 : (w > trailing ? trailing : hanging + trailing);
          if (newline) {
            maxContent = std::max(maxContent, line - hanging);
            flushWord();
            line = word = hanging = 0;
          } else if ((brk && wraps) || (brk && false)) {
            flushWord();
            word = 0;
          } else if (!wraps) {
            // not breakable at all
          }
          from = k + 1;
        }
      }
    } else if (a.kind == Atom::Kind::Open || a.kind == Atom::Kind::Close) {
      MeasureAtom(lc, a, 0);
      line += a.width;
      word += a.width;
      if (a.width > 0) hanging = 0;
    } else if (a.kind == Atom::Kind::Atomic) {
      ComputeContentSizes(lc, *a.box);
      const BoxStyle& s = *a.box->style;
      Box& b = *a.box;
      b.padding = {std::max(0.0, s.padding[0].Resolve(0)), std::max(0.0, s.padding[1].Resolve(0)), std::max(0.0, s.padding[2].Resolve(0)), std::max(0.0, s.padding[3].Resolve(0))};
      b.border = {s.border[0], s.border[1], s.border[2], s.border[3]};
      const double extras = b.padding.Horizontal() + b.border.Horizontal() + (s.margin[1].IsAuto() ? 0 : s.margin[1].Resolve(0)) + (s.margin[3].IsAuto() ? 0 : s.margin[3].Resolve(0));
      double mn = b.minContent, mx = b.maxContent;
      if (s.width.kind == Length::Kind::Px) mn = mx = s.boxSizing == BoxSizing::BorderBox ? std::max(0.0, s.width.value - b.padding.Horizontal() - b.border.Horizontal()) : s.width.value;
      ClampToWidthLimits(b, mn, mx);
      line += mx + extras;
      word += mn + extras;
      hanging = 0;
      const size_t at = base + 3;
      if (at < breaks.size() && breaks[at]) {
        flushWord();
        word = 0;
      }
    } else if (a.kind == Atom::Kind::OutOfFlow && a.box->style->IsFloating() && !a.box->style->IsOutOfFlow()) {
      // A float is beside the line it is on: it adds to the width of that line, and the narrowest the content can be is as wide as it.
      ComputeContentSizes(lc, *a.box);
      const BoxStyle& s = *a.box->style;
      Box& b = *a.box;
      b.padding = {std::max(0.0, s.padding[0].Resolve(0)), std::max(0.0, s.padding[1].Resolve(0)), std::max(0.0, s.padding[2].Resolve(0)), std::max(0.0, s.padding[3].Resolve(0))};
      b.border = {s.border[0], s.border[1], s.border[2], s.border[3]};
      const double extras = b.padding.Horizontal() + b.border.Horizontal() + (s.margin[1].IsAuto() ? 0 : s.margin[1].Resolve(0)) + (s.margin[3].IsAuto() ? 0 : s.margin[3].Resolve(0));
      double mn = b.minContent, mx = b.maxContent;
      if (s.width.kind == Length::Kind::Px) mn = mx = s.boxSizing == BoxSizing::BorderBox ? std::max(0.0, s.width.value - b.padding.Horizontal() - b.border.Horizontal()) : s.width.value;
      ClampToWidthLimits(b, mn, mx);
      line += mx + extras;
      hanging = 0;
      minContent = std::max(minContent, mn + extras);
    } else if (a.kind == Atom::Kind::Break) {
      maxContent = std::max(maxContent, line - hanging);
      flushWord();
      line = word = hanging = 0;
    }
  }
  maxContent = std::max(maxContent, line - hanging);
  flushWord();
  if (!container.style->wrap) minContent = maxContent;
  // overflow-wrap: anywhere breaks everywhere for the minimum.
  (void)lc;
}

}  // namespace solar::layout
