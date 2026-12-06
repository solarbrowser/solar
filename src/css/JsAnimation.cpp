/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <unordered_map>
#include <chrono>
// The natives under Web Animations (Animation, KeyframeEffect, CSS animations and transitions), which is written in script over them.
#include "solar/css/Animation.h"
#include "solar/css/Cssom.h"
#include "solar/css/Shorthands.h"
#include "solar/css/Style.h"
#include "solar/dom/NodeBindingsInternal.h"
#include "solar/style/Computed.h"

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
};
std::unordered_map<const dom::Element*, Compared>& ComparedValues() {
  static std::unordered_map<const dom::Element*, Compared> compared;
  return compared;
}

uint64_t HashOfValue(const style::Value& value) {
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
    default: mix(std::hash<std::string>()(value.Text())); break;
  }
  return h;
}

// __solarAnimChanged(element, pseudo, properties): those of the properties that are not what they were at the last call (all of them the first time), and what was kept
// is theirs from here. Without properties, what was kept is let go. (An element with "transition: all" has five hundred of them, nearly all as they were at every change of
// its style: each was two calls from the script.)
Value Changed(Context& ctx, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (!element || args.size() < 2) return qe::Null();
  const std::string pseudo = StringArg(ctx, args, 1);
  auto& compared = ComparedValues();
  if (args.size() < 3 || !qe::IsObject(args[2])) {
    const auto at = compared.find(element);
    if (at != compared.end()) at->second.pseudos.erase(pseudo);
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
Value Forget(Context&, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  if (element && element->rare) element->rare->lastRead.clear();
  if (element) ComparedValues().erase(element);
  return qe::Undefined();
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
  const char* names[] = {"", "before", "after", "marker"};
  for (int i = 0; i < (pseudos ? 4 : 1); ++i) {
    const std::string pseudo = names[i];
    if (!MayDeclareAnimation(element, pseudo)) continue;
    if (i > 0 && !HasPseudoStyle(element, pseudo)) continue;
    if (!DeclaresAnimation(element, pseudo)) continue;
    const std::string name = ComputedValue(ctx, element, "animation-name", pseudo);
    if ((!name.empty() && name != "none") || NonZeroTime(ComputedValue(ctx, element, "transition-duration", pseudo)) ||
        NonZeroTime(ComputedValue(ctx, element, "transition-delay", pseudo))) {
      mask |= 1 << i;
    }
  }
  return mask;
}

// What the walk saw of an element the last time: the elements whose styles were not made again since, with nothing around them that changed, are not looked at again (a walk of every element
// of a page for each flush was a tenth of the time of a video page).
struct Walked {
  uint32_t subtree = 0, children = 0, childAttr = 0;
  uint64_t stamp = 0, epoch = 0;
};

void CollectCandidates(Context& ctx, dom::Node* node, bool pseudos, Value& out, uint64_t stamp, bool all, bool level) {
  const bool forced = all || level;
  static const bool everything = std::getenv("SOLAR_ALL_ANIM_CANDIDATES") != nullptr;
  static std::unordered_map<const dom::Element*, Walked> walked;
  if (walked.size() > 200000) walked.clear();
  for (dom::Node* child = node->firstChild; child; child = child->nextSibling) {
    if (!child->IsElement()) continue;
    dom::Element* element = static_cast<dom::Element*>(child);
    const dom::Element::Versions versions = element->VersionsInView();
    Walked& record = walked[element];
    const uint64_t stampHere = stamp * 2 + (pseudos ? 1 : 0);
    if (!forced && !everything && record.stamp == stampHere && record.subtree == versions.subtree && !element->shadowRoot) continue;
    // What an element asks for is a matter of its styles, which are made again with a new epoch: it is looked at again only then (a page that is being built
    // changes at every step, and every step looked at every element of it).
    struct Seen {
      uint64_t epoch = 0;
      int mask = 0;
    };
    static std::unordered_map<const dom::Element*, std::pair<Seen, Seen>> seen;
    if (seen.size() > 200000) seen.clear();
    const uint64_t epoch = StyleEpochOf(element);
    Seen& slot = pseudos ? seen[element].second : seen[element].first;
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
      static std::unordered_map<const dom::Element*, std::pair<uint64_t, uint64_t>> delivered;
      if (delivered.size() > 200000) delivered.clear();
      uint64_t& last = pseudos ? delivered[element].second : delivered[element].first;
      if (epoch == 0 || last != epoch || everything) {
        last = epoch;
        qe::ArrayPush(ctx, out, qe::FromObject(element));
        qe::ArrayPush(ctx, out, qe::FromInt32(mask));
      }
    }
    // (Everything under an element whose style is not what it was is looked at: they are styled by it. The children of an element whose children, or what they are told by, are not what they were are
    // looked at, whatever they are: it is they that the change is of.)
    const bool everythingBelow = all || record.epoch != epoch || record.stamp != stampHere;
    const bool childrenBelow = everythingBelow || record.children != versions.children || record.childAttr != versions.childAttr;
    record = {versions.subtree, versions.children, versions.childAttr, stampHere, epoch};
    // (Nothing under an element that has no box runs an animation or a transition, and its styles are not made for the sake of this: they are when it has a box again, and its own style is another then.)
    if (!everything && ComputedValue(ctx, element, "display") == "none" && !element->shadowRoot) continue;
    if (element->shadowRoot) CollectCandidates(ctx, element->shadowRoot, pseudos, out, stamp, true, true);
    CollectCandidates(ctx, element, pseudos, out, stamp, everythingBelow, childrenBelow);
  }
}

// __solarAnimCandidates(pseudos): [element, mask, element, mask...] of the elements of the document with something to start.
Value Candidates(Context& ctx, Value, qe::Args args, Value) {
  Value out = qe::NewArray(ctx);
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (!document) return out;
  NoStyleFlush noFlush;
  CollectCandidates(ctx, document, args.size() > 0 && qe::ToBoolean(args[0]), out, StyleEnvironmentStamp(document), false, false);
  return out;
}

// __solarAnimEpoch(element): a number that is another when the style of the element has been made again (what a flush looks at again of the elements it has seen to).
Value Epoch(Context&, Value, qe::Args args, Value) {
  dom::Element* element = args.size() > 0 ? DOMObject::Cast<dom::Element>(args[0]) : nullptr;
  NoStyleFlush noFlush;
  return qe::FromNumber(element ? static_cast<double>(StyleEpochOf(element)) : 0);
}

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
  qe::DefineGlobalFunction(ctx, "__solarAnimExpand", Expand, 2);
  qe::DefineGlobalFunction(ctx, "__solarAnimCompute", Compute, 4);
  qe::DefineGlobalFunction(ctx, "__solarAnimOnFlush", OnFlush, 1);
  qe::DefineGlobalFunction(ctx, "__solarAnimRead", Read, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimMentions", Mentions, 0);
  qe::DefineGlobalFunction(ctx, "__solarAnimOnWake", OnWake, 1);
  qe::DefineGlobalFunction(ctx, "__solarAnimCandidates", Candidates, 1);
  qe::DefineGlobalFunction(ctx, "__solarAnimEpoch", Epoch, 1);
  qe::DefineGlobalFunction(ctx, "__solarAnimPseudoPossible", PseudoPossible, 0);
  qe::DefineGlobalFunction(ctx, "__solarAnimLastRead", LastRead, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimStarting", Starting, 3);
  qe::DefineGlobalFunction(ctx, "__solarAnimForget", Forget, 1);
  qe::DefineGlobalFunction(ctx, "__solarAuthorVersion", AuthorVersion, 0);
  qe::DefineGlobalFunction(ctx, "__solarSheetsVersion", SheetsVersionNative, 0);
  qe::DefineGlobalFunction(ctx, "__solarAnimPropertyKind", Kind, 1);
}

}  // namespace solar::css
