#include <unordered_map>
#include <cstring>
/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// The box tree: boxes for elements and text (https://www.w3.org/TR/CSS22/visuren.html#box-gen), with the anonymous boxes the model needs.
#include <cstdlib>
#include "solar/dom/Node.h"
#include "solar/media/Player.h"
#include <algorithm>
#include <chrono>
#include <functional>
#include <map>

#include "solar/layout/Internal.h"
#include "solar/css/MediaQuery.h"
#include <array>

#include "solar/css/Selectors.h"
#include <mutex>
#include "solar/css/Style.h"
#include "solar/css/Syntax.h"
#include "solar/css/Tokenizer.h"

namespace solar::layout {

namespace {

// Whether two styles are the same in every member (FirstDifference and the members it leaves out).
bool SameBoxStyle(const BoxStyle& a, const BoxStyle& b) {
#if defined(__x86_64__) && defined(__GLIBCXX__)
  static_assert(sizeof(BoxStyle) == 1376, "BoxStyle has another member: compare it here and in FirstDifference (StyleVerify.cpp)");
#endif
  if (&a == &b) return true;
  if (FirstDifference(a, b)) return false;
  if (a.backgroundImageNone != b.backgroundImageNone || a.maskImageNone != b.maskImageNone || a.maybeRadius != b.maybeRadius || a.maybeBoxShadow != b.maybeBoxShadow ||
      a.maybeOutline != b.maybeOutline || a.preserve3d != b.preserve3d || !a.physicalStyle != !b.physicalStyle) {
    return false;
  }
  return !a.physicalStyle || SameBoxStyle(*a.physicalStyle, *b.physicalStyle);
}

// The boxes of elements that came to have none (display: none), kept for a while: an element shown again whose boxes would be made the same is given them back, with how
// they were laid out (a list made compact and then shown whole again laid out every paragraph of it again; the boxes it had were laid out at the same width).
// Kept for a few layouts, and no more than so many boxes; let go of as the element goes (whatever thread frees it: it is only noted then, and they go at the next look).
struct HiddenKept {
  std::unique_ptr<Box> box;
  uint64_t at = 0;
  size_t count = 0;
  uint64_t styleVersion = 0;  // of the styles as a whole (fonts, sheets) when it was kept: what layout is made from is more than what the boxes hold
};
struct HiddenStash {
  std::unordered_map<const dom::Element*, HiddenKept> kept;
  size_t boxes = 0;
  uint64_t clock = 0;
  std::mutex goneLock;
  std::vector<const dom::Element*> gone;
};
HiddenStash& Hidden() {
  static HiddenStash& stash = *new HiddenStash();  // (never destroyed: elements go after it at exit)
  return stash;
}
constexpr uint64_t kHiddenLayouts = 16;  // how many layouts the boxes of a hidden element are kept for
constexpr size_t kHiddenBoxes = 1u << 16;  // and the most boxes kept
bool HiddenOff() {
  static const bool off = std::getenv("SOLAR_NO_HIDDEN_BOXES") != nullptr;
  return off;
}
size_t CountBoxes(const Box& box) {
  size_t n = 1;
  for (const auto& c : box.children) if (c) n += CountBoxes(*c);
  return n;
}
void HiddenDrop(HiddenStash& stash, std::unordered_map<const dom::Element*, HiddenKept>::iterator it) {
  stash.boxes -= it->second.count;
  const_cast<dom::Element*>(it->first)->layoutHiddenKept = false;
  stash.kept.erase(it);
}
// (The elements that went since the last look: before anything is looked up, for another element may be at the address of one of them.)
void HiddenSweepGone(HiddenStash& stash) {
  std::vector<const dom::Element*> gone;
  {
    std::lock_guard<std::mutex> lock(stash.goneLock);
    gone.swap(stash.gone);
  }
  for (const dom::Element* e : gone) {
    const auto it = stash.kept.find(e);
    if (it == stash.kept.end()) continue;
    stash.boxes -= it->second.count;
    stash.kept.erase(it);  // (the element is gone: its flag with it)
  }
}
void HiddenElementGone(dom::Element* element) {
  HiddenStash& stash = Hidden();
  std::lock_guard<std::mutex> lock(stash.goneLock);
  stash.gone.push_back(element);
}
// At the start of a build: what was kept too long, or past the most, goes.
void HiddenTick() {
  HiddenStash& stash = Hidden();
  ++stash.clock;
  HiddenSweepGone(stash);
  if (stash.kept.empty()) return;
  for (auto it = stash.kept.begin(); it != stash.kept.end();) {
    const auto next = std::next(it);
    if (it->second.at + kHiddenLayouts < stash.clock) HiddenDrop(stash, it);
    it = next;
  }
  while (stash.boxes > kHiddenBoxes && !stash.kept.empty()) {
    auto oldest = stash.kept.begin();
    for (auto it = stash.kept.begin(); it != stash.kept.end(); ++it) if (it->second.at < oldest->second.at) oldest = it;
    HiddenDrop(stash, oldest);
  }
}
// Whether the boxes kept are the ones made now but for how they were laid out (and the style objects, which are taken from those made): the same kinds of boxes for the
// same nodes, with the same styles and texts, nothing in them taken from where they are in the document. Nor anything replaced or a control (what they show can come
// to be another with nothing of the document changing), nor anything in another writing mode.
// Whether layout comes to the same from both (as Grafting asks): only the colors may differ.
bool SameButColors(const BoxStyle& a, const BoxStyle& b) {
  if (&a == &b) return true;
  BoxStyle other = b;
  other.color = a.color;
  other.backgroundColor = a.backgroundColor;
  if (FirstDifference(a, other) || !a.physicalStyle != !b.physicalStyle) return false;
  return !a.physicalStyle || SameButColors(*a.physicalStyle, *b.physicalStyle);
}
bool SameMade(Box& kept, const Box& made) {
  if (kept.kind != made.kind || kept.anonymous != made.anonymous || kept.inlineLevel != made.inlineLevel || kept.replaced || made.replaced || kept.formControl || made.formControl ||
      kept.outsideMarker != made.outsideMarker || kept.hasInlineContent != made.hasInlineContent || kept.node != made.node || kept.pseudo != made.pseudo || !kept.style || !made.style ||
      kept.children.size() != made.children.size() || kept.volatileSubtree || made.volatileSubtree || kept.forceBfc != made.forceBfc)
    return false;
  if (kept.style != made.style && !SameButColors(*kept.style, *made.style)) return false;  // (the styles are taken from those made: only layout's must be the same)
  if (made.style->writingMode != WritingMode::HorizontalTb || made.style->IsMulticol()) return false;
  if (kept.kind == Box::Kind::Text && kept.text != made.text) return false;  // (what is processed of it is layout's, from the text and the style)
  const BoxRare& a = kept.R();
  const BoxRare& b = made.R();
  if (a.textOffset != b.textOffset || a.attrWidth != b.attrWidth || a.attrHeight != b.attrHeight || a.listValue != 0 || b.listValue != 0 || a.rubyRole != b.rubyRole ||
      a.firstLineStyle || b.firstLineStyle || a.anchoredStyle || b.anchoredStyle || !a.firstLineEdits.empty() || !b.firstLineEdits.empty() || a.gridLines || b.gridLines)
    return false;
  for (size_t i = 0; i < made.children.size(); ++i) {
    if (!kept.children[i] || !made.children[i] || !SameMade(*kept.children[i], *made.children[i])) return false;
  }
  return true;
}
// Keeps the box of an element that has none now.
void HiddenKeep(dom::Element* hidden, std::unique_ptr<Box> box) {
  HiddenStash& stash = Hidden();
  if (!dom::g_elementGoneHook) dom::g_elementGoneHook = HiddenElementGone;
  HiddenSweepGone(stash);
  if (const auto was = stash.kept.find(hidden); was != stash.kept.end()) HiddenDrop(stash, was);
  HiddenKept& kept = stash.kept[hidden];
  kept.box = std::move(box);
  kept.box->parent = nullptr;
  kept.at = stash.clock;
  kept.count = CountBoxes(*kept.box);
  kept.styleVersion = css::StyleVersion();
  stash.boxes += kept.count;
  hidden->layoutHiddenKept = true;
}
// The box kept for an element shown again, taken out of the stash (null if there is none, or the styles as a whole changed since).
std::unique_ptr<Box> HiddenTake(dom::Element* element) {
  HiddenStash& stash = Hidden();
  HiddenSweepGone(stash);
  const auto found = stash.kept.find(element);
  if (found == stash.kept.end()) {
    element->layoutHiddenKept = false;
    return nullptr;
  }
  std::unique_ptr<Box> kept = found->second.box && found->second.styleVersion == css::StyleVersion() ? std::move(found->second.box) : nullptr;
  HiddenDrop(stash, found);
  return kept;
}

// The styles of the boxes made, given to the boxes kept (the same in every member: the objects of now).
void TakeStyles(Box& kept, const Box& made) {
  kept.style = made.style;
  for (size_t i = 0; i < made.children.size(); ++i) TakeStyles(*kept.children[i], *made.children[i]);
}

// A style that is the same as one that is held already is that one. Styles are made again whenever the document changes (the cache of SharedBoxStyle is let go then), and a
// page's tree held a copy of each next to the one before it, which the boxes made again had (1.4 KB each: thousands of them on a long page); one object for one style also
// lets what is kept by its address (the anonymous and derived copies, the comparisons of Grafting) be found again.
std::shared_ptr<const BoxStyle> Interned(std::shared_ptr<const BoxStyle> style) {
  static const bool off = std::getenv("SOLAR_NO_STYLE_INTERN") != nullptr;
  if (off || !style) return style;
  // (By the address of each, which a style takes off the table when it goes: a weak pointer to the style itself would hold its memory until it was looked at again.)
  using Table = std::unordered_map<size_t, std::vector<const BoxStyle*>>;
  static Table& table = *new Table();  // (never destroyed: styles go after it at exit)
  const BoxStyle& s = *style;
  size_t h = static_cast<size_t>(s.display) * 31 + static_cast<size_t>(s.position);
  const auto mix = [&](size_t v) { h = (h ^ v) * 0x100000001b3ull; };
  mix(std::hash<double>()(s.fontSize));
  mix(std::hash<double>()(s.width.value) + static_cast<size_t>(s.width.kind));
  mix(std::hash<double>()(s.height.value) + static_cast<size_t>(s.height.kind));
  for (int i = 0; i < 4; ++i) mix(std::hash<double>()(s.margin[i].value) ^ std::hash<double>()(s.padding[i].value) * 3 ^ std::hash<double>()(s.border[i]) * 7);
  mix(std::hash<std::string>()(s.color.str()));
  mix(std::hash<std::string>()(s.backgroundColor.str()));
  // (And what a pseudo-element's content, a counter or a font tells apart: 5000 line numbers of a code view (::before { content: attr(data-line-number) }) were one
  // bucket, and each new style was compared with every one before it, 3.5 s of a first layout.)
  mix(std::hash<std::string_view>()(std::string_view(s.content.str())));
  mix(std::hash<std::string_view>()(std::string_view(s.counterIncrement.str())) * 5 ^ std::hash<std::string_view>()(std::string_view(s.counterReset.str())) * 11);
  mix(std::hash<std::string_view>()(std::string_view(s.fontFamily.str())) ^ std::hash<std::string_view>()(std::string_view(s.lang.str())) * 13);
  // (And what a long list tells its rows apart by, each row a style of its own: where it is (top, a translate), its place in a stack, a flex order or a grid line. A
  // list of 5000 rows placed each by its own transform took 1.5 s to build, by `top` 0.5, by a grid line 1.7.)
  for (int i = 0; i < 4; ++i) mix(std::hash<double>()(s.inset[i].value) + static_cast<size_t>(s.inset[i].kind) * 17 + static_cast<size_t>(i));
  const auto text = [](const ThinString& t) { return std::hash<std::string_view>()(std::string_view(t.str())); };
  mix(text(s.transform) ^ text(s.translate) * 3 ^ text(s.rotate) * 5 ^ text(s.scale) * 7 ^ text(s.zIndex) * 11);
  mix(text(s.gridColumnStart) ^ text(s.gridColumnEnd) * 3 ^ text(s.gridRowStart) * 5 ^ text(s.gridRowEnd) * 7 ^ text(s.transformOrigin) * 11);
  mix(static_cast<size_t>(s.order) * 0x9e3779b97f4a7c15ull ^ std::hash<double>()(s.opacity) ^ std::hash<double>()(s.flexBasis.value) * 3 ^ std::hash<double>()(s.minWidth.value) * 5 ^
      std::hash<double>()(s.minHeight.value) * 7 ^ std::hash<double>()(s.maxWidth.value) * 11 ^ std::hash<double>()(s.maxHeight.value) * 13 ^ std::hash<double>()(s.textIndent.value) * 19 ^
      static_cast<size_t>(s.fontWeight) * 23 ^ std::hash<double>()(s.flexGrow) * 29);
  using Handles = std::unordered_map<const BoxStyle*, std::weak_ptr<const BoxStyle>>;
  static Handles& handles = *new Handles();
  std::vector<const BoxStyle*>& list = table[h];
  for (const BoxStyle* held : list) {
    if (!SameBoxStyle(*held, s)) continue;
    if (std::shared_ptr<const BoxStyle> found = handles[held].lock()) return found;
  }
  const BoxStyle* raw = style.get();
  std::shared_ptr<const BoxStyle> handle(raw, [style = std::move(style), h](const BoxStyle* gone) mutable {
    std::vector<const BoxStyle*>& at = table[h];
    std::erase(at, gone);
    if (at.empty()) table.erase(h);
    handles.erase(gone);
    style.reset();
  });
  list.push_back(raw);
  handles[raw] = handle;
  return handle;
}

}  // namespace

std::shared_ptr<const BoxStyle> AnonymousStyle(const BoxStyle& parent, Display display) {
  auto style = std::make_shared<BoxStyle>(parent);
  BoxStyle& s = *style;
  s.display = display;
  s.position = Position::Static;
  s.floating = Float::None;
  s.clear = Clear::None;
  s.boxSizing = BoxSizing::ContentBox;
  s.overflowX = s.overflowY = Overflow::Visible;
  s.width = s.height = s.minWidth = s.minHeight = Length();
  s.maxWidth = s.maxHeight = Length(Length::Kind::None);
  for (int i = 0; i < 4; ++i) {
    s.margin[i] = s.padding[i] = Length::Px(0);
    s.inset[i] = Length();
    s.border[i] = 0;
    s.borderStyle[i] = BorderStyle::None;
  }
  s.aspectRatio = 0;
  s.columnCount = 0;
  s.columnWidth = -1;
  s.columnFillAuto = false;
  s.columnSpanAll = false;
  s.breakBefore = s.breakAfter = s.breakInside = BreakKind::Auto;
  s.verticalAlign = VerticalAlign::Baseline;
  s.backgroundColor = "rgba(0, 0, 0, 0)";
  s.zIndex = "auto";
  return style;
}

std::shared_ptr<const BoxStyle> AnonymousStyle(const std::shared_ptr<const BoxStyle>& parent, Display display) {
  if (!parent) return AnonymousStyle(BoxStyle(), display);
  // (By the parent's style itself, not its address: the weak pointer is to the same object only while that object is alive.)
  struct Made {
    std::weak_ptr<const BoxStyle> parent;
    Display display;
    std::shared_ptr<const BoxStyle> style;
  };
  static thread_local std::unordered_map<const BoxStyle*, std::vector<Made>> made;
  std::vector<Made>& list = made[parent.get()];
  for (auto it = list.begin(); it != list.end();) {
    const bool same = !it->parent.owner_before(parent) && !parent.owner_before(it->parent) && !it->parent.expired();
    if (!same) { it = list.erase(it); continue; }
    if (it->display == display) return it->style;
    ++it;
  }
  if (made.size() > 4096) {
    made.clear();
    std::shared_ptr<const BoxStyle> style = Interned(AnonymousStyle(*parent, display));
    made[parent.get()].push_back({parent, display, style});
    return style;
  }
  std::shared_ptr<const BoxStyle> style = Interned(AnonymousStyle(*parent, display));
  list.push_back({parent, display, style});
  return style;
}

namespace {

bool IsHtmlSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

bool OnlyCollapsibleSpace(const Box& text) {
  if (text.style->whiteSpaceCollapse != WhiteSpaceCollapse::Collapse && text.style->whiteSpaceCollapse != WhiteSpaceCollapse::PreserveBreaks) return false;
  for (char c : text.text) {
    if (!IsHtmlSpace(c)) return false;
    if (c == '\n' && text.style->whiteSpaceCollapse == WhiteSpaceCollapse::PreserveBreaks) return false;
  }
  return true;
}

// The elements that are replaced by something that is not in the document, and what is known of the size of that.
// ---- Which picture an img has: srcset, sizes and picture (https://html.spec.whatwg.org/multipage/images.html#updating-the-image-data) ----
struct SrcCandidate {
  std::string url;
  double width = -1, density = -1;  // from a w or an x descriptor; -1: none
};

// Parsing a srcset attribute.
std::vector<SrcCandidate> ParseSrcset(const std::string& input) {
  std::vector<SrcCandidate> out;
  size_t pos = 0;
  const size_t n = input.size();
  while (true) {
    while (pos < n && (IsHtmlSpace(input[pos]) || input[pos] == ',')) ++pos;
    if (pos >= n) return out;
    size_t start = pos;
    while (pos < n && !IsHtmlSpace(input[pos])) ++pos;
    std::string url = input.substr(start, pos - start);
    std::vector<std::string> descriptors;
    if (!url.empty() && url.back() == ',') {
      while (!url.empty() && url.back() == ',') url.pop_back();
    } else {
      std::string current;
      bool inParens = false, after = false;
      while (true) {
        if (!after) while (pos < n && IsHtmlSpace(input[pos])) { if (!current.empty() && !inParens) { descriptors.push_back(current); current.clear(); } ++pos; }
        if (pos >= n) { if (!current.empty()) descriptors.push_back(current); break; }
        const char c = input[pos];
        if (inParens) { current += c; if (c == ')') inParens = false; }
        else if (c == ',') { ++pos; if (!current.empty()) descriptors.push_back(current); break; }
        else if (c == '(') { current += c; inParens = true; }
        else current += c;
        ++pos;
      }
    }
    if (url.empty()) continue;
    SrcCandidate candidate;
    candidate.url = url;
    bool error = false;
    double height = -1;
    for (const std::string& d : descriptors) {
      const char last = d.back();
      const std::string value = d.substr(0, d.size() - 1);
      char* end = nullptr;
      const double number = value.empty() ? 0 : std::strtod(value.c_str(), &end);
      const bool numeric = !value.empty() && end && *end == '\0' && value.find_first_not_of("0123456789.eE+-") == std::string::npos;
      if (last == 'w' && numeric && value.find_first_not_of("0123456789") == std::string::npos) {
        if (candidate.width >= 0 || candidate.density >= 0 || number == 0) error = true;
        else candidate.width = number;
      } else if (last == 'x' && numeric && value[0] != '+') {
        if (candidate.width >= 0 || candidate.density >= 0 || height >= 0 || number < 0) error = true;
        else candidate.density = number;
      } else if (last == 'h' && numeric && value.find_first_not_of("0123456789") == std::string::npos) {
        if (candidate.density >= 0 || height >= 0) error = true;
        else height = number;
      } else {
        error = true;
      }
    }
    if (height >= 0 && candidate.width < 0) error = true;
    if (!error) out.push_back(candidate);
  }
}

// A length of the sizes attribute in pixels, or a negative number if it is not one this understands: numbers with px, vw, vh, vmin, vmax, em and rem, and calc(), min(), max() and clamp() of them.
struct LengthParser {
  const std::string& t;
  size_t i = 0;
  const css::MediaEnvironment& env;
  bool bad = false;
  void Space() { while (i < t.size() && IsHtmlSpace(t[i])) ++i; }
  bool Is(const char* word) { return t.compare(i, std::strlen(word), word) == 0; }
  double Value() {  // a number with a unit, a function, or a parenthesized sum
    Space();
    if (i >= t.size()) { bad = true; return 0; }
    if (t[i] == '(') { ++i; const double v = Sum(); Space(); if (i < t.size() && t[i] == ')') ++i; else bad = true; return v; }
    for (const char* fn : {"calc(", "min(", "max(", "clamp("}) {
      if (Is(fn)) {
        const std::string name(fn);
        i += name.size();
        std::vector<double> args;
        args.push_back(Sum());
        Space();
        while (i < t.size() && t[i] == ',') { ++i; args.push_back(Sum()); Space(); }
        if (i < t.size() && t[i] == ')') ++i; else bad = true;
        if (name == "calc(") return args.empty() ? 0 : args[0];
        if (name == "min(") return *std::min_element(args.begin(), args.end());
        if (name == "max(") return *std::max_element(args.begin(), args.end());
        return args.size() == 3 ? std::max(args[0], std::min(args[1], args[2])) : (bad = true, 0.0);
      }
    }
    char* end = nullptr;
    const double number = std::strtod(t.c_str() + i, &end);
    if (end == t.c_str() + i) { bad = true; return 0; }
    i = static_cast<size_t>(end - t.c_str());
    size_t u = i;
    while (u < t.size() && std::isalpha(static_cast<unsigned char>(t[u]))) ++u;
    const std::string unit = t.substr(i, u - i);
    i = u;
    if (unit == "px") return number;
    if (unit == "vw") return number * env.width / 100;
    if (unit == "vh") return number * env.height / 100;
    if (unit == "vmin") return number * std::min(env.width, env.height) / 100;
    if (unit == "vmax") return number * std::max(env.width, env.height) / 100;
    if (unit == "em" || unit == "rem") return number * 16;
    if (unit.empty()) return number;  // (a bare number: a factor in calc(), or 0)
    bad = true;
    return 0;
  }
  double Product() {
    double v = Value();
    for (;;) {
      Space();
      if (i < t.size() && t[i] == '*') { ++i; v *= Value(); }
      else if (i < t.size() && t[i] == '/') { ++i; const double d = Value(); if (d == 0) bad = true; else v /= d; }
      else return v;
    }
  }
  double Sum() {
    double v = Product();
    for (;;) {
      Space();
      if (i < t.size() && (t[i] == '+' || t[i] == '-') && i + 1 < t.size() && IsHtmlSpace(t[i + 1])) { const char op = t[i++]; const double r = Product(); v = op == '+' ? v + r : v - r; }
      else return v;
    }
  }
};

double SizesLength(const std::string& text, const css::MediaEnvironment& environment) {
  std::string t = text;
  while (!t.empty() && IsHtmlSpace(t.back())) t.pop_back();
  size_t first = 0;
  while (first < t.size() && IsHtmlSpace(t[first])) ++first;
  t = t.substr(first);
  if (t.empty() || t[0] == '-' || t[0] == '+') return -1;
  // A plain number is only valid as zero.
  LengthParser parser{t, 0, environment};
  const double v = parser.Sum();
  parser.Space();
  if (parser.bad || parser.i != t.size() || v < 0) return -1;
  const bool isFunction = t.find('(') != std::string::npos;
  if (!isFunction) { char* end = nullptr; std::strtod(t.c_str(), &end); if (*end == '\0' && v != 0) return -1; }
  return v;
}

double SourceSize(const std::string& sizes, const css::MediaEnvironment& environment) {
  size_t at = 0;
  const std::string& text = sizes;
  while (at <= text.size()) {
    int depth = 0;
    size_t end = at;
    for (; end < text.size(); ++end) {
      if (text[end] == '(') ++depth;
      else if (text[end] == ')') --depth;
      else if (text[end] == ',' && depth == 0) break;
    }
    std::string entry = text.substr(at, end - at);
    at = end + 1;
    while (!entry.empty() && IsHtmlSpace(entry.back())) entry.pop_back();
    size_t first = 0;
    while (first < entry.size() && IsHtmlSpace(entry[first])) ++first;
    entry = entry.substr(first);
    if (entry.empty()) continue;
    // The length is the last word; what is before is the media condition.
    size_t cut = entry.size();
    int d = 0;
    while (cut > 0) {
      const char c = entry[cut - 1];
      if (c == ')') ++d;
      else if (c == '(') --d;
      else if (IsHtmlSpace(c) && d == 0) break;
      --cut;
    }
    const double length = SizesLength(entry.substr(cut), environment);
    if (length < 0) continue;
    std::string condition = entry.substr(0, cut);
    while (!condition.empty() && IsHtmlSpace(condition.back())) condition.pop_back();
    if (condition.empty() || css::MediaQueryMatches(condition.front() == '(' ? condition : "(" + condition + ")", environment)) return length;
  }
  return environment.width;
}

// The address (as written) of the picture: by the width and the density of the candidates, the first one that has the density of the screen or more, else the last.
std::pair<std::string, double> PickCandidate(std::vector<SrcCandidate> candidates, const std::string& sizes, bool hasSizes, const css::MediaEnvironment& environment) {
  if (candidates.empty()) return {"", 1};
  const double size = hasSizes ? SourceSize(sizes, environment) : environment.width;
  std::vector<std::pair<std::string, double>> list;
  for (const SrcCandidate& c : candidates) {
    const double density = c.width >= 0 ? (size > 0 ? c.width / size : 0) : c.density < 0 ? 1 : c.density;
    bool seen = false;
    for (const auto& u : list) if (u.second == density) seen = true;
    if (!seen) list.emplace_back(c.url, density);
  }
  for (const auto& u : list) if (u.second >= environment.resolution) return u;
  return list.back();
}

// The address as written, and the density of the picture (its size is divided by it).
std::pair<std::string, double> ChooseImageSource(const dom::Element* element) {
  const css::MediaEnvironment environment = css::EnvironmentFor(element->nodeDocument);
  auto attr = [](const dom::Element* e, const char* name, std::string& out) {
    if (const dom::Attr* a = e->FindAttribute(name)) { out = a->Value(); return true; }
    return false;
  };
  const dom::Node* parent = dom::ParentOf(element);
  if (parent && parent->IsElement() && static_cast<const dom::Element*>(parent)->localName == "picture") {
    for (const dom::Node* child = dom::FirstChildOf(parent); child && child != element; child = child->nextSibling) {
      if (!child->IsElement()) continue;
      const dom::Element* source = static_cast<const dom::Element*>(child);
      if (source->localName != "source") continue;
      std::string srcset, type, media, sizes;
      if (!attr(source, "srcset", srcset)) continue;
      if (attr(source, "type", type)) {
        std::string lowered;
        for (char c : type) lowered += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        lowered = lowered.substr(0, lowered.find(';'));
        while (!lowered.empty() && IsHtmlSpace(lowered.back())) lowered.pop_back();
        size_t f = 0;
        while (f < lowered.size() && IsHtmlSpace(lowered[f])) ++f;
        lowered = lowered.substr(f);
        if (!lowered.empty() && lowered != "image/png" && lowered != "image/jpeg" && lowered != "image/gif" && lowered != "image/webp" && lowered != "image/svg+xml" && lowered != "image/bmp" && lowered != "image/x-icon" && lowered != "image/apng") continue;
      }
      if (attr(source, "media", media) && !media.empty() && !css::MediaQueryMatches(media, environment)) continue;
      const bool hasSizes = attr(source, "sizes", sizes);
      const auto picked = PickCandidate(ParseSrcset(srcset), sizes, hasSizes, environment);
      if (!picked.first.empty()) return picked;
    }
  }
  std::string src, srcset, sizes;
  attr(element, "src", src);
  attr(element, "srcset", srcset);
  const bool hasSizes = attr(element, "sizes", sizes);
  std::vector<SrcCandidate> candidates = ParseSrcset(srcset);
  if (!src.empty()) candidates.push_back({src, -1, -1});
  return PickCandidate(std::move(candidates), sizes, hasSizes, environment);
}

bool ReplacedSize(dom::Element* element, Box& box) {
  const std::string& name = element->localName;
  const bool html = element->IsHtml();
  // (The document's base address is asked only by the pictures, the inputs of a picture and the videos that need it, not by every element.)
  std::optional<std::string> baseKept;
  const auto baseOf = [&]() -> const std::string& {
    if (!baseKept) baseKept = dom::DocumentBaseUri(element->nodeDocument);
    return *baseKept;
  };
  const bool svgRoot = element->namespaceUri == dom::kSvgNamespace && name == "svg" && !(dom::ParentOf(element) && dom::ParentOf(element)->IsElement() && static_cast<dom::Element*>(dom::ParentOf(element))->namespaceUri == dom::kSvgNamespace);
  if (!html && !svgRoot) return false;
  const auto attribute = [&](const char* attr) -> double {
    const dom::Attr* a = element->FindAttribute(attr);
    if (!a) return -1;
    char* end = nullptr;
    const double v = std::strtod(a->Value().c_str(), &end);
    if (end == a->Value().c_str() || v < 0) return -1;
    const std::string unit = end;
    return (unit.empty() || unit == "px") ? v : -1;
  };
  if (svgRoot) {
    box.W().attrWidth = attribute("width");
    box.W().attrHeight = attribute("height");
    box.W().naturalWidth = box.R().attrWidth;
    box.W().naturalHeight = box.R().attrHeight;
    if (const dom::Attr* vb = element->FindAttribute("viewBox")) {
      double v[4] = {0, 0, 0, 0};
      const char* p = vb->Value().c_str();
      int n = 0;
      while (n < 4) {
        char* e = nullptr;
        while (*p == ' ' || *p == ',') ++p;
        v[n] = std::strtod(p, &e);
        if (e == p) break;
        p = e;
        ++n;
      }
      if (n == 4 && v[2] > 0 && v[3] > 0) box.W().naturalRatio = v[2] / v[3];
    }
    // The ratio is that of the attributes when there are both; the view box is for when there is not.
    if (box.R().attrWidth > 0 && box.R().attrHeight > 0) box.W().naturalRatio = box.R().attrWidth / box.R().attrHeight;
    if (box.R().naturalWidth < 0 && box.R().naturalHeight < 0 && box.R().naturalRatio == 0) { box.W().naturalWidth = 300; box.W().naturalHeight = 150; box.W().defaultSize = true; }
    return true;
  }
  if (name == "img" || (name == "input" && element->FindAttribute("type") && element->FindAttribute("type")->Value() == "image")) {
    box.W().attrWidth = attribute("width");
    box.W().attrHeight = attribute("height");
    const auto chosen = name == "img" ? ChooseImageSource(element) : std::make_pair(element->FindAttribute("src") ? element->FindAttribute("src")->Value() : std::string(), 1.0);
    const std::string& src = chosen.first;
    const double density = chosen.second > 0 ? chosen.second : 1;
    double w = -1, h = -1, ratio = 0;
    if (!src.empty()) box.W().imageUrl = AbsoluteAddress(src, baseOf());
    if (!src.empty() && box.R().attrWidth > 0 && box.R().attrHeight > 0) {
      // A picture with both its sizes given is laid out by them: what it is is not waited for (and the page is not laid out again when it comes).
      box.W().naturalWidth = box.R().attrWidth;
      box.W().naturalHeight = box.R().attrHeight;
      box.W().naturalRatio = box.R().attrWidth / box.R().attrHeight;
    } else if (!src.empty() && ImageMetricsOf(src, baseOf(), w, h, ratio)) {
      box.W().naturalWidth = w / density;
      box.W().naturalHeight = h / density;
      box.W().naturalRatio = ratio;
    } else {
      box.W().naturalWidth = box.W().naturalHeight = 0;  // broken: nothing, unless the attributes say
      box.W().naturalRatio = 0;
    }
    return true;
  }
  if (name == "canvas") {
    box.W().naturalWidth = attribute("width");
    box.W().naturalHeight = attribute("height");
    if (box.R().naturalWidth < 0) box.W().naturalWidth = 300;
    if (box.R().naturalHeight < 0) box.W().naturalHeight = 150;
    box.W().naturalRatio = box.R().naturalHeight > 0 ? box.R().naturalWidth / box.R().naturalHeight : 0;
    return true;
  }
  if (name == "video" || name == "iframe" || name == "embed" || name == "object") {
    box.W().attrWidth = attribute("width");
    box.W().attrHeight = attribute("height");
    box.W().naturalWidth = 300;
    box.W().naturalHeight = 150;
    box.W().naturalRatio = name == "video" ? 0 : 2;
    if (name == "video") {
      if (const dom::Attr* poster = element->FindAttribute("poster")) {
        if (!poster->Value().empty()) box.W().imageUrl = AbsoluteAddress(poster->Value(), baseOf());
      }
      // A video that has its first pictures is as large as they are.
      if (auto player = media::SourceOf(element)) {
        const media::PlayerState state = player->State();
        if (state.videoWidth > 0 && state.videoHeight > 0) {
          box.W().naturalWidth = state.videoWidth;
          box.W().naturalHeight = state.videoHeight;
          box.W().naturalRatio = static_cast<double>(state.videoWidth) / state.videoHeight;
        }
      }
    }
    return true;
  }
  return false;
}

long g_visited = 0, g_recomputed = 0, g_reused = 0, g_restyled = 0;

// A replaced element whose box is made from its own nodes and the cache of pictures alone: an outer svg, or an img whose picture is its src alone (not one with
// candidates for the size of the window or its density, srcset, nor one in a picture element, whose sources go by media queries).
bool BoxFromOwnNodes(const dom::Element* element) {
  if (element->namespaceUri == dom::kSvgNamespace && element->localName == "svg") return true;
  if (!element->IsHtml("img") || element->FindAttribute("srcset")) return false;
  const dom::Node* parent = dom::ParentOf(element);
  return !(parent && parent->IsElement() && static_cast<const dom::Element*>(parent)->localName == "picture");
}

class Builder {
 public:
  Builder(LayoutContext& lc, Tree* previous) : lc_(lc), previous_(previous) {}

