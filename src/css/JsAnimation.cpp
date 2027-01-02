/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <unordered_map>
// The natives under Web Animations (Animation, KeyframeEffect, CSS animations and transitions), which is written in script over them.
#include "solar/css/Animation.h"
#include "solar/css/Cssom.h"
#include "solar/css/Shorthands.h"
#include "solar/css/Style.h"
#include "solar/dom/NodeBindingsInternal.h"
#include "solar/style/Computed.h"
#include "solar/style/Engine.h"
#include "solar/style/RuleSet.h"

namespace solar::css {

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::DOMObject;
using Quanta::Value;

namespace {

std::string StringArg(Context& ctx, qe::Args args, size_t index) { return index < args.size() ? qe::ToWtf8(ctx, args[index]) : std::string(); }

Value Optional(Context& ctx, const std::optional<std::string>& text) { return text ? qe::FromWtf8(ctx, *text) : qe::Null(); }

// __solarAnimInterpolate(property, from, to, progress): the value between, or null if the two do not combine.
Value Interpolate(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 4) return qe::Null();
  return Optional(ctx, InterpolateValues(StringArg(ctx, args, 0), StringArg(ctx, args, 1), StringArg(ctx, args, 2), qe::ToNumber(ctx, args[3])));
}

// __solarAnimAdd(property, a, b): a added to b, or null.
Value Add(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 3) return qe::Null();
  return Optional(ctx, AddValues(StringArg(ctx, args, 0), StringArg(ctx, args, 1), StringArg(ctx, args, 2)));
}

// __solarAnimScale(property, value, factor): the value that many times, or null.
Value Scale(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 3) return qe::Null();
  return Optional(ctx, ScaleValue(StringArg(ctx, args, 0), StringArg(ctx, args, 1), qe::ToNumber(ctx, args[2])));
}

// __solarAnimInterpolable(property): whether the values of the property are combined and not only switched.
Value Interpolable(Context& ctx, Value, qe::Args args, Value) { return qe::FromBool(IsInterpolableProperty(StringArg(ctx, args, 0))); }

// __solarAnimSet(element, pseudo, records): the values animations give; a record is "property \x1f value", records apart by \x1e.
Value Set(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element) return qe::Undefined();
  const std::string text = StringArg(ctx, args, 2);
  AnimatedValues values;
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\x1e', at);
    if (end == std::string::npos) end = text.size();
    const size_t split = text.find('\x1f', at);
    if (split != std::string::npos && split < end) values[text.substr(at, split - at)] = text.substr(split + 1, end - split - 1);
    at = end + 1;
  }
  if (!values.empty() && element->nodeDocument) element->nodeDocument->animationStyleSeen = true;
  SetAnimatedValues(element, StringArg(ctx, args, 1), std::move(values));
  return qe::Undefined();
}

std::string ValueWithoutAnimations(Context& ctx, dom::Element* element, const std::string& property, const std::string& pseudo) {
  // (Suppressing makes a style of its own to be built: not for an element animations give nothing.)
  const bool suppress = EverAnimated(element);
  if (suppress) SuppressAnimatedValues(true);
  std::string value = ComputedValue(ctx, element, property, pseudo);
  if (suppress) SuppressAnimatedValues(false);
  return value;
}

// __solarAnimComputed(element, pseudo, property): the computed value without what animations give.
Value Computed(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element || args.size() < 3) return qe::Null();
  const std::string property = StringArg(ctx, args, 2);
  const PropertyDefinition* definition = FindProperty(property);
  if (!definition || IsShorthand(*definition)) return qe::Null();
  NoStyleFlush noFlush;
  return qe::FromWtf8(ctx, ValueWithoutAnimations(ctx, element, property, StringArg(ctx, args, 1)));
}

// What each property that has a transition came to without animations when it was compared last, as a hash of the text: of the element and its pseudo-element.
struct Compared {
  uint64_t serial = 0;
  std::unordered_map<std::string, std::unordered_map<std::string, uint64_t>> pseudos;
  // The transition parameters (as TransitionsIdle found them, see there) script was last handed an element to look at, for each pseudo-element.
  std::unordered_map<std::string, std::shared_ptr<const void>> lastParams;
  // The parameters script was last handed the element to go through with, for each pseudo-element (what a comparison being let go of does not take away).
  std::unordered_map<std::string, std::shared_ptr<const void>> handed;
};
std::unordered_map<const dom::Element*, Compared>& ComparedValues() {
  static std::unordered_map<const dom::Element*, Compared> compared;
  return compared;
}

// What a first look (see FirstLook) keeps of an element: the hash of each property, as the comparison has them, and what each was seen at. One copy for all the elements that
// look alike, and kept for an element as only that copy until something asks about the element: written out in full then (an element held two tables and a block of rare
// fields for it, a kilobyte and more; the thousands of elements of a page with a transition on them were 19 MB of it).
struct FirstLookData {
  std::shared_ptr<const void> params;  // (kept: the key has its address)
  std::unordered_map<std::string, uint64_t> hashes;
  std::map<std::string, std::string> seen;
};
struct PendingLook {
  uint64_t serial = 0;
  std::string pseudo;
  std::shared_ptr<const void> params;
  std::shared_ptr<const FirstLookData> data;
};
std::unordered_map<const dom::Element*, PendingLook>& PendingLooks() {
  static std::unordered_map<const dom::Element*, PendingLook> pending;
  return pending;
}

// What a first look keeps, written to where it is read.
void WriteLook(dom::Element* element, const std::string& pseudo, const std::shared_ptr<const void>& params, std::unordered_map<std::string, uint64_t> hashes,
               const std::map<std::string, std::string>& seen) {
  auto& compared = ComparedValues();
  if (compared.size() > 20000) compared.clear();
  Compared& kept = compared[element];
  if (kept.serial != element->serial) kept = {element->serial, {}, {}, {}};
  kept.lastParams[pseudo] = params;
  kept.handed[pseudo] = params;
  kept.pseudos[pseudo] = std::move(hashes);
  if (!seen.empty()) {
    auto& mine = element->MakeRare().transitionSeen[pseudo];
    for (const auto& [name, text] : seen) mine[name] = text;
  }
}

// The first look at an element, written out before anything about the element is read or changed.
void Settle(dom::Element* element) {
  auto& pending = PendingLooks();
  if (pending.empty()) return;
  const auto found = pending.find(element);
  if (found == pending.end()) return;
  PendingLook look = std::move(found->second);
  pending.erase(found);
  if (look.serial != element->serial) return;  // (another element, where one that is gone was)
  WriteLook(element, look.pseudo, look.params, look.data->hashes, look.data->seen);
}

// `text`, where given, is value.Text() already made (what the value is hashed by when it is none of the simple kinds).
uint64_t HashOfValue(const style::Value& value, const std::string* text = nullptr) {
  uint64_t h = 14695981039346656037ull;
  const auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
  mix(static_cast<uint64_t>(value.kind) + 1);
  switch (value.kind) {
    case style::Value::Kind::Keyword:
    case style::Value::Kind::Wide: mix(value.keyword); break;
    case style::Value::Kind::Number:
    case style::Value::Kind::Percentage: mix(std::hash<double>()(value.number)); break;
    case style::Value::Kind::Dimension:
      mix(static_cast<uint64_t>(value.unit));
      mix(std::hash<double>()(value.number));
      break;
    case style::Value::Kind::Color:
      mix(value.rgba);
      mix(std::hash<double>()(value.number));
      break;
    default: mix(text ? std::hash<std::string>()(*text) : std::hash<std::string>()(value.Text())); break;
  }
  return h;
}