  uint64_t Serial() const { return serial_; }
  bool Reusing() const { return canReuse_; }
  // The boxes taken over from the tree before, with the box they were children of there and where among its children; and those of them under which something is
  // to be laid out again (restyled for layout, or with boxes taken out or put in).
  const std::unordered_map<const Box*, std::pair<const Box*, uint32_t>>& TakenFrom() const { return takenFrom_; }
  const std::unordered_set<const Box*>& TakenToLayOut() const { return takenToLayOut_; }

  // https://www.w3.org/TR/css-overflow-3/#overflow-propagation: the overflow of the root element is the viewport's, or the body's if the root
  // element's is visible; the element it came from does not clip.
  void PropagateViewportOverflow(Box& initial, dom::Document* document) {
    Box* html = nullptr;
    for (auto& c : initial.children) if (c->node == document->DocumentElement()) html = c.get();
    if (!html) return;
    const auto visible = [](const BoxStyle& p) { return p.overflowX == Overflow::Visible && p.overflowY == Overflow::Visible; };
    Box* source = html;
    if (visible(html->style->Physical())) {
      source = nullptr;
      for (auto& c : html->children) {
        if (c->node && c->node->IsElement() && static_cast<dom::Element*>(c->node)->IsHtml("body")) {
          source = c.get();
          break;
        }
      }
    }
    if (!source) return;
    const BoxStyle& p = source->style->Physical();
    if (visible(p)) return;
    Overflow x = p.overflowX, y = p.overflowY;
    // clip is hidden for the viewport; a visible one beside a scrolling one is auto.
    if (x == Overflow::Clip) x = Overflow::Hidden;
    if (y == Overflow::Clip) y = Overflow::Hidden;
    if (x == Overflow::Visible) x = Overflow::Auto;
    if (y == Overflow::Visible) y = Overflow::Auto;
    lc_.tree.viewportOverflowX = x;
    lc_.tree.viewportOverflowY = y;
    auto style = std::make_shared<BoxStyle>(*source->style);
    style->overflowX = style->overflowY = Overflow::Visible;
    if (style->physicalStyle) {
      auto physical = std::make_shared<BoxStyle>(*style->physicalStyle);
      physical->overflowX = physical->overflowY = Overflow::Visible;
      style->physicalStyle = physical;
    }
    source->style = style;
  }

  void Build(dom::Document* document) {
    // (What the style sheets say of counter styles is read again only when they changed: every pass of a page with a megabyte of rules went through all of them.)
    static thread_local dom::Document* cachedDocument = nullptr;
    static thread_local uint64_t cachedVersion = 0, cachedRoot = 0;
    static thread_local std::shared_ptr<CounterStyles> cached;
    const uint64_t sheets = css::LayoutSheetsVersion();
    const dom::Element* rootElement = document ? document->DocumentElement() : nullptr;
    const uint64_t rootSerial = rootElement ? rootElement->serial : 0;
    if (!cached || cachedDocument != document || cachedVersion != sheets || cachedRoot != rootSerial) {
      cached = std::make_shared<CounterStyles>(document);
      cachedDocument = document;
      cachedVersion = sheets;
      cachedRoot = rootSerial;
    }
    styles_ = cached;
    auto root = std::make_unique<Box>();
    root->kind = Box::Kind::Block;
    root->anonymous = true;
    root->node = document;
    root->style = AnonymousStyle(BoxStyle(), Display::Block);
    Box* initial = root.get();
    lc_.tree.root = std::move(root);
    dom::Element* html = document->DocumentElement();
    reuse_ = css::StyleReuseFor(document);
    // (The boxes are of the flat tree: what a shadow host, a slot or an element of a shadow tree has is made again, and nothing above it is taken over as it was.)
    {
      // (What is kept of the styles is checked against the animations, which are brought up to date by asking for a style.)
      const css::MediaEnvironment env = css::EnvironmentFor(document);
      environmentKey_ = std::hash<double>()(env.width) * 31 + std::hash<double>()(env.height) * 17 + std::hash<double>()(env.resolution) * 7 + std::hash<std::string>()(env.colorScheme);
    }
    if (html) css::ComputedValue(lc_.ctx, html, "display");
    // The boxes of the tree before are kept for what has not changed, when nothing in the document makes a box depend on more than its own subtree.
    canReuse_ = previous_ && previous_->root && reuse_.allowed && !getenv("SOLAR_NOREUSE") && !document->contentVisibilityAutoSeen &&
                !(previous_ && (previous_->firstLetterApplied || previous_->firstLineApplied || previous_->truncated)) && g_previewBudget == 0;
    if (getenv("SOLAR_LAYOUT_DEBUG")) std::fprintf(stderr, "  build: previous %d allowed %d shadows %d cvauto %d firstLetter %d firstLine %d -> reuse %d\n", previous_ != nullptr, reuse_.allowed, dom::HasShadowTrees(), document->contentVisibilityAutoSeen, css::g_firstLetterSeen, css::g_firstLineSeen, canReuse_);
    // (Not when the styles as a whole are others than the tree before was made with: a font that came is more than what the boxes hold.)
    restyleAllowed_ = canReuse_ && previous_->styleVersion == css::StyleVersion() && !getenv("SOLAR_NO_RESTYLE");
    // (The copies a box taken over has were made by a build before: they are known by what they were made from as long as a box has them.)
    if (canReuse_ && previous_->derivedStyles) derived_ = *static_cast<const DerivedMap*>(previous_->derivedStyles.get());
    if (canReuse_) {
      lc_.tree.boxesOf = std::move(previous_->boxesOf);
      previous_->damaged = true;
    }
    g_visited = g_recomputed = g_reused = g_restyled = 0;
    if (html) BuildElement(*initial, html);
    // (Any a restyle worked out that the build did not come to is put back as it was: its box was not made with it.)
    for (auto& [element, saved] : planned_) {
      saved.element->layoutStyle = std::move(saved.style);
      saved.element->layoutStamp = saved.stamp;
      saved.element->layoutToken = std::move(saved.token);
      saved.element->layoutLang = saved.lang;
    }
    planned_.clear();
    if (getenv("SOLAR_LAYOUT_DEBUG")) std::fprintf(stderr, "  build: visited %ld, style made again for %ld, boxes reused %ld (restyled where they are %ld)\n", g_visited, g_recomputed, g_reused, g_restyled);
    Normalize(*initial);
    ApplyFirstLetters(lc_, *initial);
    ApplyFirstLines(lc_, *initial);
    AttachMarkers(*initial);
    PropagateViewportOverflow(*initial, document);
    std::erase_if(derived_, [](const auto& entry) { return entry.second.second.use_count() <= 1; });
    lc_.tree.derivedStyles = derivedHeld_;
  }

 private:
  LayoutContext& lc_;
  solar::css::StyleReuse reuse_;
  uint64_t environmentKey_ = 0;
  std::shared_ptr<void> lastToken_;  // the token of the style SharedBoxStyle read last (null when it has none), and the language it was read for
  std::string lastLang_;
  bool dirtyBelow_ = false;  // the style of an element above was made again (the boxes under it are made again)
  bool langBelow_ = false;   // an element above has other attributes (or another parent) than it had: what is read of the styles under it (the language) may be another
  Tree* previous_ = nullptr;
  bool canReuse_ = false;
  // Copies of a style that differ from it in one thing (a flex item's inline display made a block's, a positioned element's display): one for each style they are made from, not one
  // for each box (a copy is over 2 KB, and the inline flex items of a comment page made 18,000 of them, 40 MB).
  // (Kept with the tree: a box that is restyled where it is (RestyleInPlace) is told by them what its style was made from.)
  struct DerivedKey {
    size_t operator()(const std::pair<const BoxStyle*, int>& key) const { return std::hash<const void*>()(key.first) * 31 + static_cast<size_t>(key.second); }
  };
  using DerivedMap = std::unordered_map<std::pair<const BoxStyle*, int>, std::pair<std::shared_ptr<const BoxStyle>, std::shared_ptr<const BoxStyle>>, DerivedKey>;
  std::shared_ptr<DerivedMap> derivedHeld_ = std::make_shared<DerivedMap>();
  DerivedMap& derived_ = *derivedHeld_;
  enum DerivedKind { kBlockified = 1, kOutOfFlow = 2, kGeneratedOutOfFlow = 3 };
  static void OutOfFlowDisplay(BoxStyle& changed) {
    switch (changed.display) {
      case Display::InlineBlock: case Display::Inline: changed.display = Display::Block; break;
      case Display::InlineFlex: changed.display = Display::Flex; break;
      case Display::InlineGrid: changed.display = Display::Grid; break;
      case Display::InlineTable: changed.display = Display::Table; break;
      // (a ruby annotation or base that floats or is positioned is a block: it is not part of the ruby any more)
      case Display::RubyText: case Display::RubyBase: case Display::RubyTextContainer: case Display::RubyBaseContainer: changed.display = Display::Block; break;
      default: break;
    }
  }
  std::shared_ptr<const BoxStyle> DerivedOfKind(const std::shared_ptr<const BoxStyle>& source, int kind) {
    switch (kind) {
      case kBlockified: return Derived(source, kBlockified, [](BoxStyle& changed) { changed.display = Blockified(changed.display); });
      case kOutOfFlow: return Derived(source, kOutOfFlow, OutOfFlowDisplay);
      default: return Derived(source, kGeneratedOutOfFlow, [](BoxStyle& changed) { changed.display = Display::Block; });
    }
  }
  template <typename Change>
  std::shared_ptr<const BoxStyle> Derived(const std::shared_ptr<const BoxStyle>& source, DerivedKind kind, Change change) {
    // (The source is kept with the copy: its address is not another style's while the copy is looked up by it.)
    auto [slot, fresh] = derived_.try_emplace({source.get(), static_cast<int>(kind)});
    if (fresh) {
      auto copy = std::make_shared<BoxStyle>(*source);
      change(*copy);
      slot->second = {source, Interned(std::move(copy))};
    }
    return slot->second.second;
  }
  static inline uint64_t g_serial = 0;
  const uint64_t serial_ = ++g_serial;
  uint64_t listEvents_ = 0;  // counted when a list item is numbered by those before it (not for what is around a list: it numbers its own items): see volatileEvents_
  uint64_t volatileEvents_ = 0;  // counted when something is built that depends on more than the nodes under it (counters, replaced contents)
  std::unordered_map<const Box*, std::unique_ptr<Box>*> slots_;  // where the boxes of the tree before are held
  bool restyleAllowed_ = false;  // boxes of the tree before may be restyled where they are (see RestyleInPlace)
  struct RestyleSaved {
    dom::Element* element;
    std::shared_ptr<const void> style;
    dom::Element::LayoutStamp stamp;
    std::shared_ptr<void> token;
    dom::Name lang;
    bool made = false, attrChanged = false, styleChanged = false, structureChanged = true;  // what StyleFor found
  };
  std::unordered_map<const dom::Element*, RestyleSaved> planned_;  // the elements a restyle that was not made worked out the styles of
  // (Hashed: a restyle of a whole page asks one of these for each of its boxes, and an ordered map's walk down its tree was a fourteenth of a theme change.)
  struct StylePairHash {
    size_t operator()(const std::pair<const BoxStyle*, const BoxStyle*>& p) const {
      const uint64_t a = reinterpret_cast<uintptr_t>(p.first), b = reinterpret_cast<uintptr_t>(p.second);
      return static_cast<size_t>((a * 0x9E3779B97F4A7C15ull) ^ (b + 0x632BE59BD9B4E019ull + (a << 6) + (a >> 2)));
    }
  };
  std::unordered_map<std::pair<const BoxStyle*, const BoxStyle*>, bool, StylePairHash> boxesSame_;
  std::unordered_map<std::pair<const BoxStyle*, const BoxStyle*>, bool, StylePairHash> sameStyles_;
  std::unordered_map<const BoxStyle*, std::pair<const BoxStyle*, int>> madeFrom_;  // the copies of styles of the tree before, by what each was made from (see Rederived)
  bool madeFromBuilt_ = false;
  std::shared_ptr<CounterStyles> styles_;

  // ---- Counters (https://www.w3.org/TR/css-lists-3/#counters) ----
  std::map<std::string, std::vector<int>> counters_;
  std::vector<std::vector<std::string>> frames_;
  int quoteDepth_ = 0;

  static std::vector<std::pair<std::string, int>> ParseCounterList(const std::string& text, int defaultValue) {
    std::vector<std::pair<std::string, int>> out;
    if (text == "none" || text.empty()) return out;
    const solar::css::ComponentValues values = solar::css::ParseComponentValues(text);
    for (size_t i = 0; i < values.size(); ++i) {
      if (!values[i].IsIdent()) continue;
      int value = defaultValue;
      const size_t nameAt = i;
      size_t j = i + 1;
      while (j < values.size() && values[j].IsWhitespace()) ++j;
      if (j < values.size() && values[j].IsToken(solar::css::Token::Type::Number)) {
        value = static_cast<int>(values[j].token.number);
        i = j;
      }
      out.push_back({values[nameAt].token.value, value});
    }
    return out;
  }

  void Instantiate(const std::string& name, int value) {
    if (frames_.empty()) frames_.emplace_back();
    auto& frame = frames_.back();
    // Two resets of one name in a scope: the second replaces the first.
    if (std::find(frame.begin(), frame.end(), name) != frame.end() && !counters_[name].empty()) {
      counters_[name].back() = value;
      return;
    }
    counters_[name].push_back(value);
    frame.push_back(name);
  }

  void ApplyCounters(const BoxStyle& style, bool listItem, dom::Element* element) {
    // (What reads or sets a counter depends on the elements before it.)
    // (What the user agent gives a list, a reset of the item counter, is the list numbering its own items: that is a list event and no more.)
    const bool listReset = element && element->IsHtml() && (element->localName == "ol" || element->localName == "ul" || element->localName == "menu" || element->localName == "dir") &&
                           (style.counterReset == "list-item" || style.counterReset == "list-item 0");
    if ((!listReset && !style.counterReset.empty() && style.counterReset != "none") || (!style.counterIncrement.empty() && style.counterIncrement != "none") || (!style.counterSet.empty() && style.counterSet != "none")) {
      ++volatileEvents_;
    } else if (listItem || (element && element->IsHtml() && (element->localName == "ol" || element->localName == "ul" || element->localName == "menu" || element->localName == "dir" || element->localName == "li"))) {
      ++listEvents_;
    }
    for (const auto& [name, value] : ParseCounterList(style.counterReset, 0)) Instantiate(name, value);
    // HTML: ol, ul and menu reset the list item counter; li may set it.
    if (element && element->IsHtml()) {
      const std::string& n = element->localName;
      if (n == "ol" || n == "ul" || n == "menu" || n == "dir") {
        int start = 0;
        if (n == "ol") {
          if (const dom::Attr* a = element->FindAttribute("start")) start = std::atoi(a->Value().c_str()) - 1;
          if (element->FindAttribute("reversed")) {
            int count = 0;
            for (dom::Node* c = dom::FirstChildOf(element); c; c = dom::NextSiblingOf(c)) if (c->IsElement() && static_cast<dom::Element*>(c)->IsHtml("li")) ++count;
            const dom::Attr* a = element->FindAttribute("start");
            start = (a ? std::atoi(a->Value().c_str()) : count) + 1;
          }
        }
        Instantiate("list-item", start);
      }
    }
    bool incrementsListItem = false;
    for (const auto& [name, value] : ParseCounterList(style.counterIncrement, 1)) {
      if (counters_[name].empty()) Instantiate(name, 0);
      counters_[name].back() += value;
      if (name == "list-item") incrementsListItem = true;
    }
    if (listItem && !incrementsListItem) {
      if (counters_["list-item"].empty()) Instantiate("list-item", 0);
      const bool reversed = [&] {
        for (dom::Node* p = element ? dom::ParentOf(element) : nullptr; p; p = nullptr) return p->IsElement() && static_cast<dom::Element*>(p)->FindAttribute("reversed") != nullptr;
        return false;
      }();
      counters_["list-item"].back() += reversed ? -1 : 1;
      if (element && element->IsHtml("li")) {
        if (const dom::Attr* a = element->FindAttribute("value")) counters_["list-item"].back() = std::atoi(a->Value().c_str());
      }
    }
    for (const auto& [name, value] : ParseCounterList(style.counterSet, 0)) {
      if (counters_[name].empty()) Instantiate(name, 0);
      counters_[name].back() = value;
    }
  }

  void PushFrame() { frames_.emplace_back(); }
  void PopFrame() {
    if (frames_.empty()) return;
    for (const std::string& name : frames_.back()) {
      auto& stack = counters_[name];
      if (!stack.empty()) stack.pop_back();
    }
    frames_.pop_back();
  }