// __solarAnimChanged(element, pseudo, properties): those of the properties that are not what they were at the last call (all of them the first time), and what was kept
// is theirs from here. Without properties, what was kept is let go. (An element with "transition: all" has five hundred of them, nearly all as they were at every change of
// its style: each was two calls from the script.)
Value Changed(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element || args.size() < 2) return qe::Null();
  Settle(element);
  const std::string pseudo = StringArg(ctx, args, 1);
  auto& compared = ComparedValues();
  if (args.size() < 3 || !qe::IsObject(args[2])) {
    const auto at = compared.find(element);
    if (at != compared.end()) {
      at->second.pseudos.erase(pseudo);
      at->second.lastParams.erase(pseudo);
    }
    return qe::Null();
  }
  if (compared.size() > 20000) compared.clear();
  Compared& kept = compared[element];
  if (kept.serial != element->serial) kept = {element->serial, {}};
  std::unordered_map<std::string, uint64_t>& before = kept.pseudos[pseudo];
  std::unordered_map<std::string, uint64_t> now;
  NoStyleFlush noFlush;
  const std::shared_ptr<const style::ComputedStyle> style = StillStyleOf(element, pseudo);
  Value out = qe::NewArray(ctx);
  const uint32_t length = qe::ToUint32(ctx, qe::Get(ctx, args[2], qe::FromWtf8(ctx, "length")));
  for (uint32_t i = 0; i < length; ++i) {
    const Value name = qe::Get(ctx, args[2], qe::FromWtf8(ctx, std::to_string(i)));
    const std::string property = qe::ToWtf8(ctx, name);
    const PropertyDefinition* definition = FindProperty(property);
    if (!definition || IsShorthand(*definition)) {  // (a custom property, say: always looked at)
      qe::ArrayPush(ctx, out, name);
      continue;
    }
    uint64_t hash = 0;
    bool typed = false;
    if (style) {
      // (The value as the engine has it, as it is: no text is made of it, but of what is not typed yet.)
      const style::PropertyId id = style::PropertyIdOf(property);
      if (const std::optional<style::Value> value = id == style::kNoProperty ? std::nullopt : style->Get(id)) {
        hash = HashOfValue(*value);
        typed = true;
      }
    }
    if (!typed) hash = std::hash<std::string>()(ValueWithoutAnimations(ctx, element, property, pseudo));
    const auto was = before.find(property);
    if (was == before.end() || was->second != hash) qe::ArrayPush(ctx, out, name);
    now.emplace(property, hash);
  }
  before = std::move(now);
  return out;
}

// __solarAnimSeen(element, pseudo, property): the value the property was seen at, or undefined.
Value Seen(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (element) Settle(element);
  if (!element || args.size() < 3 || !element->rare) return qe::Undefined();
  const auto& seen = element->rare->transitionSeen;
  const auto byPseudo = seen.find(StringArg(ctx, args, 1));
  if (byPseudo == seen.end()) return qe::Undefined();
  const auto value = byPseudo->second.find(StringArg(ctx, args, 2));
  return value == byPseudo->second.end() ? qe::Undefined() : qe::FromWtf8(ctx, value->second);
}
// __solarAnimSeenSet(element, pseudo, property, value)
Value SeenSet(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element || args.size() < 4) return qe::Undefined();
  Settle(element);
  element->MakeRare().transitionSeen[StringArg(ctx, args, 1)][StringArg(ctx, args, 2)] = StringArg(ctx, args, 3);
  return qe::Undefined();
}
// __solarAnimSeenKeep(element, pseudo, properties): what was seen of the properties not named is let go.
Value SeenKeep(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (element) Settle(element);
  if (!element || args.size() < 3 || !element->rare || !qe::IsObject(args[2])) return qe::Undefined();
  auto& seen = element->rare->transitionSeen;
  const auto byPseudo = seen.find(StringArg(ctx, args, 1));
  if (byPseudo == seen.end()) return qe::Undefined();
  std::set<std::string> keep;
  const uint32_t length = qe::ToUint32(ctx, qe::Get(ctx, args[2], qe::FromWtf8(ctx, "length")));
  for (uint32_t i = 0; i < length; ++i) keep.insert(qe::ToWtf8(ctx, qe::Get(ctx, args[2], qe::FromWtf8(ctx, std::to_string(i)))));
  std::erase_if(byPseudo->second, [&](const auto& entry) { return !keep.count(entry.first); });
  return qe::Undefined();
}

// ---- The transitions of an element that nothing animates and whose style has not changed them ----
//
// Nearly every look script's flush takes at an element finds nothing to do: nothing runs there, and none of the properties it asks transitions for is other than it was. That is told
// here, from the typed style, in a few microseconds; only when something may be to do does script go through the element as it always did.

// What script has told of how a name in transition-property comes to longhands (it works that out with its own CSSOM, once for each name): the longhands, by number. A name not
// told of is not looked at here, and the element is left to script.
struct Expansion {
  bool usable = true;
  std::vector<style::PropertyId> properties;
};
std::unordered_map<std::string, Expansion>& Expansions() {
  static std::unordered_map<std::string, Expansion> expansions;
  return expansions;
}

// __solarAnimRegisterExpansion(name, longhands): name is lower case; longhands an array of names.
Value RegisterExpansion(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 2 || !qe::IsObject(args[1])) return qe::Undefined();
  Expansion expansion;
  const uint32_t length = qe::ToUint32(ctx, qe::Get(ctx, args[1], qe::FromWtf8(ctx, "length")));
  for (uint32_t i = 0; i < length; ++i) {
    const style::PropertyId id = style::PropertyIdOf(qe::ToWtf8(ctx, qe::Get(ctx, args[1], qe::FromWtf8(ctx, std::to_string(i)))));
    if (id == style::kNoProperty) expansion.usable = false;
    else expansion.properties.push_back(id);
  }
  Expansions()[StringArg(ctx, args, 0)] = std::move(expansion);
  return qe::Undefined();
}

// What transition-property, -duration and -delay come to for a style, as far as telling whether anything can start: the longhands that are asked for (when something has a time to run
// for), and whether display is among them. Alike for every style that asks the same, so that two can be told apart by their addresses.
struct IdleParams {
  std::vector<style::PropertyId> names;
  bool hasDisplay = false;
  bool hasCustom = false;  // transition-property names a custom property (which `names` leaves out)
  std::string key;  // the texts of the lists they come from: alike are the same times for every property
};

std::vector<std::string> SplitTopLevel(const std::string& text) {
  std::vector<std::string> parts;
  int depth = 0;
  size_t start = 0;
  char quote = 0;
  const auto trimmed = [&](size_t from, size_t to) {
    while (from < to && std::isspace(static_cast<unsigned char>(text[from]))) ++from;
    while (to > from && std::isspace(static_cast<unsigned char>(text[to - 1]))) --to;
    return text.substr(from, to - from);
  };
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (quote) {
      if (c == '\\') ++i;
      else if (c == quote) quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '(') {
      ++depth;
    } else if (c == ')') {
      --depth;
    } else if (c == ',' && depth == 0) {
      parts.push_back(trimmed(start, i));
      start = i + 1;
    }
  }
  parts.push_back(trimmed(start, text.size()));
  return parts;
}

// A time as script's parseTime has it: a number and ms or s, and nothing else (zero for anything else).
double ParseTimeMs(const std::string& raw) {
  size_t a = 0, b = raw.size();
  while (a < b && std::isspace(static_cast<unsigned char>(raw[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(raw[b - 1]))) --b;
  const std::string text = raw.substr(a, b - a);
  size_t i = 0;
  if (i < text.size() && (text[i] == '+' || text[i] == '-')) ++i;
  const size_t digitsAt = i;
  while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
  const size_t whole = i - digitsAt;
  size_t fraction = 0;
  if (i < text.size() && text[i] == '.') {
    ++i;
    const size_t from = i;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
    fraction = i - from;
    if (whole == 0 && fraction == 0) return 0;
  } else if (whole == 0) {
    return 0;
  }
  if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
    size_t k = i + 1;
    if (k < text.size() && (text[k] == '+' || text[k] == '-')) ++k;
    const size_t from = k;
    while (k < text.size() && std::isdigit(static_cast<unsigned char>(text[k]))) ++k;
    if (k > from) i = k;
  }
  const std::string unit = text.substr(i);
  if (unit != "ms" && unit != "s") return 0;
  const double value = std::strtod(text.substr(0, i).c_str(), nullptr);
  return unit == "s" ? value * 1000 : value;
}

std::vector<std::string> ListOf(const style::ComputedStyle& style, style::PropertyId property) {
  const std::optional<style::Value> value = style.Get(property);
  if (!value) return {};
  const std::string text = value->Text();
  if (text.empty()) return {};
  return SplitTopLevel(text);
}

// Null where script has not told how a name comes to longhands (or the style does not say), which is not to be taken for "no transitions".
std::shared_ptr<const IdleParams> IdleParamsOf(const style::ComputedStyle& style) {
  if (style.animationMemo) return std::static_pointer_cast<const IdleParams>(style.animationMemo);
  static const style::PropertyId durationId = style::PropertyIdOf("transition-duration"), delayId = style::PropertyIdOf("transition-delay"), propertyId = style::PropertyIdOf("transition-property"),
                                 displayId = style::PropertyIdOf("display");
  const auto none = [] {
    static const std::shared_ptr<const IdleParams> empty = std::make_shared<const IdleParams>();
    return empty;
  };
  const std::vector<std::string> durations = ListOf(style, durationId), delays = ListOf(style, delayId);
  const auto at = [](const std::vector<std::string>& list, size_t i, const char* fallback) { return list.empty() ? std::string(fallback) : list[i % list.size()]; };
  const size_t count = std::max(durations.size(), delays.size());
  bool timed = false;
  for (size_t i = 0; i < count; ++i) timed = timed || ParseTimeMs(at(durations, i, "0s")) + ParseTimeMs(at(delays, i, "0s")) > 0;
  std::shared_ptr<const IdleParams> result;
  if (!timed) {
    result = none();
  } else {
    const std::vector<std::string> properties = ListOf(style, propertyId);
    std::string first = properties.empty() ? std::string() : properties[0];
    for (char& c : first) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (properties.empty() || (properties.size() == 1 && first == "none")) {
      result = none();
    } else {
      IdleParams made;
      for (std::string name : properties) {
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (name.rfind("--", 0) == 0) {
          made.hasCustom = true;
          continue;
        }
        const auto found = Expansions().find(name);
        if (found == Expansions().end()) {
          // (Not told by script yet: a longhand is itself, a name that is no property is nothing, as script makes them; a shorthand, and all, are script's to tell.)
          if (name == "all") return nullptr;
          const PropertyDefinition* definition = FindProperty(name);
          if (!definition) continue;
          if (IsShorthand(*definition)) return nullptr;
          const style::PropertyId id = style::PropertyIdOf(name);
          if (id == style::kNoProperty) return nullptr;
          made.names.push_back(id);
          continue;
        }
        if (!found->second.usable) return nullptr;
        made.names.insert(made.names.end(), found->second.properties.begin(), found->second.properties.end());
      }
      std::sort(made.names.begin(), made.names.end());
      made.names.erase(std::unique(made.names.begin(), made.names.end()), made.names.end());
      made.hasDisplay = std::binary_search(made.names.begin(), made.names.end(), displayId);
      for (const std::vector<std::string>* list : {&properties, &durations, &delays}) {
        for (const std::string& text : *list) made.key += text + '\x1e';
        made.key += '\x1f';
      }
      // (Alike are one: the address says so.)
      static std::map<std::string, std::shared_ptr<const IdleParams>> interned;
      auto& slot = interned[made.key];
      if (!slot) slot = std::make_shared<const IdleParams>(std::move(made));
      result = slot;
    }
  }
  style.animationMemo = result;
  return result;
}

// Whether the element has a box at all: none of the elements it is in, itself included, has display none (what script's `rendered` asks). Null where the engine has no style for one.
std::optional<bool> HasBox(dom::Element* element) {
  static const style::PropertyId displayId = style::PropertyIdOf("display");
  for (dom::Node* node = element; node && node->IsElement();) {
    dom::Element* here = static_cast<dom::Element*>(node);
    const std::shared_ptr<const style::ComputedStyle> style = ElementStyleOf(here);
    if (!style) return std::nullopt;
    const std::optional<style::Value> display = style->Get(displayId);
    if (!display) return std::nullopt;
    static const style::Keyword noneKeyword = style::KeywordOf("none");
    // (A keyword is compared as one, and not by the text made of it for every element above each that is asked.)
    if (display->kind == style::Value::Kind::Keyword ? display->keyword == noneKeyword : display->Text() == "none") return false;
    dom::Node* up = dom::ParentOf(here);
    if (up && up->IsElement()) node = up;
    else if (up && up->IsFragment() && static_cast<dom::DocumentFragment*>(up)->isShadowRoot) node = static_cast<dom::DocumentFragment*>(up)->host;
    else node = nullptr;
  }
  return true;
}

// __solarAnimTransitionsIdle(element, pseudo, touched, running): true when there is nothing for the transitions of the element (or its pseudo-element) to do, and script can leave it.
// `touched` is null where nothing animates the element, else the names of the properties that animations have hold of (what a transition is not started from). `running` is null where
// no transition runs on the pair, else [property, end value, ...] of those that do (all of them still running: script has seen to those that have ended). False is "go through it":
// a property may have another value than it was compared with, the style says too little, or this is the first look.
// The first look at an element with transitions, where script would start none: there is no style before this one to come from (none was seen or read, and no sheet has
// @starting-style). What script would keep of it is kept here: what each property is, to tell later what changed, and to start a transition from. (A page has hundreds of
// elements with a transition, and each was a pass of script with a call for every property, on the first style of the page.)
bool FirstLook(Context& ctx, dom::Element* element, const std::string& pseudo, const std::shared_ptr<const style::ComputedStyle>& held, const std::shared_ptr<const IdleParams>& params) {
  const style::ComputedStyle& style = *held;
  static const bool oldEngine = std::getenv("SOLAR_STYLE_OLD") != nullptr || std::getenv("SOLAR_ANIM_FIRST_JS") != nullptr;
  if (oldEngine || style::RuleSet::AnyStarting() || params->hasCustom) return false;
  Settle(element);
  if (element->rare) {
    const auto read = element->rare->lastRead.find(pseudo);
    if (read != element->rare->lastRead.end() && !read->second.empty()) return false;
    const auto seen = element->rare->transitionSeen.find(pseudo);
    if (seen != element->rare->transitionSeen.end() && !seen->second.empty()) return false;
  }
  std::unordered_map<std::string, uint64_t> hashes;
  std::unordered_map<std::string, std::string> seen;
  // (What __solarAnimComputed gives, read from the style at once where that is what it reads: an element nothing animated has no other style without animations.
  // A page with transitions on thousands of elements serialized each value through the whole of ComputedValue.)
  static const bool eachComputed = std::getenv("SOLAR_FIRST_LOOK_COMPUTED") != nullptr;
  std::vector<std::string> texts;
  bool haveTexts = false;
  // (What comes of it is the same for the same style read and the same parameters: elements that share their style share it, and it is made once for them.)
  struct Memo {
    std::weak_ptr<const style::ComputedStyle> read, still;
    std::shared_ptr<const IdleParams> params;
    std::shared_ptr<const FirstLookData> data;
  };
  static std::unordered_map<uint64_t, Memo> memo;
  static const bool unmemoized = std::getenv("SOLAR_FIRST_LOOK_UNMEMO") != nullptr;
  static const bool eagerLook = std::getenv("SOLAR_ANIM_EAGER_LOOK") != nullptr;
  std::shared_ptr<const style::ComputedStyle> read;
  uint64_t memoKey = 0;
  if (!eachComputed && !EverAnimated(element)) read = ReadableStyleOfConnected(element, pseudo);
  const auto keep = [&](const std::shared_ptr<const FirstLookData>& data) {
    // (An element that dies takes its first look with it: another may come to its address.)
    if (!dom::g_elementGone) dom::g_elementGone = [](const void* gone) {
      auto& pending = PendingLooks();
      if (!pending.empty()) pending.erase(static_cast<const dom::Element*>(gone));
    };
    PendingLooks()[element] = {element->serial, pseudo, params, data};
  };
  if (read) {
    memoKey = std::hash<const void*>()(read.get()) * 31 + std::hash<const void*>()(held.get()) * 17 + std::hash<const void*>()(params.get());
    if (!unmemoized && !eagerLook) {
      const auto found = memo.find(memoKey);
      if (found != memo.end() && found->second.params == params && found->second.read.lock() == read && found->second.still.lock() == held) {
        keep(found->second.data);
        return true;
      }
    }
    texts.resize(params->names.size());
    haveTexts = LonghandTextsOfStyle(*read, params->names.data(), params->names.size(), texts.data());
  }
  size_t at = 0;
  for (const style::PropertyId id : params->names) {
    const size_t index = at++;
    const std::string& name = style::Definition(id).name;
    const PropertyDefinition* definition = FindProperty(name);
    if (!definition || IsShorthand(*definition)) return false;
    // (As __solarAnimChanged hashes it, and as __solarAnimComputed gives it.)
    const std::string after = haveTexts ? std::move(texts[index]) : ValueWithoutAnimations(ctx, element, name, pseudo);
    const std::optional<style::Value> value = style.Get(id);
    hashes.emplace(name, value ? HashOfValue(*value, haveTexts ? &after : nullptr) : std::hash<std::string>()(after));
    if (!after.empty()) seen.emplace(name, after);
  }
  static const bool eager = std::getenv("SOLAR_ANIM_EAGER_LOOK") != nullptr;
  if (eager) {
    WriteLook(element, pseudo, params, std::move(hashes), std::map<std::string, std::string>(seen.begin(), seen.end()));
    return true;
  }
  // (Alike are one: the parameters, and each property with its hash and what it was seen at, in the order of the parameters.)
  std::string key(reinterpret_cast<const char*>(&params), sizeof params);
  for (const style::PropertyId id : params->names) {
    const std::string& name = style::Definition(id).name;
    const auto hash = hashes.find(name);
    if (hash == hashes.end()) continue;
    const auto text = seen.find(name);
    key.append(name).push_back('\x1f');
    key.append(reinterpret_cast<const char*>(&hash->second), sizeof hash->second);
    if (text != seen.end()) key.push_back('\x1d'), key.append(text->second);
    key.push_back('\x1e');
  }
  static std::unordered_map<std::string, std::shared_ptr<const FirstLookData>> interned;
  if (interned.size() > 4096) interned.clear();
  std::shared_ptr<const FirstLookData>& data = interned[key];
  if (!data) data = std::make_shared<const FirstLookData>(FirstLookData{params, std::move(hashes), std::map<std::string, std::string>(seen.begin(), seen.end())});
  if (haveTexts && !unmemoized) {
    if (memo.size() > 4096) memo.clear();
    memo[memoKey] = Memo{read, held, params, data};
  }
  keep(data);
  return true;
}


Value TransitionsIdle(Context& ctx, Value, qe::Args args, Value) {
  static const bool off = std::getenv("SOLAR_ANIM_JS") != nullptr;
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (off || !element || args.size() < 2) return qe::FromBool(false);
  Settle(element);
  // (An element that is not in the document has no transitions.)
  if (!dom::ShadowIncludingRoot(element)->IsDocument()) return qe::FromBool(true);
  const std::string pseudo = StringArg(ctx, args, 1);
  const bool animated = args.size() > 2 && qe::IsObject(args[2]);
  const bool runs = args.size() > 3 && qe::IsObject(args[3]);
  NoStyleFlush noFlush;
  const std::shared_ptr<const style::ComputedStyle> style = StillStyleOf(element, pseudo);
  if (!style) return qe::FromBool(false);
  const std::shared_ptr<const IdleParams> params = IdleParamsOf(*style);
  if (!params) return qe::FromBool(false);
  // (With a transition running, nothing but looking at the properties is the way to it: what is to be cancelled for what the style asks no longer is found there.)
  if (params->names.empty()) return qe::FromBool(!runs);
  if (!params->hasDisplay) {
    const std::optional<bool> box = HasBox(element);
    if (!box) return qe::FromBool(false);
    if (!*box) return qe::FromBool(!runs);
  }
  auto& compared = ComparedValues();
  if (animated || runs) {
    // Where animations or transitions are about, every property is looked at at every flush, against what was seen of it (nothing is kept of the comparison by hashes). Nothing to do
    // when none of them is one an animation has hold of, those that run are at the end they were given, and the others are as they were seen.
    std::set<std::string> touched;
    if (animated) {
      const uint32_t count = qe::ToUint32(ctx, qe::Get(ctx, args[2], qe::FromWtf8(ctx, "length")));
      for (uint32_t i = 0; i < count; ++i) touched.insert(qe::ToWtf8(ctx, qe::Get(ctx, args[2], qe::FromWtf8(ctx, std::to_string(i)))));
    }
    std::map<std::string, std::string> ends;
    if (runs) {
      const uint32_t count = qe::ToUint32(ctx, qe::Get(ctx, args[3], qe::FromWtf8(ctx, "length")));
      for (uint32_t i = 0; i + 1 < count; i += 2) {
        ends[qe::ToWtf8(ctx, qe::Get(ctx, args[3], qe::FromWtf8(ctx, std::to_string(i))))] = qe::ToWtf8(ctx, qe::Get(ctx, args[3], qe::FromWtf8(ctx, std::to_string(i + 1))));
      }
    }
    const auto handOver = [&] {
      if (compared.size() > 20000) compared.clear();
      Compared& kept = compared[element];
      if (kept.serial != element->serial) kept = {element->serial, {}, {}, {}};
      kept.handed[pseudo] = params;
      return qe::FromBool(false);
    };
    if (!element->rare) return handOver();
    const auto seenByPseudo = element->rare->transitionSeen.find(pseudo);
    if (seenByPseudo == element->rare->transitionSeen.end()) return handOver();
    if (runs) {
      // (The times of the properties are the ones script went through the element with: a running transition that is no longer asked for is cancelled there.)
      const auto found = compared.find(element);
      if (found == compared.end() || found->second.serial != element->serial) return handOver();
      const auto handed = found->second.handed.find(pseudo);
      if (handed == found->second.handed.end() || handed->second != params) return handOver();
      for (const auto& [name, end] : ends) {
        const style::PropertyId id = style::PropertyIdOf(name);
        if (id == style::kNoProperty || !std::binary_search(params->names.begin(), params->names.end(), id)) return handOver();
      }
    }
    std::vector<std::pair<std::string, std::string>> runningNow;
    for (const style::PropertyId id : params->names) {
      const std::string& name = style::Definition(id).name;
      if (touched.count(name)) return handOver();
      const std::optional<style::Value> value = style->Get(id);
      if (!value) return handOver();
      const std::string text = value->Text();
      if (text.empty()) continue;
      const auto end = ends.find(name);
      if (end != ends.end()) {
        // (A running transition: unchanged when the value is the end it was given, and what was seen of the property is then that value.)
        if (end->second != text) return handOver();
        runningNow.emplace_back(name, text);
        continue;
      }
      const auto before = seenByPseudo->second.find(name);
      if (before == seenByPseudo->second.end() || before->second != text) return handOver();
    }
    for (const auto& [name, text] : runningNow) seenByPseudo->second[name] = text;
    // (What script does at the end of its pass: what is seen of a property no longer asked for is let go, and what was kept for the comparison.)
    std::erase_if(seenByPseudo->second, [&](const auto& entry) {
      const style::PropertyId id = style::PropertyIdOf(entry.first);
      return id == style::kNoProperty || !std::binary_search(params->names.begin(), params->names.end(), id);
    });
    const auto kept = compared.find(element);
    if (kept != compared.end()) {
      kept->second.pseudos.erase(pseudo);
      kept->second.lastParams.erase(pseudo);
    }
    return qe::FromBool(true);
  }
  const auto found = compared.find(element);
  if (found == compared.end() || found->second.serial != element->serial) {
    if (FirstLook(ctx, element, pseudo, style, params)) return qe::FromInt32(2);
    // (The first look: script goes through it, and says what it was given.)
    if (compared.size() > 20000) compared.clear();
    Compared& kept = compared[element];
    if (kept.serial != element->serial) kept = {element->serial, {}, {}, {}};
    kept.lastParams[pseudo] = params;
    kept.handed[pseudo] = params;
    return qe::FromBool(false);
  }
  Compared& kept = found->second;
  const auto before = kept.pseudos.find(pseudo);
  const auto last = kept.lastParams.find(pseudo);
  const bool same = before != kept.pseudos.end() && last != kept.lastParams.end() && last->second == params;
  bool unchanged = same;
  for (size_t i = 0; unchanged && i < params->names.size(); ++i) {
    const style::PropertyId id = params->names[i];
    const std::optional<style::Value> value = style->Get(id);
    if (!value) {
      unchanged = false;
      break;
    }
    const auto was = before->second.find(style::Definition(id).name);
    unchanged = was != before->second.end() && was->second == HashOfValue(*value);
  }
  if (!unchanged) {
    kept.lastParams[pseudo] = params;
    kept.handed[pseudo] = params;
  }
  return qe::FromBool(unchanged);
}

// ---- The animations of an element whose style has not changed them ----

std::string UnquoteName(const std::string& text) {
  if (text.size() >= 2 && (text[0] == '"' || text[0] == '\'')) {
    std::string out;
    for (size_t i = 1; i + 1 < text.size(); ++i) {
      if (text[i] == '\\' && i + 2 < text.size()) ++i;
      out += text[i];
    }
    return out;
  }
  return text;
}

// __solarAnimAnimationsIdle(element, pseudo, trackedNames, stamp): true when there is nothing for the animations of the element (or its pseudo-element) to do: what animation-* says
// comes to the animations it has (by name, in order), and says what it said when they were last given it, and the sheets (`stamp`) are as they were. False is "go through it"
// (and what is found is to be had in hand by __solarAnimAnimationsCommit once it is done).
Value AnimationsIdle(Context& ctx, Value, qe::Args args, Value) {
  static const bool off = std::getenv("SOLAR_ANIM_JS") != nullptr;
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (off || !element || args.size() < 4 || !qe::IsObject(args[2])) return qe::FromBool(false);
  const std::string pseudo = StringArg(ctx, args, 1);
  std::vector<std::string> tracked;
  const uint32_t trackedCount = qe::ToUint32(ctx, qe::Get(ctx, args[2], qe::FromWtf8(ctx, "length")));
  for (uint32_t i = 0; i < trackedCount; ++i) tracked.push_back(qe::ToWtf8(ctx, qe::Get(ctx, args[2], qe::FromWtf8(ctx, std::to_string(i)))));
  NoStyleFlush noFlush;
  const std::shared_ptr<const style::ComputedStyle> style = StillStyleOf(element, pseudo);
  if (!style) return qe::FromBool(false);
  static const char* const kLists[] = {"animation-name", "animation-duration", "animation-timing-function", "animation-delay-start", "animation-delay-end",
                                       "animation-iteration-count", "animation-direction", "animation-fill-mode", "animation-play-state", "animation-composition"};
  static const std::vector<style::PropertyId> ids = [] {
    std::vector<style::PropertyId> out;
    for (const char* name : kLists) out.push_back(style::PropertyIdOf(name));
    return out;
  }();
  for (const style::PropertyId id : ids) {
    if (id == style::kNoProperty) return qe::FromBool(false);
  }
  const std::vector<std::string> names = ListOf(*style, ids[0]);
  std::vector<std::string> entries;
  for (const std::string& raw : names) {
    std::string lower = raw;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower != "none") entries.push_back(UnquoteName(raw));
  }
  if (!entries.empty()) {
    // (An element that is not in the document, or has no box, has no animations.)
    if (!dom::ShadowIncludingRoot(element)->IsDocument()) {
      entries.clear();
    } else {
      const std::optional<bool> box = HasBox(element);
      if (!box) return qe::FromBool(false);
      if (!*box) entries.clear();
    }
  }
  if (entries.empty()) return qe::FromBool(tracked.empty());
  if (entries != tracked) return qe::FromBool(false);
  std::string snapshot;
  for (const style::PropertyId id : ids) {
    const std::optional<style::Value> value = style->Get(id);
    if (!value) return qe::FromBool(false);
    snapshot += value->Text();
    snapshot += '\x1f';
  }
  snapshot += StringArg(ctx, args, 3);
  if (element->rare) {
    const auto seen = element->rare->animationSeen.find(pseudo);
    if (seen != element->rare->animationSeen.end() && seen->second == snapshot) return qe::FromBool(true);
  }
  element->MakeRare().animationPending[pseudo] = std::move(snapshot);
  return qe::FromBool(false);
}