  static std::string ToRoman(int n, bool upper) {
    if (n <= 0 || n >= 4000) return std::to_string(n);
    static const std::pair<int, const char*> table[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
    std::string out;
    for (const auto& [value, symbol] : table) while (n >= value) { out += symbol; n -= value; }
    if (upper) for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
  }
  static std::string Alphabetic(int n, const char32_t* letters, int count) {
    if (n <= 0) return std::to_string(n);
    std::string out;
    while (n > 0) {
      --n;
      std::string one;
      solar::css::AppendUtf8(one, letters[n % count]);
      out = one + out;
      n /= count;
    }
    return out;
  }

  // The counter's value in a list-style-type; empty for none.
  std::string FormatCounter(int n, const std::string& type) {
    if (type == "none") return "";
    if (!type.empty() && (type[0] == '"' || type[0] == '\'')) return type.substr(1, type.size() - 2);
    return styles_->Format(type.empty() ? "decimal" : type, n);
  }
  static std::string OldFormatCounter(int n, const std::string& type) {
    static const char32_t latin[] = U"abcdefghijklmnopqrstuvwxyz";
    static const char32_t latinUpper[] = U"ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static const char32_t greek[] = U"αβγδεζηθικλμνξοπρστυφχψω";
    if (type == "none") return "";
    if (type == "decimal" || type.empty()) return std::to_string(n);
    if (type == "decimal-leading-zero") {
      const int m = n < 0 ? -n : n;
      return std::string(n < 0 ? "-" : "") + (m < 10 ? "0" : "") + std::to_string(m);
    }
    if (type == "lower-roman") return ToRoman(n, false);
    if (type == "upper-roman") return ToRoman(n, true);
    if (type == "lower-alpha" || type == "lower-latin") return Alphabetic(n, latin, 26);
    if (type == "upper-alpha" || type == "upper-latin") return Alphabetic(n, latinUpper, 26);
    if (type == "lower-greek") return Alphabetic(n, greek, 24);
    if (type == "disc") return "\xE2\x80\xA2";
    if (type == "circle") return "\xE2\x97\xA6";
    if (type == "square") return "\xE2\x96\xAA";
    if (type.size() >= 2 && (type[0] == '"' || type[0] == '\'')) return type.substr(1, type.size() - 2);
    return std::to_string(n);
  }

  // The text of a content value, with counters worked out now; false if it is not text (none, normal).
  bool ContentText(const BoxStyle& style, dom::Element* element, std::string& out) {
    if (style.content == "normal" || style.content == "none" || style.content.empty()) return false;
    if (style.content.find("counter") != std::string::npos || style.content.find("quote") != std::string::npos) ++volatileEvents_;
    const solar::css::ComponentValues values = solar::css::ParseComponentValues(style.content.str());
    for (const solar::css::ComponentValue& v : values) {
      if (v.IsWhitespace()) continue;
      if (v.IsToken(solar::css::Token::Type::String)) { out += v.token.value; continue; }
      if (v.IsIdent()) {
        const std::string n = v.token.value;
        const std::vector<std::string> pairs = QuotePairs(style);
        const auto quote = [&](bool open) {
          if (pairs.empty()) return;
          const size_t level = static_cast<size_t>(std::max(0, open ? quoteDepth_ : quoteDepth_ - 1));
          const size_t index = std::min(level, pairs.size() / 2 - 1);
          out += pairs[index * 2 + (open ? 0 : 1)];
        };
        if (n == "open-quote") { quote(true); ++quoteDepth_; }
        else if (n == "close-quote") { if (quoteDepth_ > 0) { quote(false); --quoteDepth_; } }
        else if (n == "no-open-quote") ++quoteDepth_;
        else if (n == "no-close-quote") { if (quoteDepth_ > 0) --quoteDepth_; }
        continue;
      }
      if (v.kind == solar::css::ComponentValue::Kind::Function) {
        std::string name = v.name;
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::vector<solar::css::ComponentValues> args(1);
        for (const auto& c : v.children) {
          if (c.IsToken(solar::css::Token::Type::Comma)) args.emplace_back();
          else if (!c.IsWhitespace()) args.back().push_back(c);
        }
        const auto word = [&](size_t i) -> std::string {
          if (i >= args.size() || args[i].empty()) return "";
          return args[i][0].token.value;
        };
        if (name == "counter" || name == "counters") {
          const std::string counter = word(0);
          const std::string style2 = word(name == "counter" ? 1 : 2);
          const std::string separator = name == "counters" ? word(1) : "";
          const auto& stack = counters_[counter];
          if (name == "counter") out += FormatCounter(stack.empty() ? 0 : stack.back(), style2.empty() ? "decimal" : style2);
          else {
            if (stack.empty()) out += FormatCounter(0, style2.empty() ? "decimal" : style2);
            for (size_t i = 0; i < stack.size(); ++i) out += (i ? separator : "") + FormatCounter(stack[i], style2.empty() ? "decimal" : style2);
          }
        } else if (name == "attr") {
          if (element) if (const dom::Attr* a = element->FindAttribute(word(0))) out += a->Value();
        }
      }
    }
    return true;
  }

  static std::vector<std::string> QuotePairs(const BoxStyle& style) {
    std::vector<std::string> pairs;
    if (style.quotes == "none") return pairs;
    if (style.quotes != "auto" && !style.quotes.empty()) {
      for (const solar::css::ComponentValue& v : solar::css::ParseComponentValues(style.quotes.str())) if (v.IsToken(solar::css::Token::Type::String)) pairs.push_back(v.token.value);
      if (pairs.size() >= 2) return pairs;
    }
    return {"\xE2\x80\x9C", "\xE2\x80\x9D", "\xE2\x80\x98", "\xE2\x80\x99"};
  }

  // (The registry of boxes is made from the final tree.)
  void Register(Box*) {}
  // (But for what a restyle in place takes out of a box taken over, or puts in one: the walk that makes the registry does not go into those.)
  void Forget(const Box& box) {
    if (box.node) {
      const auto found = lc_.tree.boxesOf.find(box.node);
      if (found != lc_.tree.boxesOf.end()) {
        std::erase(found->second, const_cast<Box*>(&box));
        if (found->second.empty()) lc_.tree.boxesOf.erase(found);
      }
    }
    for (const auto& c : box.children) if (c) Forget(*c);
  }
  void Remember(Box& box) {
    box.reusedIn = static_cast<uint32_t>(serial_);
    if (box.node && box.parent) lc_.tree.boxesOf[box.node].push_back(&box);
    for (auto& c : box.children) if (c) Remember(*c);
  }

  bool Reused(const Box& box) const { return box.reusedIn == static_cast<uint32_t>(serial_); }

  // The box of an element from the tree before, taken out of it, when it is good as it was: its style and everything in it unchanged.
  std::unique_ptr<Box> TakeOld(const Box& parent, dom::Element* element) {
    Box* old = FindOld(parent, element);
    return old ? TakeBox(old) : nullptr;
  }

  // The box of the tree before that may be taken over for the element (what is under it is of the same nodes as then).
  // (Why a box of the tree before is not taken: SOLAR_RESTYLE_DEBUG says.)
  static Box* Lost(int why, const dom::Element* element) {
    static const bool debug = std::getenv("SOLAR_RESTYLE_DEBUG") != nullptr;
    if (debug) std::fprintf(stderr, "no box before %d <%s>\n", why, element->localName.c_str());
    return nullptr;
  }

  // (For a restyle, what is asked is that the nodes are what they were: their styles being others is what it is for, and working them out counts as a change of them.)
  Box* FindOld(const Box& parent, dom::Element* element, bool restyle = false) {
    if (!canReuse_ || (!restyle && element->subtreeBuilt != element->VersionsInView().subtree)) return Lost(1, element);
    if (element->IsHtml("html") || element->IsHtml("body")) return nullptr;  // (the viewport takes its overflow from them)
    switch (parent.style->display) {
      case Display::Ruby: case Display::RubyBase: case Display::RubyText: case Display::RubyBaseContainer: case Display::RubyTextContainer: return nullptr;
      default: break;
    }
    const auto found = lc_.tree.boxesOf.find(element);
    if (found == lc_.tree.boxesOf.end() || found->second.size() != 1) return Lost(found == lc_.tree.boxesOf.end() ? 2 : 3, element);
    Box* old = found->second[0];
    if (restyle && old->selectorBuilt != element->VersionsInView().selectorSubtree) return Lost(8, element);
    if (old->volatileSubtree || old->node != element || !old->parent || old->kind == Box::Kind::LineBreak) return Lost(old->volatileSubtree ? 4 : !old->parent ? 5 : 6, element);
    // (A box taken out of the flow is taken over only where it is placed from what it is placed by alone: not with anchors, nor where PlacedFromInputsAlone says no.)
    if (old->style->IsOutOfFlow() && (NeedsAnchors(*old->style) || !PlacedFromInputsAlone(*old))) return nullptr;
    // A box that block-in-inline splitting took out of the box of its parent is not taken over: where it stands is not where the elements put it.
    {
      const Box* holder = old->parent;
      while (holder && holder->anonymous && holder->parent) holder = holder->parent;
      // (What it stood under is asked of the box it is made under now: that of its parent, or, in a shadow tree, of the host, and of what it is assigned to and what
      // has no box of its own is under — every element of a page of components was made again, at every change, for standing under its host and not its parent.)
      // (Only among boxes of the flow: a table, a ruby, and what is in them, are put in boxes of their own by what is around them, and where the element's box was put
      // is not where it stands.)
      static const bool byParent = std::getenv("SOLAR_HOLDER_BY_PARENT") != nullptr;
      const auto flowOuter = [](Display d) { return d == Display::Block || d == Display::Inline || d == Display::InlineBlock || d == Display::ListItem || d == Display::FlowRoot || d == Display::InlineFlowRoot; };
      const auto flowItem = [&](Display d) { return flowOuter(d) || d == Display::Flex || d == Display::InlineFlex || d == Display::Grid || d == Display::InlineGrid; };
      const bool inFlow = parent.style && flowOuter(parent.style->display) && old->style && flowItem(old->style->display);
      const dom::Node* expected = !byParent && inFlow && parent.node && !parent.anonymous ? parent.node : dom::ParentOf(element);
      if (!holder || holder->node != expected) return Lost(7, element);
      // Nor one made among the children of another kind of box: a flex or grid container makes its children blocks (and so a box of its own formatting context), a table
      // and a ruby put theirs in boxes of their own; the box taken over would stay what its parent before made it (an inline-flex box that was an item, put in a line now).
      if (ChildrenKind(*holder) != ChildrenKind(parent)) return Lost(9, element);
    }
    return old;
  }

  // What a box does to the boxes made among its children (see Normalize): 1 a flex or grid container's items, 2 a table's, 3 a ruby's, 0 nothing.
  static int ChildrenKind(const Box& box) {
    if (box.kind != Box::Kind::Block || box.replaced || !box.style) return 0;
    switch (box.style->display) {
      case Display::Flex: case Display::InlineFlex: case Display::Grid: case Display::InlineGrid: return 1;
      case Display::Table: case Display::InlineTable: return 2;
      case Display::Ruby: return 3;
      default: return 0;
    }
  }

  std::unique_ptr<Box>* SlotOf(Box* old) {
    auto slot = slots_.find(old);
    if (slot == slots_.end()) {
      for (auto& c : old->parent->children) slots_[c.get()] = &c;
      slot = slots_.find(old);
    }
    return slot == slots_.end() || !*slot->second ? nullptr : slot->second;
  }

  std::unique_ptr<Box> TakeBox(Box* old) {
    std::unique_ptr<Box>* slot = SlotOf(old);
    if (!slot) return nullptr;
    // (Where it was among the children of its parent: see Grafting::KeepAbove.)
    if (old->parent && !old->parent->children.empty()) takenFrom_[old] = {old->parent, static_cast<uint32_t>(slot - old->parent->children.data())};
    std::unique_ptr<Box> taken = std::move(*slot);
    taken->reusedIn = static_cast<uint32_t>(serial_);
    return taken;
  }

  // ---- Restyling the boxes of the tree before where they are ----
  //
  // An element whose style is another one only in what is drawn (a theme's colors) has the boxes it had: they are given the new styles where they are, and
  // the boxes under it are neither made again nor compared with ones made again (Grafting). That is only so when every element under it is as it was in all
  // but those (and its style was made from the same: no attribute, animation or place in the tree changed), and every box under it has a style that is known
  // to be made from its element's or its parent box's. Anything else, and nothing is changed: the boxes are made as ever.
  struct RestylePlan {
    std::vector<std::pair<Box*, std::shared_ptr<const BoxStyle>>> styles;
    std::vector<RestyleSaved> saved;
    std::unordered_map<const dom::Element*, std::pair<std::shared_ptr<const BoxStyle>, std::shared_ptr<const BoxStyle>>> elements;  // the style before and now
    std::vector<std::pair<const BoxStyle*, std::shared_ptr<const BoxStyle>>> chain;  // the styles before of the boxes and elements above, with what they are now
    std::vector<dom::Element*> boxed;  // the elements of the boxes restyled
    std::vector<dom::Element*> fromPlanned;  // those of them a restyle above that was not made worked out
    std::vector<Box*> relaid;  // the boxes whose style is another for layout: they, and the boxes above them, are laid out again
    std::vector<Box*> removed;  // the boxes of elements that have none now (display: none), taken out of their parents
    struct Inserted {
      Box* parent;
      dom::Element* element;
      std::unique_ptr<Box> box;
    };
    std::vector<Inserted> inserted;  // the boxes made for elements that had none, to be put among their parents' children
    std::vector<Box*> shownAgain;  // of those, the boxes kept from before they had none (see HiddenStash): every box of them is told to the painter as another
    const dom::Element* countFor = nullptr;  // the element whose children with boxes are being counted, and where
    size_t* counted = nullptr;
    std::unordered_set<const Box*> samePseudo;  // the boxes of a ::before or ::after found to be what they would be made now: kept as they are
  };

  static bool SameInputs(const dom::Element::LayoutStamp& a, const dom::Element::LayoutStamp& b) {
    return a.parent == b.parent && a.environment == b.environment && a.author == b.author && a.attr == b.attr && a.anim == b.anim && a.children == b.children &&
           a.parentChildren == b.parentChildren && a.parentChildAttr == b.parentChildAttr;
  }

  bool LayoutSameStyle(const BoxStyle& a, const BoxStyle& b) {
    if (&a == &b) return true;
    const auto key = std::make_pair(&a, &b);
    const auto found = sameStyles_.find(key);
    if (found != sameStyles_.end()) return found->second;
    // (As Grafting asks: only the colors, read as the box is drawn, may differ.)
    BoxStyle other = b;
    other.color = a.color;
    other.backgroundColor = a.backgroundColor;
    bool same = !FirstDifference(a, other) && !a.physicalStyle == !b.physicalStyle;
    if (same && a.physicalStyle) same = LayoutSameStyle(*a.physicalStyle, *b.physicalStyle);
    sameStyles_[key] = same;
    return same;
  }

  // Whether a box made with `b` is one made with `a` but for its sizes, its place and how its text is set: the same kind of box, with the same boxes under it, which
  // layout makes again (see RestyleInPlace). Only what is in this list may differ.
  bool BoxesSameStyle(const BoxStyle& a, const BoxStyle& b) {
    if (&a == &b) return true;
    static const bool off = std::getenv("SOLAR_NO_LAYOUT_RESTYLE") != nullptr;
    if (off) return false;
    const auto key = std::make_pair(&a, &b);
    const auto found = boxesSame_.find(key);
    if (found != boxesSame_.end()) return found->second;
    BoxStyle other = b;
    other.color = a.color;
    other.backgroundColor = a.backgroundColor;
    other.width = a.width, other.height = a.height, other.minWidth = a.minWidth, other.minHeight = a.minHeight, other.maxWidth = a.maxWidth, other.maxHeight = a.maxHeight;
    for (int i = 0; i < 4; ++i) {
      other.margin[i] = a.margin[i], other.padding[i] = a.padding[i], other.inset[i] = a.inset[i];
      other.border[i] = a.border[i], other.borderWidthRaw[i] = a.borderWidthRaw[i];
    }
    other.fontSize = a.fontSize, other.lineHeight = a.lineHeight, other.lineHeightNumber = a.lineHeightNumber;
    other.letterSpacing = a.letterSpacing, other.wordSpacing = a.wordSpacing, other.textIndent = a.textIndent;
    other.flexGrow = a.flexGrow, other.flexShrink = a.flexShrink, other.flexBasis = a.flexBasis, other.flexBasisContent = a.flexBasisContent;
    other.rowGap = a.rowGap, other.columnGap = a.columnGap;
    bool same = !FirstDifference(a, other) && !a.physicalStyle == !b.physicalStyle;
    if (same && a.physicalStyle) same = BoxesSameStyle(*a.physicalStyle, *b.physicalStyle);
    boxesSame_[key] = same;
    return same;
  }

  // The style a box of the tree before is to have, from the one of its element (or a copy the builder made of it, or a copy of that).
  std::shared_ptr<const BoxStyle> Rederived(const BoxStyle* boxBefore, const std::shared_ptr<const BoxStyle>& before, const std::shared_ptr<const BoxStyle>& now) {
    if (boxBefore == before.get()) return now;
    // (What each copy was made from, and how: made once for the build from the copies kept.)
    if (!madeFromBuilt_) {
      madeFromBuilt_ = true;
      for (const auto& [key, entry] : derived_) madeFrom_.emplace(entry.second.get(), std::make_pair(key.first, key.second));
    }
    const auto found = madeFrom_.find(boxBefore);
    if (found == madeFrom_.end()) return nullptr;
    const auto [source, kind] = found->second;
    if (source == before.get()) return DerivedOfKind(now, kind);
    // (A copy of a copy: a positioned flex item.)
    const auto inner = madeFrom_.find(source);
    if (inner == madeFrom_.end() || inner->second.first != before.get()) return nullptr;
    return DerivedOfKind(DerivedOfKind(now, inner->second.second), kind);
  }

  // The style an element under the one restyled has now, and had (its state is put back should the restyle not be made).
  bool RestyleElement(RestylePlan& plan, dom::Element* element, std::shared_ptr<const BoxStyle>& before, std::shared_ptr<const BoxStyle>& now) {
    const auto known = plan.elements.find(element);
    if (known != plan.elements.end()) {
      before = known->second.first;
      now = known->second.second;
      return true;
    }
    if (element->ShadowRootInView() || dom::IsSlot(element) || dom::AssignedSlotOf(element) || !element->layoutStyle) return false;
    // (One a restyle above that was not made worked out: its style before is what that found, and it stays to be given to the build should this one not be made either.)
    if (const auto found = planned_.find(element); found != planned_.end()) {
      if (found->second.attrChanged || !SameInputs(found->second.stamp, element->layoutStamp)) return false;
      before = std::static_pointer_cast<const BoxStyle>(found->second.style);
      now = std::static_pointer_cast<const BoxStyle>(element->layoutStyle);
      plan.elements.emplace(element, std::make_pair(before, now));
      plan.fromPlanned.push_back(element);
      if (plan.countFor && dom::ParentOf(element) == plan.countFor) ++*plan.counted;
      return true;
    }
    plan.saved.push_back({element, element->layoutStyle, element->layoutStamp, element->layoutToken, element->layoutLang});
    before = std::static_pointer_cast<const BoxStyle>(element->layoutStyle);
    bool recomputed = false, attrChanged = false, styleChanged = false, structureChanged = true, made = false;
    now = StyleFor(element, recomputed, &attrChanged, &styleChanged, &structureChanged, &made);
    RestyleSaved& saved = plan.saved.back();
    saved.made = made;
    saved.attrChanged = attrChanged;
    saved.styleChanged = styleChanged;
    saved.structureChanged = structureChanged;
    if (attrChanged || !SameInputs(saved.stamp, element->layoutStamp)) return false;
    plan.elements.emplace(element, std::make_pair(before, now));
    if (plan.countFor && dom::ParentOf(element) == plan.countFor) ++*plan.counted;
    return true;
  }

  // What may be made of an element now and was then: no box of its own that it did not have, nor generated content, a marker or a ruby.
  bool RestyleKeepsBoxes(const BoxStyle& before, const BoxStyle& now, dom::Element* element) {
    if (now.display == Display::None || now.display == Display::Contents || now.display == Display::ListItem || now.contentVisibilityAuto) return false;
    switch (now.display) {
      case Display::Ruby: case Display::RubyBase: case Display::RubyText: case Display::RubyBaseContainer: case Display::RubyTextContainer: return false;
      default: break;
    }
    if (!LayoutSameStyle(now, before) && !BoxesSameStyle(now, before)) return false;
    return !solar::css::HasBeforeOrAfterStyle(element) || pseudoChecked_;
  }

  // Whether the boxes of the ::before and the ::after of the element, children of `box`, are what they would be made now (see BuildGenerated): the same style and
  // the same text, or none where none would be made. Their boxes are then kept as they are (RestylePlan::samePseudo). Not for a content with counters or quotes, nor a
  // style with counters, which are of where the box is in the document.
  bool GeneratedSame(RestylePlan& plan, const Box& box, dom::Element* element) {
    static const bool off = std::getenv("SOLAR_NO_PSEUDO_RESTYLE") != nullptr;
    if (off || box.kind != Box::Kind::Block) return false;
    for (const char* pseudo : {"before", "after"}) {
      const bool before = pseudo[0] == 'b';
      const Box* had = nullptr;
      for (const auto& child : box.children) {
        if (child && child->pseudo == pseudo) {
          if (had) return false;
          had = child.get();
        }
      }
      if (had && (had->children.size() > 1 || (!had->children.empty() && had->children[0]->kind != Box::Kind::Text))) return false;
      if (had && (before ? box.children.front().get() : box.children.back().get()) != had) return false;
      std::shared_ptr<const BoxStyle> style;
      std::string text;
      bool made = solar::css::HasPseudoStyle(element, pseudo);
      if (made) {
        style = SharedBoxStyle(element, pseudo);
        made = style->display != Display::None;
      }
      if (made) {
        const auto none = [](const ThinString& t) { return t.empty() || t == "none"; };
        if (style->content.find("counter") != std::string::npos || style->content.find("quote") != std::string::npos || !none(style->counterReset) ||
            !none(style->counterIncrement) || !none(style->counterSet) || style->display == Display::ListItem)
          return false;
        if ((style->IsOutOfFlow() || style->IsFloating()) && (style->display == Display::Inline || style->display == Display::InlineBlock)) return false;
        made = ContentText(*style, element, text);
      }
      if (!made) {
        if (had) return false;
        continue;
      }
      if (!had) return false;
      static const bool keepContent = std::getenv("SOLAR_KEEP_PSEUDO_CONTENT") != nullptr;
      if (!keepContent && style->content != "\"\"") {
        auto plain = std::make_shared<BoxStyle>(*style);
        plain->content = "\"\"";
        style = Interned(std::move(plain));
      }
      if (style.get() != had->style.get() && !SameBoxStyle(*style, *had->style)) return false;
      if (style->display == Display::Inline ? had->kind != Box::Kind::Inline : had->kind != Box::Kind::Block) return false;
      if (text.empty() ? !had->children.empty() : (had->children.empty() || had->children[0]->text != text)) return false;
      plan.samePseudo.insert(had);
    }
    return true;
  }
  bool pseudoChecked_ = false;
  // Whether what changed of the element's attributes between the two counts is known and is only what layout reads through the style (the class, the style attribute,
  // data-* and aria-*): nothing layout reads of them itself.
  static bool OnlyStyledAttributes(const dom::Element* element, uint32_t from, uint32_t to) {
    if (to < from || to - from > 12) return false;
    uint32_t found = 0;
    for (const dom::Element::AttrChange& change : element->AttrLog()) {
      if (change.version <= from || change.version > to) continue;
      ++found;
      const std::string_view name = change.name;
      if (!(name == "class" || name == "style" || name == "title" || name == "role" || name.starts_with("data-") || name.starts_with("aria-"))) return false;
    }
    return found == to - from;
  }
  std::unordered_map<const Box*, std::pair<const Box*, uint32_t>> takenFrom_;
  std::unordered_set<const Box*> takenToLayOut_;
  std::unordered_set<const dom::Node*> attrTouched_;
 public:
  const std::unordered_set<const dom::Node*>& AttrTouched() const { return attrTouched_; }
 private:

  // Whether a box of a block or flex container may be taken out of it, or one put in it, with the boxes around it as they are: every child of the container is a box
  // of an element in the flow, not one that wraps text or inline boxes (which would be joined, or split, by a box taken out or put among them).
  static bool BlockChildrenOnly(const Box& container) {
    if (container.kind != Box::Kind::Block || container.anonymous || container.replaced || container.formControl || !container.pseudo.empty()) return false;
    switch (container.style->display) {
      case Display::Block: case Display::FlowRoot: case Display::Flex: case Display::InlineBlock: case Display::InlineFlex: break;
      default: return false;
    }
    if (container.style->IsMulticol()) return false;
    for (const auto& child : container.children) {
      if (!child || child->anonymous || child->inlineLevel || child->kind != Box::Kind::Block || !child->pseudo.empty() || child->outsideMarker || !child->element()) return false;
    }
    return true;
  }
  static bool PlainBlock(const Box& box) {
    return box.kind == Box::Kind::Block && !box.anonymous && !box.inlineLevel && box.pseudo.empty() && !box.outsideMarker && box.style && !box.style->IsOutOfFlow() &&
           !box.style->IsFloating() && box.element();
  }
  // (A box made for the restyle has no list item, generated content or counter in it: those are of where the box is in the document, which a box made apart does not know.)
  static bool MadeApart(const Box& box) {
    if (!box.pseudo.empty() || box.outsideMarker || box.R().listValue != 0 || !box.R().firstLineEdits.empty() || box.R().firstLineStyle) return false;
    const auto none = [](const ThinString& counters) { return counters.empty() || counters == "none"; };
    if (box.style && (box.style->display == Display::ListItem || !none(box.style->counterReset) || !none(box.style->counterIncrement) || !none(box.style->counterSet))) return false;
    for (const auto& child : box.children) if (child && !MadeApart(*child)) return false;
    return true;
  }

  // The children of an element that have no box: they are to have none now either (display: none then and now), or, in a container of block boxes only, the box made
  // for one that has one now is put among the others.
  bool RestyleUnboxedChildren(RestylePlan& plan, dom::Element* element, Box* container) {
    static const bool noInsert = std::getenv("SOLAR_NO_RESTYLE_INSERT") != nullptr;
    for (dom::Node* child = dom::FirstChildOf(element); child; child = dom::NextSiblingOf(child)) {
      if (!child->IsElement()) continue;
      dom::Element* e = static_cast<dom::Element*>(child);
      if (lc_.tree.boxesOf.count(e)) continue;
      std::shared_ptr<const BoxStyle> before, now;
      if (!RestyleElement(plan, e, before, now) || !before || before->display != Display::None) return false;
      if (now->display == Display::None) continue;
      if (noInsert || !container || !BlockChildrenOnly(*container) || solar::css::g_firstLetterSeen || solar::css::g_firstLineSeen) {
        static const bool debug = std::getenv("SOLAR_RESTYLE_DEBUG") != nullptr;
        if (debug && container) std::fprintf(stderr, "restyle insert refused <%s>: container not of blocks only\n", e->localName.c_str());
        return false;
      }
      Box scratch;
      scratch.kind = Box::Kind::Block;
      scratch.style = container->style;
      scratch.node = container->node;
      BuildElement(scratch, e);
      // (As the build of the whole tree does: the items of a flex container are blockified, the inline content of a block wrapped.)
      Normalize(scratch);
      if (scratch.children.size() != 1 || !PlainBlock(*scratch.children[0]) || scratch.children[0]->node != e || !MadeApart(*scratch.children[0])) {
        static const bool debug = std::getenv("SOLAR_RESTYLE_DEBUG") != nullptr;
        if (debug) std::fprintf(stderr, "restyle insert refused <%s>: %zu children, plain %d, node %d, apart %d\n", e->localName.c_str(), scratch.children.size(),
                                scratch.children.empty() ? -1 : (int)PlainBlock(*scratch.children[0]), scratch.children.empty() ? -1 : (int)(scratch.children[0]->node == e),
                                scratch.children.empty() ? -1 : (int)MadeApart(*scratch.children[0]));
        return false;
      }
      std::unique_ptr<Box> made = std::move(scratch.children[0]);
      if (e->layoutHiddenKept && !HiddenOff()) {
        if (std::unique_ptr<Box> kept = HiddenTake(e)) {
          if (SameMade(*kept, *made)) {
            if (std::getenv("SOLAR_HIDDEN_DEBUG")) std::fprintf(stderr, "hidden boxes given back <%s> (restyle)\n", e->localName.c_str());
            TakeStyles(*kept, *made);
            lc_.tree.detached.push_back(std::move(made));
            made = std::move(kept);
            plan.shownAgain.push_back(made.get());
          } else {
            lc_.tree.detached.push_back(std::move(kept));
          }
        }
      }
      plan.inserted.push_back({container, e, std::move(made)});
    }
    return true;
  }

  bool Refused(int why, const Box& box) {
    static const bool debug = std::getenv("SOLAR_RESTYLE_DEBUG") != nullptr;
    static int shown = 0;
    if (debug && shown++ < 40) {
      const dom::Element* e = box.element();
      std::fprintf(stderr, "restyle refused %d at <%s> kind %d anon %d\n", why, e ? e->localName.c_str() : "-", static_cast<int>(box.kind), box.anonymous);
    }
    return false;
  }

  bool PlanRestyle(RestylePlan& plan, Box& box, const std::shared_ptr<const BoxStyle>& parentNow, dom::Element* rootElement) {
    // (The children of the element of this box that have boxes, counted as they are come to under it: when that is all its children, none is left without one.)
    struct Counting {
      RestylePlan& plan;
      const dom::Element* parent;
      size_t* counter;
      ~Counting() { plan.countFor = parent, plan.counted = counter; }
    } counting{plan, plan.countFor, plan.counted};
    if (!box.pseudo.empty() && plan.samePseudo.count(&box)) return true;  // (what it would be made now: see GeneratedSame)
    if (!box.pseudo.empty() || box.outsideMarker || box.formControl || box.volatileSubtree || !box.style) return Refused(1, box);
    const BoxRare& rare = box.R();
    if (rare.firstLineStyle || !rare.firstLineEdits.empty() || rare.anchoredStyle) return Refused(2, box);
    const size_t chainSize = plan.chain.size();
    std::shared_ptr<const BoxStyle> now;
    dom::Element* elementOfBox = nullptr;
    const auto fromChain = [&]() -> std::shared_ptr<const BoxStyle> {
      for (size_t i = plan.chain.size(); i-- > 0;) {
        if (plan.chain[i].first == box.style.get()) return plan.chain[i].second;
      }
      return nullptr;
    };
    if (box.kind == Box::Kind::Text) {
      now = fromChain();
    } else if (dom::Element* element = box.anonymous ? nullptr : box.element()) {
      std::shared_ptr<const BoxStyle> before, elementNow;
      if (element == rootElement) {
        before = plan.elements[element].first;
        elementNow = plan.elements[element].second;
      } else if (!RestyleElement(plan, element, before, elementNow)) {
        return Refused(3, box);
      }
      // (An element that has no box now: its box is taken out, where the boxes around it stay as they are.)
      static const bool noRemove = std::getenv("SOLAR_NO_RESTYLE_INSERT") != nullptr;
      if (!noRemove && before && elementNow->display == Display::None && before->display != Display::None && box.parent && PlainBlock(box) && BlockChildrenOnly(*box.parent)) {
        plan.removed.push_back(&box);
        return true;
      }
      pseudoChecked_ = before && solar::css::HasBeforeOrAfterStyle(element) && GeneratedSame(plan, box, element);
      const bool keeps = before && RestyleKeepsBoxes(*before, *elementNow, element);
      pseudoChecked_ = false;
      if (!keeps) return Refused(4, box);
      now = Rederived(box.style.get(), before, elementNow);
      if (now) plan.chain.push_back({before.get(), elementNow});
      plan.boxed.push_back(element);
      elementOfBox = element;
    } else if (box.anonymous && box.parent && box.parent->style) {
      now = fromChain();
      if (!now && parentNow && AnonymousStyle(box.parent->style, box.style->display).get() == box.style.get()) now = AnonymousStyle(parentNow, box.style->display);
    }
    if (!now) return Refused(5, box);
    if (now != box.style) {
      // (A text box's style is its element's: what layout makes of it is another where the font is.)
      if (!LayoutSameStyle(*box.style, *now)) {
        if (!BoxesSameStyle(*box.style, *now)) return Refused(9, box);
        plan.relaid.push_back(&box);
      }
      plan.styles.push_back({&box, now});
    }
    plan.chain.push_back({box.style.get(), now});
    size_t boxedChildren = 0;
    if (elementOfBox) plan.countFor = elementOfBox, plan.counted = &boxedChildren;
    for (auto& child : box.children) {
      if (child && !PlanRestyle(plan, *child, now, rootElement)) return Refused(6, box);
    }
    // (What is in a replaced element is not boxes: an svg is drawn from its nodes.)
    if (elementOfBox && !box.replaced) {
      size_t elementChildren = 0;
      for (dom::Node* child = dom::FirstChildOf(elementOfBox); child; child = dom::NextSiblingOf(child)) elementChildren += child->IsElement();
      if (elementChildren != boxedChildren && !RestyleUnboxedChildren(plan, elementOfBox, &box)) return Refused(7, box);
    }
    plan.chain.resize(chainSize);
    return true;
  }

  bool RestyleInPlace(Box& parent, dom::Element* element, const std::shared_ptr<const BoxStyle>& before, const dom::Element::LayoutStamp& stampBefore,
                      const std::shared_ptr<const BoxStyle>& now) {
    static const bool debug = std::getenv("SOLAR_RESTYLE_DEBUG") != nullptr;
    if (!restyleAllowed_ || !before || !SameInputs(stampBefore, element->layoutStamp)) {
      if (debug && restyleAllowed_ && before) {
        const auto& a = stampBefore; const auto& b = element->layoutStamp;
        std::fprintf(stderr, "restyle inputs <%s>: parent %d env %d author %d attr %d anim %d children %d pchildren %d pchildattr %d\n", element->localName.c_str(), a.parent != b.parent, a.environment != b.environment,
                     a.author != b.author, a.attr != b.attr, a.anim != b.anim, a.children != b.children, a.parentChildren != b.parentChildren, a.parentChildAttr != b.parentChildAttr);
      }
      return false;
    }
    Box* old = FindOld(parent, element, true);
    if (!old || !SlotOf(old)) {
      if (debug) std::fprintf(stderr, "restyle no old box <%s>: %d\n", element->localName.c_str(), old != nullptr);
      return false;
    }
    RestylePlan plan;
    plan.elements.emplace(element, std::make_pair(before, now));
    if (!PlanRestyle(plan, *old, nullptr, element)) {
      // (The styles worked out are kept: the boxes are made as ever, and StyleFor gives each what it found the first time, its style before with it.)
      for (RestyleSaved& saved : plan.saved) {
        if (saved.made) planned_.emplace(saved.element, std::move(saved));
      }
      return false;
    }
    // (A box given only other colors keeps what its features and its part of the overflow were: the theme of a page changed every box of it, and each was walked
    // again for both. SOLAR_RECOLOR_STRICT=1 forgets them all the same.)
    static const bool recolorStrict = std::getenv("SOLAR_RECOLOR_STRICT") != nullptr;
    for (auto& [box, style] : plan.styles) {
      const bool recolored = !recolorStrict && box->style && style && LayoutSameStyle(*box->style, *style);
      box->style = std::move(style);
      if (!recolored) box->ForgetFeatures();
      if (lc_.tree.paintFrom) {
        lc_.tree.paintTouched.push_back(box);
        if (!recolored) lc_.tree.geometryTouched.push_back(box);
      }
    }
    // (The boxes of the elements that have none now go, out of the registry too; those made for the elements that have one now are put where their elements are among the
    // children, and their parents are laid out again.)
    for (Box* box : plan.removed) {
      Box* container = box->parent;
      Forget(*box);
      for (auto it = container->children.begin(); it != container->children.end(); ++it) {
        if (it->get() != box) continue;
        dom::Element* hidden = box->element();
        if (!HiddenOff() && hidden && !(box->FeaturesBelow() & Box::kVertical)) {
          // (Kept for a while, and a copy of nothing: what the tree before held of it, which the painter may still read, stays good while it is kept. A box let go of
          // later is no longer in any tree.)
          HiddenKeep(hidden, std::move(*it));
        } else {
          lc_.tree.detached.push_back(std::move(*it));
        }
        container->children.erase(it);
        break;
      }
      plan.relaid.push_back(container);
      container->ForgetFeatures();
    }
    for (RestylePlan::Inserted& in : plan.inserted) {
      in.parent->ForgetFeatures();
      Box* container = in.parent;
      size_t at = 0;
      for (const dom::Node* n = dom::FirstChildOf(dom::ParentOf(in.element)); n && at < container->children.size(); n = dom::NextSiblingOf(n)) {
        if (n == in.element) break;
        if (container->children[at]->node == n) ++at;
      }
      in.box->parent = container;
      Box* added = in.box.get();
      container->children.insert(container->children.begin() + static_cast<std::ptrdiff_t>(at), std::move(in.box));
      Remember(*added);
      plan.relaid.push_back(container);
    }
    // (What the painter worked out of a box kept is of a tree before the one before: it is worked out again. Its parents are set as the boxes are put in.)
    for (Box* box : plan.shownAgain) {
      const auto walk = [&](auto&& self, Box& b) -> void {
        for (auto& c : b.children) {
          c->parent = &b;
          self(self, *c);
        }
        b.ForgetFeatures();
        if (lc_.tree.paintFrom) {
          lc_.tree.paintTouched.push_back(&b);
          lc_.tree.geometryTouched.push_back(&b);
        }
      };
      walk(walk, *box);
    }
    // (What layout kept of how it laid out a box restyled for layout, and of every box above it up to this one, is of no use now: the ways it was laid out, and how a box out of
    // the flow was placed, which was kept for a box under which nothing changed.)
    for (Box* box : plan.relaid) {
      for (Box* b = box; b; b = b->parent) {
        b->InvalidateMemos();
        b->memoDesc = -1;
        b->minContent = b->maxContent = -1;  // (and the sizes of its contents: see LayoutBlockLevelOnce)
        if (b->memoStore && b->memoStore->extra) b->memoStore->extra->placed.reset();
        if (b == old) break;
      }
    }
    if (!plan.relaid.empty() || !plan.removed.empty() || !plan.inserted.empty() || !plan.shownAgain.empty()) takenToLayOut_.insert(old);
    for (dom::Element* e : plan.fromPlanned) planned_.erase(e);
    // (Their styles were made again on the way, which counts as a change under those above them: the boxes are of what they are now.)
    for (dom::Element* e : plan.boxed) e->subtreeBuilt = e->VersionsInView().subtree;
    parent.AddChild(TakeBox(old));
    return true;
  }

  static bool IsInline(const Box& b) { return b.inlineLevel; }

  // The children layout sees: the flat tree's.
  static std::vector<dom::Node*> RenderedChildren(dom::Node* node) {
    std::vector<dom::Node*> out;
    if (node->IsElement()) {
      dom::Element* element = static_cast<dom::Element*>(node);
      if (element->ShadowRootInView()) {
        for (dom::Node* c = dom::FirstChildOf(element->ShadowRootInView()); c; c = dom::NextSiblingOf(c)) out.push_back(c);
        return out;
      }
      if (dom::IsSlot(element) && !element->AssignedNodesInView().empty()) return dom::FindFlattenedSlottables(element);
    }
    for (dom::Node* c = dom::FirstChildOf(node); c; c = dom::NextSiblingOf(c)) out.push_back(c);
    return out;
  }

  void BuildChildren(Box& parent, dom::Node* node, const std::shared_ptr<const BoxStyle>& textStyle) {
    PushFrame();
    struct Pop {
      Builder* b;
      ~Pop() { b->PopFrame(); }
    } pop{this};
    for (dom::Node* child : RenderedChildren(node)) {
      if (g_previewBudget > 0 && g_visited >= g_previewBudget) {
        lc_.tree.truncated = true;
        break;
      }
      if (child->IsElement()) {
        BuildElement(parent, static_cast<dom::Element*>(child));
      } else if (child->nodeType == dom::NodeType::Text || child->nodeType == dom::NodeType::CdataSection) {
        const std::string& data = static_cast<dom::CharacterData*>(child)->Data();
        if (data.empty()) continue;
        auto text = std::make_unique<Box>();
        text->kind = Box::Kind::Text;
        text->inlineLevel = true;
        text->node = child;
        text->style = textStyle;
        text->text = data;
        Register(parent.AddChild(std::move(text)));
      }
    }
  }

  // The language of an element, from the nearest lang attribute above it (the only thing in the style layout reads that is of the element and not of what it shares).
  static std::string LangOf(const dom::Element* element) {
    for (const dom::Node* n = element; n; n = dom::ParentOf(n)) {
      if (!n->IsElement()) continue;
      const dom::Element* e = static_cast<const dom::Element*>(n);
      const dom::Attr* a = e->FindAttribute("", "lang");
      if (!a) a = e->FindAttribute("http://www.w3.org/XML/1998/namespace", "lang");
      if (a) {
        std::string lang = a->Value();
        for (char& c : lang) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return lang;
      }
    }
    return "";
  }

  // The same, by the language of the parent found before (the elements are built from the top down): each element asked of every one above it twice.
  struct KeptLang {
    const dom::Node* node = nullptr;
    std::string lang;
  };
  std::array<KeptLang, 256> langs_;
  // (The slot of a node: its address mixed, as elements are a size class apart and the low bits of their addresses fell on an eighth of the slots, which the walk up
  // to the root took over from one another. SOLAR_LANG_SLOT_LOW=1 takes the low bits as they are.)
  static size_t LangSlot(const dom::Node* node) {
    static const bool low = std::getenv("SOLAR_LANG_SLOT_LOW") != nullptr;
    const uintptr_t at = reinterpret_cast<uintptr_t>(node) >> 4;
    return low ? (at & 255) : static_cast<size_t>((static_cast<uint64_t>(at) * 0x9E3779B97F4A7C15ull) >> 56);
  }
  const std::string& LangOfKept(const dom::Node* node) {
    static const std::string none;
    if (!node) return none;
    KeptLang& slot = langs_[LangSlot(node)];
    if (slot.node == node) return slot.lang;
    std::string lang;
    bool own = false;
    if (node->IsElement()) {
      const dom::Element* e = static_cast<const dom::Element*>(node);
      // (Both looked for in one pass over the attributes: lang first, then xml:lang.)
      const dom::Attr* a = nullptr;
      for (const dom::Attr* each : e->AttributesInView()) {
        if (each->localName.str() != "lang") continue;
        if (each->namespaceUri.str().empty()) {
          a = each;
          break;
        }
        if (!a && each->namespaceUri.str() == "http://www.w3.org/XML/1998/namespace") a = each;
      }
      if (a) {
        lang = a->Value();
        for (char& c : lang) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        own = true;
      }
    }
    if (!own) lang = LangOfKept(dom::ParentOf(node));
    KeptLang& again = langs_[LangSlot(node)];  // (the same slot: the ones above may have taken it)
    again.node = node;
    again.lang = std::move(lang);
    return again.lang;
  }

  // Elements that share their computed style share what is read of it, too: it is made once for them (and once for each language they are in).
  std::shared_ptr<const BoxStyle> SharedBoxStyle(dom::Element* element, const std::string& pseudo = "") {
    struct Kept {
      std::shared_ptr<void> token;
      std::shared_ptr<const BoxStyle> style;
    };
    struct KeyHash {
      size_t operator()(const std::pair<const void*, std::string>& k) const {
        return static_cast<size_t>(reinterpret_cast<uintptr_t>(k.first) * 0x9E3779B97F4A7C15ull) ^ (k.second.empty() ? 0 : std::hash<std::string>()(k.second));
      }
    };
    static std::unordered_map<std::pair<const void*, std::string>, Kept, KeyHash> kept;
    static uint64_t version = 0;
    const uint64_t now = (dom::DocumentVersion() * 1000003 + css::SheetsVersion()) * 1000003 + css::StyleVersion();
    if (version != now || kept.size() > 20000) {
      kept.clear();
      version = now;
    }
    css::PrepareStyle(lc_.ctx, element, pseudo);  // (the style is made, with all that goes with it, before its token is looked at)
    std::shared_ptr<void> token = css::SharedStyleToken(lc_.ctx, element, pseudo);
    static const bool debug = std::getenv("SOLAR_STYLE_DEBUG") != nullptr;
    static long unshared = 0, sharedHits = 0, read = 0;
    if (debug && (++unshared + sharedHits + read) % 5000 == 0) std::fprintf(stderr, "box styles: no token %ld, token and found %ld, token and read %ld\n", unshared, sharedHits, read);
    lastToken_ = token;
    // (The style of the element above, as it is read of it now: it is made from that and what is declared for this element.)
    const BoxStyle* above = nullptr;
    if (pseudo.empty() || css::DeltaPseudo(pseudo)) {
      if (dom::Element* up = pseudo.empty() ? css::StyleParentOf(element) : element) {
        if (up->layoutStyle) above = &static_cast<const BoxStyle*>(up->layoutStyle.get())->Physical();
      }
    }
    if (!token) return Interned(Logicalize(ReadStyle(lc_.ctx, element, pseudo, above)));
    --unshared;
    lastLang_ = LangOfKept(element);
    const auto key = std::make_pair(static_cast<const void*>(token.get()), lastLang_);
    const auto found = kept.find(key);
    if (found != kept.end()) {
      ++sharedHits;
      return found->second.style;
    }
    ++read;
    const auto readFrom = debug ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();  // (the clock is read only when it is looked at: it was a call for every style read)
    std::shared_ptr<const BoxStyle> style = Interned(Logicalize(ReadStyle(lc_.ctx, element, pseudo, above)));
    if (debug) {
      static double readMs = 0;
      static long reads = 0;
      readMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - readFrom).count();
      if (++reads % 2000 == 0) std::fprintf(stderr, "ReadStyle: %ld reads, %.0f ms\n", reads, readMs);
    }
    kept[key] = {token, style};
    return style;
  }