// __solarAnimAnimationsCommit(element, pseudo): script has given the animations what animation-* said when it was last found not to be what they were given.
Value AnimationsCommit(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element || !element->rare || args.size() < 2) return qe::Undefined();
  const std::string pseudo = StringArg(ctx, args, 1);
  const auto pending = element->rare->animationPending.find(pseudo);
  if (pending == element->rare->animationPending.end()) return qe::Undefined();
  element->rare->animationSeen[pseudo] = std::move(pending->second);
  element->rare->animationPending.erase(pending);
  return qe::Undefined();
}

// __solarAnimKeyframes(element, name): the @keyframes rule of the name in the style sheets of the tree the element is in (the rule, or null), or undefined where script is to look for it itself.
Value Keyframes(Context& ctx, Value, qe::Args args, Value) {
  static const bool off = std::getenv("SOLAR_ANIM_JS") != nullptr;
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (off || !element || args.size() < 2) return qe::Undefined();
  dom::Node* top = element;
  while (dom::Node* up = dom::ParentOf(top)) top = up;
  // (The root a node has: a document or a shadow root has style sheets, a tree that is not in either has none.)
  if (!top->IsDocument() && !(top->IsFragment() && static_cast<dom::DocumentFragment*>(top)->isShadowRoot)) return qe::Null();
  bool found = false;
  const CssRule* rule = KeyframesRuleOf(top, StringArg(ctx, args, 1), found);
  if (!found) return qe::Undefined();
  return rule ? qe::FromObject(const_cast<CssRule*>(rule)) : qe::Null();
}

// __solarAnimCompute(element, pseudo, property, text): the computed value the property would have for the element if it were declared as
// the text (em and var() worked out against the element), without what animations give.
Value Compute(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element || args.size() < 4) return qe::Null();
  const std::string pseudo = StringArg(ctx, args, 1), property = StringArg(ctx, args, 2);
  const PropertyDefinition* definition = FindProperty(property);
  if (!definition || IsShorthand(*definition)) return qe::Null();
  NoStyleFlush noFlush;
  const auto& held = element->RareOrEmpty().animatedValues;
  const auto heldAt = held.find(pseudo);
  const AnimatedValues saved = heldAt == held.end() ? AnimatedValues() : heldAt->second;
  SetAnimatedValues(element, pseudo, {{property, StringArg(ctx, args, 3)}}, true);
  const std::string value = ComputedValue(ctx, element, property, pseudo);
  SetAnimatedValues(element, pseudo, saved, true);
  return qe::FromWtf8(ctx, value);
}

// __solarAuthorVersion(): changes when what is declared, or the tree, does.
Value AuthorVersion(Context&, Value, qe::Args, Value) { return qe::FromNumber(static_cast<double>(FlushVersion() % 9007199254740991ULL)); }
// __solarSheetsVersion(): changes when the rules of the style sheets do (not for every change of the tree).
Value SheetsVersionNative(Context&, Value, qe::Args, Value) { return qe::FromNumber(static_cast<double>(SheetsVersion() % 9007199254740991ULL)); }

// __solarAnimOnFlush(function): the function to run before a computed style is read when what is declared has changed.
Value OnFlush(Context& ctx, Value, qe::Args args, Value) {
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (!document || args.empty()) return qe::Undefined();
  document->styleFlush = qe::IsObject(args[0]) ? args[0].as_object() : nullptr;
  document->NoteWrite();
  return qe::Undefined();
}

// __solarAnimRead(element, pseudo, property): the computed value of a property that animations do not touch (animation-name, transition-property...).
Value Read(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element || args.size() < 3) return qe::Null();
  NoStyleFlush noFlush;
  return qe::FromWtf8(ctx, ComputedValue(ctx, element, StringArg(ctx, args, 2), StringArg(ctx, args, 1)));
}