  // The style layout reads of an element: what was made of it before, while nothing it depends on has changed, and else worked out again.
  std::shared_ptr<const BoxStyle> StyleFor(dom::Element* element, bool& recomputed, bool* attrChanged = nullptr, bool* styleChanged = nullptr, bool* structureChanged = nullptr, bool* made = nullptr) {
    // (One that a restyle that was not made worked out already: what it found then is what is found now.)
    if (!planned_.empty()) {
      const auto found = planned_.find(element);
      if (found != planned_.end()) {
        recomputed = true;
        if (attrChanged) *attrChanged = found->second.attrChanged;
        if (styleChanged) *styleChanged = found->second.styleChanged;
        if (structureChanged) *structureChanged = found->second.structureChanged;
        planned_.erase(found);
        return std::static_pointer_cast<const BoxStyle>(element->layoutStyle);
      }
    }
    const dom::Node* parent = dom::ParentOf(element);
    const dom::Element* parentElement = parent && parent->IsElement() ? static_cast<const dom::Element*>(parent) : nullptr;
    dom::Element::LayoutStamp want;
    want.author = static_cast<uint32_t>(css::LayoutSheetsVersion());
    want.environment = environmentKey_;
    want.parent = parent;
    const dom::Element::Versions ev = element->VersionsInView();
    const dom::Element::Versions pv = parentElement ? parentElement->VersionsInView() : dom::Element::Versions();
    want.attr = ev.attr;
    want.anim = ev.anim;
    want.children = reuse_.structural ? ev.children : 0;
    want.parentChildren = reuse_.structural && parentElement ? pv.children : 0;
    want.parentChildAttr = reuse_.sibling && parentElement ? pv.childAttr : 0;
    if (reuse_.allowed) {
      uint64_t structEpoch = 0;
      want.epoch = static_cast<uint32_t>(css::StyleEpochsOf(element, structEpoch));
      want.structEpoch = static_cast<uint32_t>(structEpoch);
    }
    const dom::Element::LayoutStamp& have = element->layoutStamp;
    if (attrChanged) {
      // (What is read of the style of what is under the element is the language it is in: other attributes than lang change nothing of it.)
      bool language = have.parent != want.parent;
      if (!language && have.attr != want.attr) {
        language = true;
        if (want.attr > have.attr && want.attr - have.attr <= 12) {
          uint32_t found = 0;
          bool lang = false;
          for (const dom::Element::AttrChange& change : element->AttrLog()) {
            if (change.version <= have.attr || change.version > want.attr) continue;
            ++found;
            if (change.name == "lang" || change.name == "\x01lang" || change.name == "xml:lang") lang = true;
          }
          language = lang || found != want.attr - have.attr;
        }
      }
      *attrChanged = language;
    }
    if (reuse_.allowed && !langBelow_ && element->layoutStyle && have.author == want.author && have.environment == want.environment && have.parent == want.parent &&
        have.attr == want.attr && have.anim == want.anim && have.children == want.children && have.parentChildren == want.parentChildren && have.parentChildAttr == want.parentChildAttr && have.epoch == want.epoch) {
      // (What is read of the style is as it was; the box of it is made again when an element above was (see dirtyBelow_).)
      recomputed = dirtyBelow_;
      return std::static_pointer_cast<const BoxStyle>(element->layoutStyle);
    }
    static const bool stampDebug = std::getenv("SOLAR_STAMP_DEBUG") != nullptr;
    if (stampDebug && !dirtyBelow_ && !langBelow_) {
      const int r = !reuse_.allowed ? 0 : !element->layoutStyle ? 2 : have.author != want.author ? 3 : have.environment != want.environment ? 4 : have.parent != want.parent ? 5 : have.attr != want.attr ? 6 : have.anim != want.anim ? 7 : (have.children != want.children || have.parentChildren != want.parentChildren || have.parentChildAttr != want.parentChildAttr) ? 8 : have.epoch != want.epoch ? 9 : 10;
      static const char* names[] = {"notallowed","langBelow","nostyle","author","env","parent","attr","anim","children","epoch","other"};
      static int shown = 0;
      if (shown++ < 60) std::fprintf(stderr, "restyle root-cause <%s%s%s> reason %s\n", element->localName.c_str(), element->FindAttribute("id") ? "#" : "", element->FindAttribute("id") ? element->FindAttribute("id")->Value().c_str() : "", names[r]);
    }
    std::shared_ptr<const BoxStyle> style = SharedBoxStyle(element);
    // (Made from what it was made from before: it is that style, and what is under the element has nothing new from it.)
    static const bool noSameToken = std::getenv("SOLAR_NO_SAME_TOKEN") != nullptr;
    if (!noSameToken && element->layoutStyle && lastToken_ && element->layoutToken.get() == lastToken_.get() && element->layoutLang == lastLang_) style = std::static_pointer_cast<const BoxStyle>(element->layoutStyle);
    element->layoutToken = lastToken_;
    element->layoutLang = lastLang_;
    // (What is under the element is made again for a style that is another one than it was; for its own children changing, the boxes of what is under them are as they were.)
    if (styleChanged) *styleChanged = element->layoutStyle != style;
    if (structureChanged) *structureChanged = !reuse_.allowed || have.structEpoch != want.structEpoch;
    if (made) *made = true;
    element->layoutStyle = style;
    element->layoutStamp = want;
    recomputed = true;
    return style;
  }