// __solarAnimStarting(element, pseudo, property): the computed value in the starting style (the @starting-style rules in the cascade).
Value Starting(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element || args.size() < 3) return qe::Null();
  // (Where no sheet has @starting-style, an element has no starting style to come from: what script would compare is the style it has, which starts nothing.)
  static const bool oldEngine = std::getenv("SOLAR_STYLE_OLD") != nullptr;
  if (!oldEngine && !style::RuleSet::AnyStarting()) return qe::Null();
  const std::string pseudo = StringArg(ctx, args, 1);
  NoStyleFlush noFlush;
  // (Layout is brought up to date first, as it is made of the styles that are not the starting ones.)
  ComputedValue(ctx, element, "display", pseudo);
  SuppressAnimatedValues(true);
  SetStartingStyleElement(element, pseudo);
  const std::string value = ComputedValue(ctx, element, StringArg(ctx, args, 2), pseudo);
  SetStartingStyleElement(nullptr, "");
  SuppressAnimatedValues(false);
  return qe::FromWtf8(ctx, value);
}

// __solarAnimForget(element): what script read of the element is not what it changes from any more (it has left the document).
void ForgetElement(dom::Element* element);
Value Forget(Context&, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (element) ForgetElement(element);
  return qe::Undefined();
}
void ForgetElement(dom::Element* element) {
  if (element) PendingLooks().erase(element);
  if (element && element->rare) {
    element->rare->lastRead.clear();
    element->rare->transitionSeen.clear();
    element->rare->animationSeen.clear();
    element->rare->animationPending.clear();
  }
  if (element) ComparedValues().erase(element);
}

// __solarAnimLastRead(element, pseudo, property): the computed value that script last read, or null.
Value LastRead(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element || args.size() < 3) return qe::Null();
  const auto& read = element->RareOrEmpty().lastRead;
  const auto byPseudo = read.find(StringArg(ctx, args, 1));
  if (byPseudo == read.end()) return qe::Null();
  const auto value = byPseudo->second.find(StringArg(ctx, args, 2));
  return value == byPseudo->second.end() ? qe::Null() : qe::FromWtf8(ctx, value->second);
}

bool NonZeroTime(const std::string& text) {
  for (char c : text) {
    if (c >= '1' && c <= '9') return true;
  }
  return false;
}

// What of an element (and its pseudo-elements, with `pseudos`) asks for animations or transitions: a bit for each (1 the element, 2 ::before,
// 4 ::after, 8 ::marker).
int AnimationMask(Context& ctx, dom::Element* element, bool pseudos) {
  int mask = 0;
  int pseudoMay = 0;
  const char* names[] = {"", "before", "after", "marker"};
  for (int i = 0; i < (pseudos ? 4 : 1); ++i) {
    const std::string pseudo = names[i];
    // (For the element itself DeclaresAnimation reads the style that is made already, or asks this itself.)
    static const bool eachAlone = std::getenv("SOLAR_PSEUDO_MAY_EACH") != nullptr;
    if (i == 1) {
      // (The pseudo-elements the element can have a style of, asked first: most elements can have none, and what rules with animations there are is not looked
      // for then.)
      static const bool noQuick = std::getenv("SOLAR_PSEUDO_MAY_NO_QUICK") != nullptr;
      const int possible = noQuick ? 14 : PseudoStylesPossible(element);
      pseudoMay = !possible ? 0 : eachAlone ? possible : (MayDeclarePseudoAnimations(element) & possible);
    }
    if (i > 0 && !(pseudoMay & (1 << i))) continue;
    if (i > 0 && eachAlone && !MayDeclareAnimation(element, pseudo)) continue;
    if (i > 0 && !HasPseudoStyle(element, pseudo)) continue;
    if (!DeclaresAnimation(element, pseudo)) continue;
    // (The element's own three values from one look at its style, where that is what ComputedValue reads: the six thousand elements of a page with transitions
    // went through the computed-value path three times each.)
    if (i == 0) {
      static const uint16_t ids[3] = {style::PropertyIdOf("animation-name"), style::PropertyIdOf("transition-duration"), style::PropertyIdOf("transition-delay")};
      static const bool each = std::getenv("SOLAR_ANIM_MASK_EACH") != nullptr || std::getenv("SOLAR_ANIM_MASK_UNMEMO") != nullptr;
      // (What the texts come to is of the style the element has, which it shares with others: found once for each style.)
      if (!each) {
        if (const std::shared_ptr<const style::ComputedStyle> mine = ReadableStyleOfConnected(element, "")) {
          if (mine->asksForAnimation < 0) {
            std::string texts[3];
            if (LonghandTextsOfStyle(*mine, ids, 3, texts)) mine->asksForAnimation = (!texts[0].empty() && texts[0] != "none") || NonZeroTime(texts[1]) || NonZeroTime(texts[2]);
          }
          if (mine->asksForAnimation >= 0) {
            if (mine->asksForAnimation) mask |= 1;
            continue;
          }
        }
      }
      std::string texts[3];
      if (LonghandTextsOfConnected(element, ids, 3, texts)) {
        if ((!texts[0].empty() && texts[0] != "none") || NonZeroTime(texts[1]) || NonZeroTime(texts[2])) mask |= 1;
        continue;
      }
    }
    const std::string name = ComputedValue(ctx, element, "animation-name", pseudo);
    if ((!name.empty() && name != "none") || NonZeroTime(ComputedValue(ctx, element, "transition-duration", pseudo)) ||
        NonZeroTime(ComputedValue(ctx, element, "transition-delay", pseudo))) {
      mask |= 1 << i;
    }
  }
  return mask;
}

// The elements the last walk saw to itself (see FirstSight), with the epochs of their styles, and whether what was kept of their transitions is the engine's now.
struct FirstSeen {
  dom::Element* element;
  uint64_t epoch;
  bool kept;
};
// Whether the style engine tells the transitions which of the elements they watch had their style made again (see style::Engine::Watch). SOLAR_ANIM_NO_WATCH=1: no.
bool WatchOn() {
  static const bool off = std::getenv("SOLAR_ANIM_NO_WATCH") != nullptr;
  return !off;
}

std::vector<FirstSeen>& FirstSeenList() {
  static std::vector<FirstSeen> list;
  return list;
}

// The first look at an element (not its pseudo-elements) that asks for transitions and has no animations, where script would start nothing: what it would keep is kept here, and
// script is told of the element in a list of its own, without going through it. (Most of the elements of a page with transitions are such, and each was a pass of script on the
// first style of the page.) False where script is to look at it as it did.
bool FirstSight(Context& ctx, dom::Element* element, bool& kept, std::optional<bool> knownBox) {
  static const bool off = std::getenv("SOLAR_ANIM_JS") != nullptr || std::getenv("SOLAR_ANIM_FIRST_JS") != nullptr;
  if (off || !dom::ShadowIncludingRoot(element)->IsDocument()) return false;
  const std::shared_ptr<const style::ComputedStyle> style = StillStyleOf(element, "");
  if (!style) return false;
  static const style::PropertyId animationName = style::PropertyIdOf("animation-name");
  if (animationName == style::kNoProperty) return false;
  for (const std::string& raw : ListOf(*style, animationName)) {
    std::string lower = raw;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower != "none") return false;
  }
  const std::shared_ptr<const IdleParams> params = IdleParamsOf(*style);
  if (!params || params->hasCustom) return false;
  kept = false;
  if (params->names.empty()) return true;
  if (!params->hasDisplay) {
    const std::optional<bool> box = knownBox ? knownBox : HasBox(element);
    if (!box) return false;
    if (!*box) return true;
  }
  kept = FirstLook(ctx, element, "", style, params);
  return kept;
}

// What the walk saw of an element the last time: the elements whose styles were not made again since, with nothing around them that changed, are not looked at again (a walk of every element
// of a page for each flush was a tenth of the time of a video page).
// (Kept in 32 bits: equal is all that is asked of them, and 0 is "none" — a value whose low bits are 0 is kept as 1. The records are of every element of a page that has transitions: 104
// bytes each with their 64-bit stamps and the pseudos' half, 8.5 MB on a page of 80000 elements; 56 now.)
inline uint32_t Low32(uint64_t v) { return v == 0 ? 0 : static_cast<uint32_t>(v) == 0 ? 1 : static_cast<uint32_t>(v); }
struct Walked {
  uint32_t subtree = 0, children = 0, childAttr = 0;
  uint32_t stamp = 0, epoch = 0;
};

// `shown`: nothing above the children of `node` has display none (what the walk went down through it had not), so that whether one has a box is a matter of its
// own display.
void CollectCandidates(Context& ctx, dom::Node* node, bool pseudos, Value& out, uint64_t stamp, bool all, bool level, bool shown) {
  const bool forced = all || level;
  static const bool everything = std::getenv("SOLAR_ALL_ANIM_CANDIDATES") != nullptr;
  // What is kept of each element, in one table: the walk, its styles' ask and what was given (three tables were three looks for each element of a page at every flush).
  struct Seen {
    uint32_t epoch = 0;
    int mask = 0;
  };
  struct Given {
    Seen seen;
    uint32_t delivered = 0;
  };
  struct Record {
    Walked walked;
    Given given;  // without pseudos (with them: pseudoRecords, made only where a walk asks for them)
  };
  static std::unordered_map<const dom::Element*, Record> records;
  static std::unordered_map<const dom::Element*, Given> pseudoRecords;
  if (records.size() > 200000) records.clear();
  if (pseudoRecords.size() > 200000) pseudoRecords.clear();
  for (dom::Node* child = node->firstChild; child; child = child->nextSibling) {
    if (!child->IsElement()) continue;
    dom::Element* element = static_cast<dom::Element*>(child);
    const dom::Element::Versions versions = element->VersionsInView();
    Record& entry = records[element];
    Walked& record = entry.walked;
    const uint32_t stampHere = Low32(stamp * 2 + (pseudos ? 1 : 0));
    // (A host is passed over, shadow tree and all, as any other element: what changes in its shadow tree is counted on it (see dom::NoteFlatTreeChange). Every
    // shadow tree of a page was walked at every flush: the thousands of a video page's comments and related videos, a twentieth of its time.)
    static const bool walkHosts = std::getenv("SOLAR_ANIM_WALK_HOSTS") != nullptr;
    if (!forced && !everything && record.stamp == stampHere && record.subtree == versions.subtree && (!walkHosts || !element->Shadow())) continue;
    // (One looked at because its parent's children changed, with nothing in it changed and its style what it was (every style was brought up to date, and the
    // engine tells a change of one to those above: see style::Engine), has nothing new: the five thousand rows of a table of code were each looked at, and their
    // styles brought up to date, for the class of one.)
    static const bool levelAll = std::getenv("SOLAR_ANIM_LEVEL_ALL") != nullptr;
    if (!all && level && !levelAll && !everything && record.stamp == stampHere && record.subtree == versions.subtree && record.epoch != 0 && (!walkHosts || !element->Shadow())) {
      if (const uint64_t known = KnownStyleEpochOfConnected(element); known != 0 && Low32(known) == record.epoch) continue;
    }
    // What an element asks for is a matter of its styles, which are made again with a new epoch: it is looked at again only then (a page that is being built
    // changes at every step, and every step looked at every element of it).
    // (The walk goes down from the document: what it comes to is in the document's tree.)
    const uint64_t fullEpoch = StyleEpochOfConnected(element);
    const uint32_t epoch = Low32(fullEpoch);
    Given& given = pseudos ? pseudoRecords[element] : entry.given;
    Seen& slot = given.seen;
    int mask;
    if (epoch != 0 && slot.epoch == epoch) {
      mask = slot.mask;
    } else {
      mask = AnimationMask(ctx, element, pseudos);
      slot = {epoch, mask};
    }
    if (mask) {
      // (Only what is new, or made again since it was last given: what asks for animations or transitions and has the same style as when it was given has nothing to start, and the ones that
      // have some are kept by the script. Every flush gave back the hundreds of elements of a page that have a transition, and the script looked at each.)
      uint32_t& last = given.delivered;
      if (epoch == 0 || last != epoch || everything) {
        const bool first = last == 0;
        last = epoch;
        bool kept = false;
        static const bool walkUp = std::getenv("SOLAR_ANIM_HASBOX_WALK") != nullptr;
        std::optional<bool> box;
        if (shown && !walkUp) {
          const std::optional<bool> none = DisplayNoneOfConnected(element);
          if (none) box = !*none;
        }
        if (first && epoch != 0 && mask == 1 && !everything && FirstSight(ctx, element, kept, box)) {
          FirstSeenList().push_back({element, fullEpoch, kept});
          // (A change of its style is told from now on, and script does not look at every element it has seen at each flush. Where the engine kept what its
          // transitions change from, script takes it among those it has seen only then: eight thousand cells of a page of code were a pass of script each, on the
          // first style of the page.)
          WatchStyle(element);
          if (kept && WatchOn()) style::Engine::NoteEngineKept(element);
        } else {
          qe::ArrayPush(ctx, out, qe::FromObject(element));
          qe::ArrayPush(ctx, out, qe::FromInt32(mask));
        }
      }
    }
    // (Everything under an element whose style is not what it was is looked at: they are styled by it. The children of an element whose children, or what they are told by, are not what they were are
    // looked at, whatever they are: it is they that the change is of.)
    const bool everythingBelow = all || record.epoch != epoch || record.stamp != stampHere;
    // (Nothing in a shadow tree changed, and nothing it takes from its host, where the host's count and style are what they were: a host looked at because its
    // parent's children changed is not walked again, shadow tree and all.)
    const bool hostSame = !everythingBelow && record.subtree == versions.subtree;
    const bool childrenBelow = everythingBelow || record.children != versions.children || record.childAttr != versions.childAttr;
    record = {versions.subtree, versions.children, versions.childAttr, stampHere, epoch};
    // (Nothing under an element that has no box runs an animation or a transition, and its styles are not made for the sake of this: they are when it has a box again, and its own style is another then.)
    bool below = false;
    if (!everything) {
      const std::optional<bool> none = DisplayNoneOfConnected(element);
      const bool isNone = none ? *none : ComputedValue(ctx, element, "display") == "none";
      if (isNone && !element->Shadow()) continue;
      below = shown && none && !*none;  // (where the engine told it: HasBox goes by the engine's styles)
    }
    // (What is in a shadow tree is below its host in the flat tree, but its walk is of another tree: its boxes are asked of in full.)
    if (element->Shadow() && (walkHosts || !hostSame)) CollectCandidates(ctx, element->Shadow(), pseudos, out, stamp, true, true, false);
    CollectCandidates(ctx, element, pseudos, out, stamp, everythingBelow, childrenBelow, below && !element->Shadow());
  }
}

// __solarAnimCandidates(pseudos): [element, mask, element, mask...] of the elements of the document with something to start.
Value Candidates(Context& ctx, Value, qe::Args args, Value) {
  Value out = qe::NewArray(ctx);
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (!document) return out;
  NoStyleFlush noFlush;
  // (The walk reads the style of every element and changes nothing: what the styles it makes mark is not a change of the view to it. Each was, to the styles asked for
  // after it, which were all looked at again up to the root.)
  static const bool loudCommits = std::getenv("SOLAR_ANIM_LOUD_COMMITS") != nullptr;
  std::optional<style::Engine::QuietCommits> quiet;
  if (!loudCommits) quiet.emplace();
  FirstSeenList().clear();
  if (dom::Element* root = document->DocumentElement()) StyleEpochOfConnected(root);  // (every style brought up to date first: see KnownStyleEpochOfConnected)
  CollectCandidates(ctx, document, args.size() > 0 && qe::ToBoolean(args[0]), out, StyleEnvironmentStamp(document), false, false, true);
  return out;
}