  void BuildGenerated(Box& parent, dom::Element* element, const char* pseudo) {
    // Without a rule for it there is nothing generated: the style of it is not worth working out.
    if (!solar::css::HasPseudoStyle(element, pseudo)) return;
    std::shared_ptr<const BoxStyle> style = SharedBoxStyle(element, pseudo);
    if (style->display == Display::None) return;
    // Floating and positioning blockify a generated box as they do any (https://www.w3.org/TR/CSS22/visuren.html#dis-pos-flo).
    if ((style->IsOutOfFlow() || style->IsFloating()) && (style->display == Display::Inline || style->display == Display::InlineBlock)) {
      style = Derived(style, kGeneratedOutOfFlow, [](BoxStyle& changed) { changed.display = Display::Block; });
    }
    // Counters change for the pseudo-element as for any.
    ApplyCounters(*style, style->display == Display::ListItem, nullptr);
    std::string text;
    if (!ContentText(*style, element, text)) return;
    // (What the content said is in the text made of it, which is all that reads it: the box keeps a style that says the same of everything else and nothing of the
    // content, one for all such boxes. The line numbers of a code view, `::before { content: attr(data-line-number) }`, were a style of 1.4 KB for each line, and
    // another for the text in it: 14 MB for 5000 lines.)
    static const bool keepContent = std::getenv("SOLAR_KEEP_PSEUDO_CONTENT") != nullptr;
    if (!keepContent && style->content != "\"\"") {
      auto plain = std::make_shared<BoxStyle>(*style);
      plain->content = "\"\"";
      style = Interned(std::move(plain));
    }
    auto box = std::make_unique<Box>();
    box->kind = style->display == Display::Inline ? Box::Kind::Inline : Box::Kind::Block;
    box->inlineLevel = style->display == Display::Inline || style->display == Display::InlineBlock;
    box->node = nullptr;
    box->pseudo = pseudo;
    box->style = style;
    Box* raw = parent.AddChild(std::move(box));
    if (!text.empty()) {
      auto t = std::make_unique<Box>();
      t->kind = Box::Kind::Text;
      t->inlineLevel = true;
      t->style = AnonymousStyle(style, Display::Inline);
      t->text = text;
      raw->AddChild(std::move(t));
    }
  }