// __solarAnimFirstSeen(): [element, epoch, kept, ...] of the elements the last __solarAnimCandidates saw to itself (see FirstSight): script notes them, and goes through
// them no further. `kept`: what was kept of their transitions, as script keeps it of an element it went through.
Value FirstSeenNative(Context& ctx, Value, qe::Args, Value) {
  Value out = qe::NewArray(ctx);
  for (const FirstSeen& each : FirstSeenList()) {
    qe::ArrayPush(ctx, out, qe::FromObject(each.element));
    qe::ArrayPush(ctx, out, qe::FromNumber(static_cast<double>(each.epoch)));
    qe::ArrayPush(ctx, out, qe::FromBool(each.kept));
  }
  FirstSeenList().clear();
  return out;
}

// __solarAnimEpoch(element): a number that is another when the style of the element has been made again (what a flush looks at again of the elements it has seen to).
Value Epoch(Context&, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  NoStyleFlush noFlush;
  return qe::FromNumber(element ? static_cast<double>(StyleEpochOf(element)) : 0);
}

// __solarAnimWatch(element): the style of the element is watched (see style::Engine::Watch); __solarAnimWatched(): the elements watched whose style was made again since
// the last time it was asked, and __solarAnimRemovals(): the count of nodes taken out of their parents, which is another when an element may have gone.
// (__solarAnimWatched gives [element, kept, ...]: kept where the engine saw to the element alone, which script then takes among those it has seen. And
// __solarAnimForgetGone() forgets what was kept of such elements that are no longer in the document, as script does of those it has seen.)
Value WatchNative(Context&, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (element) {
    NoStyleFlush noFlush;
    WatchStyle(element);
    style::Engine::ClearEngineKept(element);
  }
  return qe::Undefined();
}
Value WatchedNative(Context& ctx, Value, qe::Args, Value) {
  Value out = qe::NewArray(ctx);
  std::vector<dom::Element*> changed;
  style::Engine::TakeWatched(dom::AssociatedDocument(ctx), changed);
  for (dom::Element* element : changed) {
    qe::ArrayPush(ctx, out, qe::FromObject(element));
    qe::ArrayPush(ctx, out, qe::FromBool(style::Engine::EngineKept(element)));
  }
  return out;
}
Value ForgetGoneNative(Context& ctx, Value, qe::Args, Value) {
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (!document) return qe::Undefined();
  std::vector<dom::Element*>& kept = document->animationKept;
  size_t to = 0;
  for (dom::Element* element : kept) {
    if (!style::Engine::EngineKept(element)) continue;  // (script has it among those it has seen)
    if (dom::ShadowIncludingRoot(element)->IsDocument()) {
      kept[to++] = element;
      continue;
    }
    style::Engine::ClearEngineKept(element);
    ForgetElement(element);
  }
  kept.resize(to);
  document->NoteWrite();
  return qe::Undefined();
}
Value RemovalsNative(Context&, Value, qe::Args, Value) { return qe::FromNumber(static_cast<double>(dom::RemovalCount())); }

// __solarAnimPseudoPossible(): whether the style sheets have a rule for ::before, ::after or ::marker.
Value PseudoPossible(Context& ctx, Value, qe::Args, Value) { return qe::FromBool(AuthorSheetsHavePseudoElements(dom::AssociatedDocument(ctx))); }

// __solarAnimOnWake(function): the function to call when something is declared that asks for animations or transitions.
Value OnWake(Context& ctx, Value, qe::Args args, Value) {
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (!document || args.empty()) return qe::Undefined();
  document->animationWake = qe::IsObject(args[0]) ? args[0].as_object() : nullptr;
  document->NoteWrite();
  SetAnimationWake(ctx, document);
  return qe::Undefined();
}

// __solarAnimMentions(): how many declarations of animation-* and transition-* have been parsed; the document is told that style asks
// for animations once there has been one.
Value Mentions(Context& ctx, Value, qe::Args, Value) {
  const uint64_t count = AnimationMentions();
  if (count > 0) {
    if (dom::Document* document = dom::AssociatedDocument(ctx)) document->animationStyleSeen = true;
  }
  return qe::FromNumber(static_cast<double>(count));
}

// __solarAnimExpand(property, text): "longhand \x1f value" records (apart by \x1e) for a shorthand declared with the text; null if it is not
// one or the text is not its value. A longhand gives itself.
Value Expand(Context& ctx, Value, qe::Args args, Value) {
  const std::string name = StringArg(ctx, args, 0);
  const PropertyDefinition* definition = FindProperty(name);
  if (!definition) return qe::Null();
  if (!IsShorthand(*definition)) return qe::FromWtf8(ctx, name + "\x1f" + StringArg(ctx, args, 1));
  std::vector<Longhand> longhands;
  if (!ExpandDeclaration(name, StringArg(ctx, args, 1), longhands)) return qe::Null();
  std::string out;
  for (const Longhand& l : longhands) out += l.name + "\x1f" + l.value + "\x1e";
  return qe::FromWtf8(ctx, out);
}

// __solarAnimPropertyKind(property): 0 not a property, 1 a longhand, 2 a shorthand.
Value Kind(Context& ctx, Value, qe::Args args, Value) {
  const PropertyDefinition* definition = FindProperty(StringArg(ctx, args, 0));
  return qe::FromInt32(!definition ? 0 : IsShorthand(*definition) ? 2 : 1);
}

}  // namespace

void InstallAnimationNatives(Context& ctx) {
  qe::DefineGlobalFunction(ctx, "__solarAnimInterpolate", Interpolate, 4);
  qe::DefineGlobalFunction(ctx, "__solarAnimAdd", Add, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimScale", Scale, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimInterpolable", Interpolable, 1);
  qe::DefineGlobalFunction(ctx, "__solarAnimSet", Set, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimComputed", Computed, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimChanged", Changed, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimRegisterExpansion", RegisterExpansion, 2);
  qe::DefineGlobalFunction(ctx, "__solarAnimTransitionsIdle", TransitionsIdle, 4);
  qe::DefineGlobalFunction(ctx, "__solarAnimAnimationsIdle", AnimationsIdle, 4);
  qe::DefineGlobalFunction(ctx, "__solarAnimAnimationsCommit", AnimationsCommit, 2);
  qe::DefineGlobalFunction(ctx, "__solarAnimKeyframes", Keyframes, 2);
  qe::DefineGlobalFunction(ctx, "__solarAnimSeen", Seen, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimSeenSet", SeenSet, 4);
  qe::DefineGlobalFunction(ctx, "__solarAnimSeenKeep", SeenKeep, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimExpand", Expand, 2);
  qe::DefineGlobalFunction(ctx, "__solarAnimCompute", Compute, 4);
  qe::DefineGlobalFunction(ctx, "__solarAnimOnFlush", OnFlush, 1);
  qe::DefineGlobalFunction(ctx, "__solarAnimRead", Read, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimMentions", Mentions, 0);
  qe::DefineGlobalFunction(ctx, "__solarAnimOnWake", OnWake, 1);
  qe::DefineGlobalFunction(ctx, "__solarAnimCandidates", Candidates, 1);
  qe::DefineGlobalFunction(ctx, "__solarAnimFirstSeen", FirstSeenNative, 0);
  qe::DefineGlobalFunction(ctx, "__solarAnimEpoch", Epoch, 1);
  if (WatchOn()) {
    qe::DefineGlobalFunction(ctx, "__solarAnimWatch", WatchNative, 1);
    qe::DefineGlobalFunction(ctx, "__solarAnimWatched", WatchedNative, 0);
    qe::DefineGlobalFunction(ctx, "__solarAnimRemovals", RemovalsNative, 0);
    qe::DefineGlobalFunction(ctx, "__solarAnimForgetGone", ForgetGoneNative, 0);
  }
  qe::DefineGlobalFunction(ctx, "__solarAnimPseudoPossible", PseudoPossible, 0);
  qe::DefineGlobalFunction(ctx, "__solarAnimLastRead", LastRead, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimStarting", Starting, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimForget", Forget, 1);
  qe::DefineGlobalFunction(ctx, "__solarAuthorVersion", AuthorVersion, 0);
  qe::DefineGlobalFunction(ctx, "__solarSheetsVersion", SheetsVersionNative, 0);
  qe::DefineGlobalFunction(ctx, "__solarAnimPropertyKind", Kind, 1);
}

}  // namespace solar::css