  void BuildElement(Box& parent, dom::Element* element) {
    if (g_previewBudget > 0 && g_visited >= g_previewBudget) {
      lc_.tree.truncated = true;
      return;
    }
    bool recomputed = false, attrChanged = false, styleChanged = false, structureChanged = true;
    std::shared_ptr<const BoxStyle> styleBefore = restyleAllowed_ ? std::static_pointer_cast<const BoxStyle>(element->layoutStyle) : nullptr;
    dom::Element::LayoutStamp stampBefore = element->layoutStamp;
    // (A restyle above that was not made worked out this one's style: what it was before is what that found.)
    if (!planned_.empty()) {
      const auto found = planned_.find(element);
      if (found != planned_.end()) {
        styleBefore = restyleAllowed_ ? std::static_pointer_cast<const BoxStyle>(found->second.style) : nullptr;
        stampBefore = found->second.stamp;
      }
    }
    std::shared_ptr<const BoxStyle> style = StyleFor(element, recomputed, &attrChanged, &styleChanged, &structureChanged);
    // (What layout reads of the attributes itself — a cell's span, a picture's sizes — is not in the style: a box whose element's attributes changed is not kept in
    // place of the one made (see Grafting::KeepAbove).)
    if (stampBefore.parent != element->layoutStamp.parent || (stampBefore.attr != element->layoutStamp.attr && !OnlyStyledAttributes(element, stampBefore.attr, element->layoutStamp.attr)))
      attrTouched_.insert(element);
    ++g_visited;
    if (recomputed) ++g_recomputed;
    if ((style->containIntrinsicWidthAuto || style->containIntrinsicHeightAuto) && element->nodeDocument) element->nodeDocument->containIntrinsicAutoSeen = true;
    // What an element's style is made again from, its children's is too (they inherit).
    struct Below {
      Builder* builder;
      bool saved, savedLang;
      ~Below() { builder->dirtyBelow_ = saved; builder->langBelow_ = savedLang; }
    } below{this, dirtyBelow_, langBelow_};
    // (The boxes under an element are made again when what they are made from changed, not for its padding or its size: they are laid out in what is asked of them.)
    dirtyBelow_ = dirtyBelow_ || (styleChanged && structureChanged);
    langBelow_ = langBelow_ || attrChanged;
    if (style->display == Display::None) {
      // (The box it had, kept for a while: see HiddenStash.)
      if (canReuse_ && !HiddenOff()) {
        const auto found = lc_.tree.boxesOf.find(element);
        if (found != lc_.tree.boxesOf.end() && found->second.size() == 1) {
          Box* old = found->second[0];
          if (old->node == element && old->parent && old->kind == Box::Kind::Block && !old->anonymous && !old->volatileSubtree && old->pseudo.empty() &&
              !old->style->IsOutOfFlow() && !(old->FeaturesBelow() & Box::kVertical)) {
            Forget(*old);
            if (std::unique_ptr<Box> taken = TakeBox(old)) HiddenKeep(element, std::move(taken));
          }
        }
      }
      return;
    }
    // Whether the box of the element depends on more than the DOM nodes under it: a shadow host and a slot are made of other trees, and what is in a shadow tree or
    // slotted is where it is by the flat tree. Their boxes are made again each time, and so are those above them (volatileSubtree).
    // A shadow host's count of what changed under it counts what changes in its shadow tree and what is assigned to its slots (see dom::NoteFlatTreeChange): its box is
    // taken over as any other's, and what is made again in it stops at it. A slot and what is assigned to one are still made again with the host they are in: what a
    // slot holds is not under it in the tree.
    static const bool noHostReuse = std::getenv("SOLAR_NO_SHADOW_REUSE") != nullptr;
    bool flat = false, host = false;
    if (reuse_.shadows) {
      flat = dom::IsSlot(element) || dom::AssignedSlotOf(element);
      host = !noHostReuse && element->ShadowRootInView();
      if (noHostReuse) {
        flat = flat || element->ShadowRootInView();
        if (!flat) {
          const dom::Node* top = element;
          while (dom::ParentOf(top)) top = dom::ParentOf(top);
          flat = !top->IsDocument();
        }
      }
    }
    // (A box taken out of the flow is placed by what is around it, by an anchor among it: it is made again each time, as what it is placed by may have changed.)
    if (!recomputed && !flat && style->display != Display::Contents && (!style->IsOutOfFlow() || !NeedsAnchors(*style))) {
      if (std::unique_ptr<Box> old = TakeOld(parent, element)) {
        ++g_reused;
        parent.AddChild(std::move(old));
        return;
      }
    }
    // (Not a shadow host: what a restyle in place asks of the nodes, that they are what they were, is of the tree under it, which has nothing of its shadow tree.)
    if (recomputed && !flat && !host && !langBelow_ && styleBefore && style->display != Display::Contents && !element->IsHtml("html") && !element->IsHtml("body") &&
        RestyleInPlace(parent, element, styleBefore, stampBefore, style)) {
      ++g_reused;
      ++g_restyled;
      return;
    }
    const uint64_t volatileBefore = volatileEvents_;
    if (flat) ++volatileEvents_;
    struct Seal {
      Builder* b;
      dom::Element* element;
      Box** box;
      uint64_t before, listBefore;
      bool sameDom;
      bool host;
      ~Seal() {
        if (host) b->volatileEvents_ = before;  // (what is made again with the host is made again with it only)
        if (!*box) return;
        (*box)->sameDom = sameDom;
        (*box)->volatileSubtree = b->volatileEvents_ != before || b->listEvents_ != listBefore;
        element->subtreeBuilt = element->VersionsInView().subtree;
        (*box)->selectorBuilt = element->VersionsInView().selectorSubtree;
      }
    };
    Box* sealed = nullptr;
    const bool sameDom = canReuse_ && !flat && element->subtreeBuilt == element->VersionsInView().subtree;
    Seal seal{this, element, &sealed, volatileBefore, listEvents_, sameDom, host};
    // A list numbers its own items (it resets the counter): what is numbered inside it is no reason for what is around it to be made again.
    struct ListScope {
      Builder* b;
      uint64_t before;
      bool on;
      ~ListScope() { if (on) b->listEvents_ = before; }
    } listScope{this, listEvents_, element->IsHtml() && (element->localName == "ol" || element->localName == "ul" || element->localName == "menu" || element->localName == "dir")};
    // Style containment keeps the counters of its subtree to itself.
    struct Scope {
      Builder* b;
      bool on;
      std::map<std::string, std::vector<int>> counters;
      int quotes;
      ~Scope() {
        if (!on) return;
        b->counters_ = std::move(counters);
        b->quoteDepth_ = quotes;
      }
    } scope{this, style->containStyle, style->containStyle ? counters_ : std::map<std::string, std::vector<int>>(), quoteDepth_};
    ApplyCounters(*style, style->display == Display::ListItem, element);
    const int listValue = counters_["list-item"].empty() ? 0 : counters_["list-item"].back();
    if (style->display == Display::Contents) {
      BuildGenerated(parent, element, "before");
      BuildChildren(parent, element, style);
      BuildGenerated(parent, element, "after");
      return;
    }
    if (style->contentVisibilityAuto) {
      if (element->nodeDocument) element->nodeDocument->contentVisibilityAutoSeen = true;
      if (!element->contentVisible) {
        auto skipped = std::make_shared<BoxStyle>(*style);
        skipped->containSizeInline = skipped->containSizeBlock = true;
        skipped->skipContents = true;
        style = skipped;
      }
    }
    auto box = std::make_unique<Box>();
    box->node = element;
    box->style = style;
    // Floating and positioning blockify what they apply to (https://www.w3.org/TR/CSS22/visuren.html#dis-pos-flo).
    if ((style->IsOutOfFlow() || style->IsFloating()) && !style->IsBlockLevel()) {
      box->style = Derived(style, kOutOfFlow, OutOfFlowDisplay);
    }
    // (Only a list item's marker reads it. The counter is in scope for whatever comes after an item, and all that a page had after its first list had a rare block of 264 bytes for it:
    // 23,000 boxes of a page like an encyclopedia's article, 6 MB.)
    static const bool everyBox = std::getenv("SOLAR_LIST_VALUE_EVERY_BOX") != nullptr;
    if (listValue != 0 && (everyBox || box->style->display == Display::ListItem)) box->W().listValue = listValue;
    const BoxStyle& s = *box->style;
    box->inlineLevel = !s.IsBlockLevel() && !s.IsOutOfFlow() && !s.IsFloating() &&
                       (s.display == Display::Inline || s.display == Display::InlineBlock || s.display == Display::InlineFlex || s.display == Display::InlineGrid ||
                        s.display == Display::InlineTable || s.display == Display::Ruby || s.display == Display::RubyText || s.display == Display::RubyBase);
    if (!s.IsBlockLevel() && !box->inlineLevel && !s.IsOutOfFlow() && !s.IsFloating()) {
      // table internals and the like: treated as blocks until tables are
      box->inlineLevel = false;
    }
    box->kind = (s.display == Display::Inline && !s.IsOutOfFlow() && !s.IsFloating()) ? Box::Kind::Inline : Box::Kind::Block;
    if (element->IsHtml("br")) {
      box->kind = Box::Kind::LineBreak;
      box->inlineLevel = true;
    }
    const bool isReplaced = ReplacedSize(element, *box);
    const bool control = !isReplaced && ControlSize(lc_, element, *box);
    // A form control is not a container of boxes: flex and grid are a block (or an inline-block) to it.
    if (control) {
      const Display d = box->style->display;
      if (d == Display::Flex || d == Display::Grid || d == Display::InlineFlex || d == Display::InlineGrid) {
        auto changed = std::make_shared<BoxStyle>(*box->style);
        changed->display = (d == Display::Flex || d == Display::Grid) ? Display::Block : Display::InlineBlock;
        changed->gridLanes = false;
        if (changed->physicalStyle) {
          auto physical = std::make_shared<BoxStyle>(*changed->physicalStyle);
          physical->display = changed->display;
          physical->gridLanes = false;
          changed->physicalStyle = physical;
        }
        box->style = changed;
        box->inlineLevel = changed->display == Display::InlineBlock && !box->style->IsOutOfFlow() && !box->style->IsFloating();
      }
    }
    // The table-internal displays do not apply to what is replaced or a control: it is inline.
    if (isReplaced || control) {
      const Display d = box->style->display;
      if (d == Display::TableRowGroup || d == Display::TableHeaderGroup || d == Display::TableFooterGroup || d == Display::TableRow || d == Display::TableCell ||
          d == Display::TableColumn || d == Display::TableColumnGroup || d == Display::TableCaption) {
        auto changed = std::make_shared<BoxStyle>(*box->style);
        changed->display = control ? Display::InlineBlock : Display::Inline;
        if (changed->physicalStyle) {
          auto physical = std::make_shared<BoxStyle>(*changed->physicalStyle);
          physical->display = changed->display;
          changed->physicalStyle = physical;
        }
        box->style = changed;
        box->inlineLevel = true;
        box->kind = Box::Kind::Block;
      }
    }
    if (isReplaced) {
      box->replaced = true;
      // A replaced inline is atomic: it is laid out as a block inside the line.
      if (box->kind == Box::Kind::Inline) box->kind = Box::Kind::Block;
      Box* raw = parent.AddChild(std::move(box));
      Register(raw);
      sealed = raw;
      // (What a replaced element shows is not in the document's nodes: what is above it is made again each time. Not for a picture of one source, nor an svg: the
      // box of a picture is made from its address and what the cache knows of that picture, and a picture that comes marks its element changed (the window does), as
      // a change of its attributes does; the box of an svg is made from its own attributes, and what is in it is drawn from the document when the page is drawn. A
      // page of comments, each with an avatar and the icons of its buttons, or of thumbnails, was otherwise made again whole each time anything was added to it.)
      if (!BoxFromOwnNodes(element)) ++volatileEvents_;
      return;
    }
    // A control is atomic in a line, and its options and the like are not boxes of their own.
    if (control && box->kind == Box::Kind::Inline) box->kind = Box::Kind::Block;
    Box* raw = parent.AddChild(std::move(box));
    Register(raw);
    sealed = raw;
    // (Nor what a form control shows: for one that is a box of a size of its own from its attributes and its contents in the document, a button, a field of text, a box to check, a change of what it
    // holds is a change in the document that is counted; one made of parts of its own, a date, a list, a file, is made again with everything above it, as it always was.)
    if (control) {
      std::string type;
      if (element->IsHtml("input")) {
        if (const dom::Attr* a = element->FindAttribute("type")) type = a->Value();
        for (char& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      static const char* const plain[] = {"", "text", "search", "password", "email", "url", "tel", "checkbox", "radio", "submit", "reset", "button", "hidden"};
      bool simple = element->IsHtml("button") || element->IsHtml("textarea");
      if (element->IsHtml("input")) for (const char* t : plain) if (type == t) simple = true;
      if (!simple || std::getenv("SOLAR_CONTROL_VOLATILE")) ++volatileEvents_;
    }
    if (raw->kind == Box::Kind::LineBreak) return;
    if (control && !element->IsHtml("textarea")) return;
    BuildGenerated(*raw, element, "before");
    BuildChildren(*raw, element, raw->style);
    BuildGenerated(*raw, element, "after");
  }

  // ---- Anonymous boxes ----

  static bool ContainsBlock(const Box& inlineBox) {
    for (const auto& c : inlineBox.children) {
      if (!c->inlineLevel && !c->IsOutOfFlow()) return true;
      if (c->kind == Box::Kind::Inline && ContainsBlock(*c)) return true;
    }
    return false;
  }

  struct Segment {
    bool block;
    std::unique_ptr<Box> box;
  };

  std::unique_ptr<Box> CloneShallow(const Box& b) {
    auto c = std::make_unique<Box>();
    c->kind = b.kind;
    c->anonymous = b.anonymous;
    c->inlineLevel = b.inlineLevel;
    c->node = b.node;
    c->style = b.style;
    c->pseudo = b.pseudo;
    c->volatileSubtree = true;  // (a piece of an inline box with a block in it: the boxes of the block are not in it)
    return c;
  }

  // An inline box with a block in it, as the parts before, the blocks, and the parts after.
  std::vector<Segment> Split(std::unique_ptr<Box> inlineBox) {
    std::vector<Segment> result;
    std::unique_ptr<Box> current = CloneShallow(*inlineBox);
    bool hasContent = false;
    const auto flush = [&] {
      if (hasContent) result.push_back({false, std::move(current)});
      current = CloneShallow(*inlineBox);
      hasContent = false;
    };
    for (auto& child : inlineBox->children) {
      if (!child->inlineLevel && !child->IsOutOfFlow()) {
        flush();
        child->parent = nullptr;
        result.push_back({true, std::move(child)});
      } else if (child->kind == Box::Kind::Inline && ContainsBlock(*child)) {
        std::vector<Segment> inner = Split(std::move(child));
        for (Segment& segment : inner) {
          if (segment.block) {
            flush();
            result.push_back(std::move(segment));
          } else {
            current->AddChild(std::move(segment.box));
            hasContent = true;
          }
        }
      } else {
        current->AddChild(std::move(child));
        hasContent = true;
      }
    }
    flush();
    inlineBox->children.clear();
    return result;
  }

  static Display Blockified(Display d) {
    switch (d) {
      case Display::Inline: case Display::InlineBlock: return Display::Block;
      case Display::InlineFlex: return Display::Flex;
      case Display::InlineGrid: return Display::Grid;
      case Display::InlineTable: return Display::Table;
      default: return d;
    }
  }

  // The children of a flex or grid container are its items: each element, and each run of text as an anonymous one.
  // The base and the annotations of a ruby, in the order of its columns: a base, then what is over it and under it.
  void NormalizeRuby(Box& ruby) {
    ThinVector<std::unique_ptr<Box>> old = std::move(ruby.children);
    ruby.children.clear();
    struct Column {
      std::unique_ptr<Box> base;
      ThinVector<std::unique_ptr<Box>> annotations;
    };
    std::vector<Column> columns;
    const auto block = [&](std::unique_ptr<Box> box, int role) {
      auto style = std::make_shared<BoxStyle>(*box->style);
      style->display = Display::Block;
      // (a base or an annotation is a box of the ruby: it does not float or sit somewhere else)
      style->floating = Float::None;
      if (style->position == Position::Absolute || style->position == Position::Fixed) style->position = Position::Static;
      if (!ruby.style->rubyStart) style->textAlign = TextAlign::Center;
      if (style->physicalStyle) {
        auto physical = std::make_shared<BoxStyle>(*style->physicalStyle);
        physical->display = Display::Block;
        physical->floating = Float::None;
        if (physical->position == Position::Absolute || physical->position == Position::Fixed) physical->position = Position::Static;
        style->physicalStyle = physical;
      }
      box->style = style;
      box->inlineLevel = false;
      box->kind = Box::Kind::Block;
      box->W().rubyRole = static_cast<uint8_t>(role);
      return box;
    };
    ThinVector<std::unique_ptr<Box>> pending;
    int containers = 0;
    bool lastUnder = false;
    const auto flush = [&] {
      bool significant = false;
      for (auto& p : pending) if (!(p->kind == Box::Kind::Text && OnlyCollapsibleSpace(*p))) significant = true;
      if (significant) {
        auto base = std::make_unique<Box>();
        base->kind = Box::Kind::Block;
        base->anonymous = true;
        base->style = AnonymousStyle(ruby.style, Display::Block);
        if (!ruby.style->rubyStart) {
          auto centered = std::make_shared<BoxStyle>(*base->style);
          centered->textAlign = TextAlign::Center;
          base->style = centered;
        }
        base->W().rubyRole = 1;
        for (auto& p : pending) base->AddChild(std::move(p));
        columns.push_back({std::move(base), {}});
      }
      pending.clear();
    };
    const auto annotate = [&](size_t column, std::unique_ptr<Box> note) {
      while (columns.size() <= column) {
        auto base = std::make_unique<Box>();
        base->kind = Box::Kind::Block;
        base->anonymous = true;
        base->style = AnonymousStyle(ruby.style, Display::Block);
        base->W().rubyRole = 1;
        columns.push_back({std::move(base), {}});
      }
      const int role = note->style->rubyUnder ? 3 : 2;
      columns[column].annotations.push_back(block(std::move(note), role));
    };
    for (auto& child : old) {
      switch (child->style->display) {
        case Display::RubyBase:
          flush();
          columns.push_back({block(std::move(child), 1), {}});
          break;
        case Display::RubyText: {
          flush();
          // The side is the ruby's, whatever the annotation says of itself.
          auto style = std::make_shared<BoxStyle>(*child->style);
          style->rubyUnder = ruby.style->rubyUnder;
          child->style = style;
          annotate(columns.empty() ? 0 : columns.size() - 1, std::move(child));
          break;
        }
        case Display::RubyTextContainer: {
          flush();
          // Where it is: as it says, or, when it alternates, the other side from the container before (the first is over unless the ruby starts under).
          bool under = child->style->rubyUnder;
          if (child->style->rubyAlternate) under = containers == 0 ? ruby.style->rubyUnder && ruby.style->rubyAlternate : !lastUnder;
          lastUnder = under;
          ++containers;
          size_t j = 0;
          ThinVector<std::unique_ptr<Box>> notes = std::move(child->children);
          for (auto& n : notes) {
            if (n->style->display != Display::RubyText) continue;
            n->parent = nullptr;
            auto style = std::make_shared<BoxStyle>(*n->style);
            style->rubyUnder = under;
            n->style = style;
            annotate(j++, std::move(n));
          }
          break;
        }
        default:
          pending.push_back(std::move(child));
          break;
      }
    }
    flush();
    for (Column& c : columns) {
      ruby.AddChild(std::move(c.base));
      for (auto& a : c.annotations) ruby.AddChild(std::move(a));
    }
    ruby.hasInlineContent = false;
    for (auto& c : ruby.children) Normalize(*c);
  }

  void NormalizeItems(Box& container) {
    ThinVector<std::unique_ptr<Box>> old = std::move(container.children);
    container.children.clear();
    ThinVector<std::unique_ptr<Box>> run;
    const auto flushRun = [&] {
      bool significant = false;
      for (auto& r : run) if (!OnlyCollapsibleSpace(*r)) significant = true;
      if (significant) {
        auto anonymous = std::make_unique<Box>();
        anonymous->kind = Box::Kind::Block;
        anonymous->anonymous = true;
        anonymous->forceBfc = true;
        anonymous->style = AnonymousStyle(container.style, Display::Block);
        anonymous->hasInlineContent = true;
        for (auto& r : run) anonymous->AddChild(std::move(r));
        container.AddChild(std::move(anonymous));
      }
      run.clear();
    };
    for (auto& child : old) {
      if (child->kind == Box::Kind::Text) {
        run.push_back(std::move(child));
        continue;
      }
      flushRun();
      if (!child->IsOutOfFlow()) {
        if (child->inlineLevel || child->kind == Box::Kind::Inline) {
          child->inlineLevel = false;
          if (child->kind == Box::Kind::Inline) child->kind = Box::Kind::Block;
          child->style = Derived(child->style, kBlockified, [](BoxStyle& changed) { changed.display = Blockified(changed.display); });
        }
        child->forceBfc = true;
      }
      container.AddChild(std::move(child));
    }
    flushRun();
    for (auto& c : container.children) {
      if (c->kind == Box::Kind::Block || c->kind == Box::Kind::Inline) Normalize(*c);
    }
  }

  // ---- List markers ----
  void AttachMarkers(Box& box) {
    if (Reused(box)) return;
    for (size_t i = 0; i < box.children.size(); ++i) AttachMarkers(*box.children[i]);
    if (box.style->display != Display::ListItem || !box.node || !box.node->IsElement() || box.kind != Box::Kind::Block) return;
    dom::Element* element = static_cast<dom::Element*>(box.node);
    const std::string type = box.style->listStyleType;
    if (type == "none") return;
    std::shared_ptr<const BoxStyle> markerStyle = SharedBoxStyle(element, "marker");  // (the markers of a thousand items are of one style, read once)
    std::string text;
    if (markerStyle->content != "normal" && markerStyle->content != "none" && !markerStyle->content.empty()) {
      if (!ContentText(*markerStyle, element, text)) return;
    } else {
      const bool string = !type.empty() && (type[0] == '"' || type[0] == '\'');
      text = FormatCounter(box.R().listValue, type);
      if (!string) text = styles_->Prefix(type.empty() ? "decimal" : type) + text + styles_->Suffix(type.empty() ? "decimal" : type);
    }
    if (text.empty()) return;
    auto textBox = std::make_unique<Box>();
    textBox->kind = Box::Kind::Text;
    textBox->inlineLevel = true;
    textBox->style = AnonymousStyle(markerStyle, Display::Inline);
    textBox->text = text;
    textBox->pseudo = "marker";
    if (box.style->listStyleInside) {
      Box* target = nullptr;
      if (box.hasInlineContent) target = &box;
      else if (!box.children.empty() && box.children[0]->anonymous && box.children[0]->hasInlineContent) target = box.children[0].get();
      if (!target) {
        auto anonymous = std::make_unique<Box>();
        anonymous->kind = Box::Kind::Block;
        anonymous->anonymous = true;
        anonymous->hasInlineContent = true;
        anonymous->style = AnonymousStyle(box.style, Display::Block);
        target = anonymous.get();
        anonymous->parent = &box;
        box.children.insert(box.children.begin(), std::move(anonymous));
        box.hasInlineContent = false;
      }
      textBox->parent = target;
      target->children.insert(target->children.begin(), std::move(textBox));
    } else {
      auto marker = std::make_unique<Box>();
      marker->kind = Box::Kind::Block;
      marker->anonymous = true;
      marker->outsideMarker = true;
      marker->forceBfc = true;
      marker->hasInlineContent = true;
      marker->style = AnonymousStyle(markerStyle, Display::Block);
      marker->AddChild(std::move(textBox));
      box.AddChild(std::move(marker));
    }
  }

  // ---- Tables (https://www.w3.org/TR/CSS22/tables.html#anonymous-boxes) ----

  static bool IsRowGroup(Display d) { return d == Display::TableRowGroup || d == Display::TableHeaderGroup || d == Display::TableFooterGroup; }

  std::unique_ptr<Box> AnonymousTablePart(const Box& parent, Display display) {
    auto box = std::make_unique<Box>();
    box->kind = Box::Kind::Block;
    box->anonymous = true;
    box->style = AnonymousStyle(parent.style, display);
    if (display == Display::TableCell) box->forceBfc = true;
    return box;
  }

  // Children that are not cells become the contents of cells; each run of them one cell.
  void WrapInCells(Box& row) {
    ThinVector<std::unique_ptr<Box>> old = std::move(row.children);
    row.children.clear();
    std::unique_ptr<Box> cell;
    const auto flush = [&] {
      if (!cell) return;
      bool significant = false;
      for (auto& c : cell->children) if (c->kind != Box::Kind::Text || !OnlyCollapsibleSpace(*c)) significant = true;
      if (significant) row.AddChild(std::move(cell));
      cell.reset();
    };
    for (auto& child : old) {
      const Display d = child->style->display;
      if (d == Display::TableCell) {
        flush();
        child->forceBfc = true;
        row.AddChild(std::move(child));
      } else if (d == Display::TableCaption || d == Display::TableColumn || d == Display::TableColumnGroup) {
        flush();
        row.AddChild(std::move(child));
      } else if (child->IsOutOfFlow()) {
        row.AddChild(std::move(child));
      } else {
        if (!cell) cell = AnonymousTablePart(row, Display::TableCell);
        child->inlineLevel = child->inlineLevel;
        cell->AddChild(std::move(child));
      }
    }
    flush();
  }

  void WrapInRows(Box& group) {
    ThinVector<std::unique_ptr<Box>> old = std::move(group.children);
    group.children.clear();
    std::unique_ptr<Box> row;
    const auto flush = [&] {
      if (!row) return;
      WrapInCells(*row);
      if (!row->children.empty()) group.AddChild(std::move(row));
      row.reset();
    };
    for (auto& child : old) {
      const Display d = child->style->display;
      if (d == Display::TableRow) {
        flush();
        if (!Reused(*child)) WrapInCells(*child);
        group.AddChild(std::move(child));
      } else if (child->IsOutOfFlow() || d == Display::TableCaption || d == Display::TableColumn || d == Display::TableColumnGroup) {
        flush();
        group.AddChild(std::move(child));
      } else {
        if (!row) row = AnonymousTablePart(group, Display::TableRow);
        row->AddChild(std::move(child));
      }
    }
    flush();
  }

  void NormalizeTable(Box& table) {
    ThinVector<std::unique_ptr<Box>> old = std::move(table.children);
    table.children.clear();
    std::unique_ptr<Box> row;
    const auto flush = [&] {
      if (!row) return;
      WrapInCells(*row);
      if (!row->children.empty()) table.AddChild(std::move(row));
      row.reset();
    };
    for (auto& child : old) {
      const Display d = child->style->display;
      if (IsRowGroup(d)) {
        flush();
        if (!Reused(*child)) WrapInRows(*child);
        table.AddChild(std::move(child));
      } else if (d == Display::TableRow) {
        flush();
        if (!Reused(*child)) WrapInCells(*child);
        table.AddChild(std::move(child));
      } else if (child->IsOutOfFlow() || d == Display::TableCaption || d == Display::TableColumn || d == Display::TableColumnGroup) {
        flush();
        table.AddChild(std::move(child));
      } else if (d == Display::TableCell) {
        if (!row) row = AnonymousTablePart(table, Display::TableRow);
        child->forceBfc = true;
        row->AddChild(std::move(child));
      } else {
        if (!row) row = AnonymousTablePart(table, Display::TableRow);
        row->AddChild(std::move(child));
      }
    }
    flush();
    // Each cell is a block container of its own: normalize it and everything inside.
    const std::function<void(Box&)> walk = [&](Box& b) {
      for (auto& c : b.children) {
        const Display d = c->style->display;
        if (d == Display::TableCell || d == Display::TableCaption) {
          c->forceBfc = true;
          Normalize(*c);
        } else if (IsRowGroup(d) || d == Display::TableRow || d == Display::TableColumnGroup || d == Display::TableColumn) {
          // (A row or a group taken over from the tree before, with all that is in it, was normalized then: a table of four thousand rows went through every cell of them.)
          if (!Reused(*c)) walk(*c);
        } else if (c->kind == Box::Kind::Block) {
          Normalize(*c);
        }
      }
    };
    walk(table);
  }

  void Normalize(Box& container) {
    if (Reused(container)) return;
    if ((container.style->display == Display::Table || container.style->display == Display::InlineTable) && container.kind == Box::Kind::Block && !container.replaced) {
      NormalizeTable(container);
      return;
    }
    switch (container.style->display) {
      case Display::Flex: case Display::InlineFlex: case Display::Grid: case Display::InlineGrid:
        if (container.kind == Box::Kind::Block && !container.replaced) {
          NormalizeItems(container);
          return;
        }
        break;
      case Display::Ruby:
        if (container.kind == Box::Kind::Block && !container.replaced) {
          NormalizeRuby(container);
          return;
        }
        break;
      default: break;
    }
    // Children first, as an inline in a block may itself need work.
    ThinVector<std::unique_ptr<Box>> old = std::move(container.children);
    container.children.clear();
    ThinVector<std::unique_ptr<Box>> run;
    ThinVector<std::unique_ptr<Box>> output;
    bool anyBlock = false;
    for (auto& child : old) {
      if (!child->inlineLevel && !child->IsOutOfFlow()) anyBlock = true;
      else if (child->kind == Box::Kind::Inline && ContainsBlock(*child)) anyBlock = true;
    }
    if (!anyBlock) {
      for (auto& child : old) container.AddChild(std::move(child));
      container.hasInlineContent = !container.children.empty() && container.kind == Box::Kind::Block;
      for (auto& c : container.children) {
        if (c->kind == Box::Kind::Inline) Normalize(*c);
        else if (c->kind == Box::Kind::Block) Normalize(*c);
      }
      return;
    }
    const auto flushRun = [&] {
      if (run.empty()) return;
      bool significant = false;
      for (auto& r : run) {
        if (r->IsOutOfFlow()) continue;
        if (r->kind == Box::Kind::Text && OnlyCollapsibleSpace(*r)) continue;
        significant = true;
      }
      if (!significant) {
        // Only white space and things taken out of the flow: the white space goes, the rest stands where it is.
        for (auto& r : run) {
          if (r->IsOutOfFlow()) output.push_back(std::move(r));
        }
      } else {
        auto anonymous = std::make_unique<Box>();
        anonymous->kind = Box::Kind::Block;
        anonymous->anonymous = true;
        anonymous->style = AnonymousStyle(container.style, Display::Block);
        anonymous->hasInlineContent = true;
        for (auto& r : run) anonymous->AddChild(std::move(r));
        output.push_back(std::move(anonymous));
      }
      run.clear();
    };
    for (auto& child : old) {
      if (child->kind == Box::Kind::Inline && ContainsBlock(*child)) {
        for (Segment& segment : Split(std::move(child))) {
          if (segment.block) {
            flushRun();
            output.push_back(std::move(segment.box));
          } else {
            run.push_back(std::move(segment.box));
          }
        }
      } else if (!child->inlineLevel && !child->IsOutOfFlow()) {
        flushRun();
        output.push_back(std::move(child));
      } else {
        run.push_back(std::move(child));
      }
    }
    flushRun();
    for (auto& o : output) container.AddChild(std::move(o));
    for (auto& c : container.children) {
      if (c->kind == Box::Kind::Block || c->kind == Box::Kind::Inline) Normalize(*c);
    }
    // The boxes of an element that was split are all the element's.
    RebuildRegistry();
  }

  void RebuildRegistry() {}
};

// The boxes of the final tree, but those taken over whole from the tree before (the registry has them).
void ShowAgain(Tree& tree, Box& parent, std::unique_ptr<Box>& slot);

void Collect(Tree& tree, Box& box, uint64_t serial) {
  if (box.reusedIn == static_cast<uint32_t>(serial)) return;
  if (box.node && box.parent) tree.boxesOf[box.node].push_back(&box);
  for (auto& c : box.children) {
    if (c && c->node && c->node->IsElement() && static_cast<dom::Element*>(c->node)->layoutHiddenKept && c->reusedIn != static_cast<uint32_t>(serial)) ShowAgain(tree, box, c);
    Collect(tree, *c, serial);
  }
}

// What is left of the tree before are the boxes that were not kept: out of the registry.
void Forget(Tree& tree, const Box& box) {
  if (box.node) {
    const auto found = tree.boxesOf.find(box.node);
    if (found != tree.boxesOf.end()) {
      std::erase(found->second, const_cast<Box*>(&box));
      if (found->second.empty()) tree.boxesOf.erase(found);
    }
  }
  for (const auto& c : box.children) {
    if (c) Forget(tree, *c);
  }
}

// ---- Keeping the boxes of what only looks different ----

// A style made again (a theme, a variable of the root, a class far above) made the box of every element again and laid every one of them out, also where only the colors are others. A
// box that was made anew and is, in everything layout is made from, the one there was is given back for the one there was, with what layout made of it, and the new styles.
class Grafting {
 public:
  explicit Grafting(uint64_t serial, const std::unordered_map<const Box*, std::pair<const Box*, uint32_t>>* takenFrom = nullptr,
                    const std::unordered_set<const Box*>* toLayOut = nullptr)
      : serial_(serial), takenFrom_(takenFrom), toLayOut_(toLayOut) {}

  void Walk(Box& fresh, Box& old) {
    size_t from = 0;
    for (std::unique_ptr<Box>& slot : fresh.children) {
      Box& made = *slot;
      if (made.reusedIn == static_cast<uint32_t>(serial_)) continue;
      size_t at = from;
      while (at < old.children.size() && !(old.children[at] && Counterparts(made, *old.children[at]))) ++at;
      if (at == old.children.size()) continue;
      from = at + 1;
      Box& before = *old.children[at];
      if (MayStandAlone(fresh, made, before) && Same(made, before)) {
        Dress(before, made);
        before.parent = &fresh;
        before.reusedIn = static_cast<uint32_t>(serial_);
        movedFrom_[&before] = {&old, static_cast<uint32_t>(at)};
        slot = std::move(old.children[at]);
        ++kept;
      } else if (made.style && before.style && SameStyle(*made.style, *before.style)) {
        // (Only under boxes that layout makes the same of: what a box is given by the ones above it is more than its sizes — a percentage of the height of an item that is stretched.)
        Walk(made, before);
        if (KeepAbove(fresh, made, before)) {
          before.parent = &fresh;
          movedFrom_[&before] = {&old, static_cast<uint32_t>(at)};
          slot = std::move(old.children[at]);
          ++keptAbove;
        }
      }
    }
  }

  size_t kept = 0, keptAbove = 0;

  // (For a box kept from before its element had none: see ShowAgain.)
  bool Matches(const Box& made, const Box& before) { return MayStandAloneShown(made, before) && SameBelow(made) && Same(made, before, true); }
  static void Dress(Box& box, const Box& made) {
    box.style = made.style;
    box.selectorBuilt = made.selectorBuilt;
    for (size_t i = 0; i < box.children.size(); ++i) Dress(*box.children[i], *made.children[i]);
  }

 private:
  // (Nothing under the element shown again changed: its own subtree version counts its attributes as well, which the boxes under it are compared without.)
  static bool SameBelow(const Box& made) {
    for (const auto& c : made.children) {
      if (!c) return false;
      if (c->element() && !c->sameDom) return false;
      if (!c->element() && !SameBelow(*c)) return false;
    }
    return true;
  }
  static bool MayStandAloneShown(const Box& made, const Box& before) {
    const dom::Element* element = made.element();
    return element && !element->IsHtml("html") && !element->IsHtml("body") && !made.IsOutOfFlow() && !before.IsOutOfFlow() && !(before.FeaturesBelow() & Box::kVertical);
  }
  static bool Counterparts(const Box& a, const Box& b) { return a.node == b.node && a.kind == b.kind && a.anonymous == b.anonymous && a.pseudo == b.pseudo; }

  // What TakeOld asks of a box that is taken over on its own.
  static bool MayStandAlone(const Box& parent, const Box& made, const Box& before) {
    const dom::Element* element = made.element();
    if (!element || element->IsHtml("html") || element->IsHtml("body")) return false;
    if (made.IsOutOfFlow() || before.IsOutOfFlow()) return false;
    switch (parent.style->display) {
      case Display::Ruby: case Display::RubyBase: case Display::RubyText: case Display::RubyBaseContainer: case Display::RubyTextContainer: return false;
      default: return true;
    }
  }

  // (shown: the box of an element shown again, whose own attributes may have changed — its class, which hid it — but nothing under it: what of its attributes the box
  // is made from is in what is compared, the style and the rare fields, for one that is neither replaced nor a control.)
  bool Same(const Box& made, const Box& before, bool shown = false) {
    const bool own = shown && !made.replaced && !made.formControl && !before.replaced && !before.formControl;
    if (!Counterparts(made, before) || (made.element() && !made.sameDom && !own) || made.reusedIn == static_cast<uint32_t>(serial_)) return false;
    // (A box that depends on more than its nodes — a counter, what a replaced element holds — is compared like any other: the one that was made anew was made with those there are now.)
    if (made.R().firstLineStyle || before.R().firstLineStyle || !before.R().firstLineEdits.empty() || before.R().anchoredStyle) return false;
    if (made.inlineLevel != before.inlineLevel || made.replaced != before.replaced || made.R().textOffset != before.R().textOffset || made.R().listValue != before.R().listValue || made.R().rubyRole != before.R().rubyRole ||
        made.outsideMarker != before.outsideMarker || made.R().defaultSize != before.R().defaultSize || made.formControl != before.formControl) return false;
    if (made.R().naturalWidth != before.R().naturalWidth || made.R().naturalHeight != before.R().naturalHeight || made.R().naturalRatio != before.R().naturalRatio || made.R().emptyWidth != before.R().emptyWidth ||
        made.R().emptyHeight != before.R().emptyHeight || made.R().controlAscent != before.R().controlAscent || made.R().attrWidth != before.R().attrWidth || made.R().attrHeight != before.R().attrHeight) return false;
    if (made.text != before.text || made.R().imageUrl != before.R().imageUrl || made.children.size() != before.children.size()) return false;
    if (!made.style || !before.style || !SameStyle(*made.style, *before.style)) return false;
    for (size_t i = 0; i < made.children.size(); ++i) {
      if (!before.children[i] || !Same(*made.children[i], *before.children[i])) return false;
    }
    return true;
  }

  // Whether layout comes to the same from both: only the colors, which are looked at as the box is drawn, may differ (what else is drawn is read from the style then).
  bool SameStyle(const BoxStyle& a, const BoxStyle& b) {
    if (&a == &b) return true;
    const auto key = std::make_pair(&a, &b);
    const auto found = styles_.find(key);
    if (found != styles_.end()) return found->second;
    BoxStyle other = b;
    other.color = a.color;
    other.backgroundColor = a.backgroundColor;
    bool same = !FirstDifference(a, other) && !a.physicalStyle == !b.physicalStyle;
    if (same && a.physicalStyle) same = SameStyle(*a.physicalStyle, *b.physicalStyle);
    styles_[key] = same;
    return same;
  }

  // A box made anew above a change whose every child is, at the same place, the box that was there (taken over, or given back by the walk), with nothing under it to be
  // laid out again: the box that was there is kept in its place, with what layout made of it. The boxes of every element above a change were made anew, and laid out
  // again as such: a table of 5000 rows was laid out again (its model, the widths of its columns, each row) for the background of one row.
  bool KeepAbove(const Box& parent, Box& made, Box& before) {
    static const bool off = std::getenv("SOLAR_NO_KEEP_ABOVE") != nullptr;
    if (off || !takenFrom_ || !toLayOut_) return false;
    if (!MayStandAlone(parent, made, before) || !Counterparts(made, before) || made.reusedIn == static_cast<uint32_t>(serial_)) return false;
    // (Only the one block box of an element: not a piece of an inline split around a block, nor an anonymous box, which are paired by their place alone.)
    if (made.kind != Box::Kind::Block || made.inlineLevel || made.anonymous || !made.element() || !boxesBefore_) return false;
    if (const auto found = boxesBefore_->find(made.node); found == boxesBefore_->end() || found->second.size() != 1 || found->second[0] != &before) return false;
    if (!attrTouched_ || attrTouched_->count(made.node)) return false;
    // (Nor one with a box in another writing mode, a box that scrolls or a frame under it: what those are sized to is found by laying them out, as for the sizes of the
    // contents kept from one layout to the next (see LayoutBlockLevelOnce).)
    if (before.FeaturesBelow() & (Box::kVertical | Box::kScroller | Box::kIframe)) return false;
    if (made.children.size() != before.children.size() || made.children.empty()) return false;
    if (made.R().firstLineStyle || before.R().firstLineStyle || !before.R().firstLineEdits.empty() || before.R().anchoredStyle || made.R().anchoredStyle) return false;
    if (made.inlineLevel != before.inlineLevel || made.replaced != before.replaced || made.formControl != before.formControl || made.outsideMarker != before.outsideMarker ||
        made.R().listValue != before.R().listValue || made.R().rubyRole != before.R().rubyRole || made.R().textOffset != before.R().textOffset || made.text != before.text)
      return false;
    if (!made.style || !before.style || !SameStyle(*made.style, *before.style)) return false;
    for (size_t i = 0; i < made.children.size(); ++i) {
      const Box* child = made.children[i].get();
      if (!child || before.children[i]) return false;
      const auto* map = takenFrom_;
      const auto taken = map->find(child);
      const auto moved = movedFrom_.find(child);
      const bool fromHere = (taken != map->end() && taken->second.first == &before && taken->second.second == i) ||
                            (moved != movedFrom_.end() && moved->second.first == &before && moved->second.second == i);
      if (!fromHere || toLayOut_->count(child)) return false;
    }
    for (size_t i = 0; i < made.children.size(); ++i) {
      before.children[i] = std::move(made.children[i]);
      before.children[i]->parent = &before;
    }
    before.style = made.style;
    before.selectorBuilt = made.selectorBuilt;
    before.sameDom = made.sameDom;
    before.volatileSubtree = made.volatileSubtree;
    before.reusedIn = static_cast<uint32_t>(serial_);
    return true;
  }

  const uint64_t serial_;
  const std::unordered_map<const Box*, std::pair<const Box*, uint32_t>>* takenFrom_;
  const std::unordered_set<const Box*>* toLayOut_;
 public:
  const std::unordered_map<const dom::Node*, std::vector<Box*>>* boxesBefore_ = nullptr;  // the registry of the tree before
  const std::unordered_set<const dom::Node*>* attrTouched_ = nullptr;  // the elements whose attributes changed
 private:
  std::unordered_map<const Box*, std::pair<const Box*, uint32_t>> movedFrom_;
  std::map<std::pair<const BoxStyle*, const BoxStyle*>, bool> styles_;
};

// An element shown again whose box was made anew: the one it had before it had none, if that is the one made in everything layout is made from (as Grafting asks of
// a box of the tree before), with what layout made of it and the new styles. What the painter worked out of it is of a tree before the one before: worked out again.
void ShowAgain(Tree& tree, Box& parent, std::unique_ptr<Box>& slot) {
  dom::Element* element = static_cast<dom::Element*>(slot->node);
  std::unique_ptr<Box> kept = HiddenTake(element);
  if (!kept) return;
  Box& made = *slot;
  Grafting grafting(~uint64_t{0});  // (a serial no box was taken over in)
  if (made.kind != Box::Kind::Block || made.anonymous || made.style->IsOutOfFlow() || made.style->writingMode != WritingMode::HorizontalTb || !grafting.Matches(made, *kept)) {
    tree.detached.push_back(std::move(kept));
    return;
  }
  if (std::getenv("SOLAR_HIDDEN_DEBUG")) std::fprintf(stderr, "hidden boxes given back <%s>\n", element->localName.c_str());
  Grafting::Dress(*kept, made);
  const auto walk = [&](auto&& self, Box& b, Box* up) -> void {
    b.parent = up;
    b.ForgetFeatures();
    if (tree.paintFrom) {
      tree.paintTouched.push_back(&b);
      tree.geometryTouched.push_back(&b);
    }
    for (auto& c : b.children) self(self, *c, &b);
  };
  walk(walk, *kept, &parent);
  tree.detached.push_back(std::move(slot));
  slot = std::move(kept);
}

}  // namespace

bool BuildTree(LayoutContext& lc, dom::Document* document, Tree* previous) {
  HiddenTick();
  css::StyleBatch batch(document);
  Builder builder(lc, previous);
  builder.Build(document);
  lc.tree.styleVersion = css::StyleVersion();
  // (Not when the styles as a whole are others — a font that came, a sheet: what layout is made from is then more than what the boxes hold.)
  static const bool noGraft = std::getenv("SOLAR_NO_GRAFT") != nullptr;
  if (!noGraft && builder.Reusing() && previous->styleVersion == lc.tree.styleVersion && lc.tree.root && previous->root) {
    Grafting grafting(builder.Serial(), &builder.TakenFrom(), &builder.TakenToLayOut());
    grafting.boxesBefore_ = &lc.tree.boxesOf;  // (the registry of the tree before, taken over by the builder: see Builder::Build)
    grafting.attrTouched_ = &builder.AttrTouched();
    grafting.Walk(*lc.tree.root, *previous->root);
    if (std::getenv("SOLAR_LAYOUT_DEBUG")) std::fprintf(stderr, "  grafted %zu, kept above %zu\n", grafting.kept, grafting.keptAbove);
  }
  // (The registry is made from the final tree: boxes were moved and cloned while it was normalized.)
  if (builder.Reusing()) {
    Forget(lc.tree, *previous->root);
  } else {
    lc.tree.boxesOf.clear();
  }
  Collect(lc.tree, *lc.tree.root, builder.Serial());
  return builder.Reusing();
}

}  // namespace solar::layout
