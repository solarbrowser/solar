/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <string>

#include "solar/dom/NodeBindingsInternal.h"
#include "solar/html/Frames.h"

// What the program does to a page when the user acts on it: a press or a release of the mouse, a click, text typed into a control. Each
// is a call into the window's script (JsForms.cpp), which makes the event, fires it and does what the element does when no script stops it.
namespace solar::html {

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::Object;
using Quanta::Value;

namespace {

Value CallHelper(dom::Document* document, const char* name, Value* arguments, size_t count) {
  if (!document || !document->context) return qe::Undefined();
  Context& ctx = *document->context;
  // (Script reads and writes the tree as it is, not as it was committed.)
  dom::CommittedViewSuspend suspend;
  Object* holder = dom::RealmHolder(ctx);
  if (!holder) return qe::Undefined();
  Value function = qe::Get(ctx, qe::FromObject(holder), name);
  if (!qe::IsCallable(function)) return qe::Undefined();
  Value result = qe::Call(ctx, function, qe::Undefined(), qe::Args(arguments, count));
  if (qe::HasException(ctx)) {
    ctx.clear_exception();
    return qe::Undefined();
  }
  return result;
}

double g_screenX = 0, g_screenY = 0, g_movementX = 0, g_movementY = 0;

}  // namespace

void SetPointerScreenPosition(double x, double y) {
  static bool seen = false;
  g_movementX = seen ? x - g_screenX : 0;
  g_movementY = seen ? y - g_screenY : 0;
  g_screenX = x;
  g_screenY = y;
  seen = true;
}

bool DispatchPointer(dom::Document* document, dom::Element* target, const char* type, double x, double y, int button, int buttons) {
  if (!document || !document->context || !target) return true;
  Context& ctx = *document->context;
  Value arguments[] = {qe::FromObject(target), qe::FromUtf8(ctx, type), qe::FromNumber(x), qe::FromNumber(y), qe::FromNumber(button), qe::FromNumber(buttons), qe::FromNumber(g_screenX), qe::FromNumber(g_screenY), qe::FromNumber(g_movementX), qe::FromNumber(g_movementY)};
  const Value result = CallHelper(document, "pointer", arguments, 10);
  return qe::IsUndefined(result) ? true : qe::ToBoolean(result);
}

bool DispatchLocked(dom::Document* document, const char* type, double x, double y, int button, int buttons, double movementX, double movementY) {
  if (!document || !document->context) return true;
  Context& ctx = *document->context;
  Value arguments[] = {qe::FromUtf8(ctx, type), qe::FromNumber(x), qe::FromNumber(y), qe::FromNumber(button), qe::FromNumber(buttons), qe::FromNumber(movementX), qe::FromNumber(movementY)};
  const Value result = CallHelper(document, "locked", arguments, 7);
  return qe::IsUndefined(result) ? true : qe::ToBoolean(result);
}

bool DispatchKey(dom::Document* document, dom::Element* target, const char* type, const std::string& key, const std::string& code, int keyCode, bool repeat, int modifiers) {
  if (!document || !document->context || !target) return true;
  Context& ctx = *document->context;
  Value arguments[] = {qe::FromObject(target), qe::FromUtf8(ctx, type), qe::FromUtf8(ctx, key), qe::FromUtf8(ctx, code), qe::FromNumber(keyCode), qe::FromBool(repeat), qe::FromNumber(modifiers)};
  const Value result = CallHelper(document, "key", arguments, 7);
  return qe::IsUndefined(result) ? true : qe::ToBoolean(result);
}

void DispatchHover(dom::Document* document, dom::Element* from, dom::Element* to, double x, double y) {
  if (!document || !document->context) return;
  Value arguments[] = {from ? qe::FromObject(from) : qe::Null(), to ? qe::FromObject(to) : qe::Null(), qe::FromNumber(x), qe::FromNumber(y), qe::FromNumber(g_screenX), qe::FromNumber(g_screenY), qe::FromNumber(g_movementX), qe::FromNumber(g_movementY)};
  CallHelper(document, "hover", arguments, 8);
}

bool DispatchClick(dom::Document* document, dom::Element* target, double x, double y, int button) {
  if (!document || !document->context || !target) return true;
  Value arguments[] = {qe::FromObject(target), qe::FromNumber(x), qe::FromNumber(y), qe::FromNumber(button), qe::FromNumber(g_screenX), qe::FromNumber(g_screenY)};
  const Value result = CallHelper(document, "click", arguments, 6);
  return qe::IsUndefined(result) ? true : qe::ToBoolean(result);
}

bool TypeInto(dom::Document* document, dom::Element* target, const std::string& text, const char* kind) {
  if (!document || !document->context || !target) return false;
  Context& ctx = *document->context;
  Value arguments[] = {qe::FromObject(target), qe::FromUtf8(ctx, text), qe::FromUtf8(ctx, kind)};
  const Value result = CallHelper(document, "input", arguments, 3);
  return !qe::IsUndefined(result) && qe::ToBoolean(result);
}

bool ReadControl(dom::Element* element, ControlView& out) {
  // What the control shows as it was committed: no script is asked, so this can be done away from the thread script runs on.
  const dom::ControlState* state = element ? element->ControlInView() : nullptr;
  if (!state) return false;
  out.kind = state->kind;
  out.type = state->type;
  out.value = state->value;
  out.placeholder = state->placeholder;
  out.label = state->label;
  out.checked = state->checked;
  out.indeterminate = state->indeterminate;
  out.disabled = state->disabled;
  out.readOnly = state->readOnly;
  out.start = state->start;
  out.end = state->end;
  out.rows = state->rows;
  out.top = state->top;
  out.multiple = state->multiple;
  out.fraction = state->fraction;
  out.options.clear();
  for (const dom::ControlState::Option& o : state->options) out.options.push_back({o.label, o.selected, o.disabled, o.group, o.indented});
  return true;
}

// Whether the element is :valid, :invalid, :in-range or :out-of-range: the script that keeps the controls works it out.
bool ValidityQuery(const dom::Element* element, int which) {
  dom::Document* document = element ? element->nodeDocument : nullptr;
  if (!document || !document->context) return false;
  Value arguments[] = {qe::FromObject(const_cast<dom::Element*>(element)), qe::FromNumber(which)};
  const Value result = CallHelper(document, "validity", arguments, 2);
  return !qe::IsUndefined(result) && qe::ToBoolean(result);
}

// One state for all the controls that are alike (a page's buttons are mostly the same few: a "Reply", a "Share", a vote), as each is held as a const one.
static std::shared_ptr<const dom::ControlState> SharedControlState(std::shared_ptr<dom::ControlState> state) {
  static std::unordered_map<std::string, std::shared_ptr<const dom::ControlState>> shared;
  std::string key;
  const auto add = [&](const std::string& text) { key.append(std::to_string(text.size())).push_back(':'); key.append(text); };
  add(state->kind); add(state->type); add(state->value); add(state->placeholder); add(state->label);
  key.push_back(static_cast<char>('0' + state->checked + 2 * state->indeterminate + 4 * state->disabled + 8 * state->readOnly + 16 * state->multiple));
  for (const size_t n : {state->start, state->end, state->rows, state->top}) add(std::to_string(n));
  char fraction[32];
  std::snprintf(fraction, sizeof fraction, "%a", state->fraction);
  add(fraction);
  for (const dom::ControlState::Option& o : state->options) {
    add(o.label);
    key.push_back(static_cast<char>('0' + o.selected + 2 * o.disabled + 4 * o.group + 8 * o.indented));
  }
  if (shared.size() > 4096) std::erase_if(shared, [](const auto& each) { return each.second.use_count() == 1; });
  auto [slot, fresh] = shared.try_emplace(std::move(key));
  if (fresh) slot->second = std::move(state);
  return slot->second;
}

void RefreshControls(dom::Document* document) {
  if (!document || !document->context) return;
  Context& ctx = *document->context;
  // (As many as there were: one the script makes dirty again while it is asked waits for the next time.)
  for (size_t left = dom::DirtyControlCount(); left > 0; --left) {
    dom::Element* element = dom::TakeDirtyControl(document);
    if (!element) break;
    // A button's state is its type and whether it is disabled: worked out here as formMeta does it (a page of thousands of buttons called script for each, the
    // most of the time of its first frame after its layout).
    static const bool buttonsInScript = std::getenv("SOLAR_BUTTON_META_JS") != nullptr;
    if (!buttonsInScript && !dom::InCommittedView() && element->IsHtml("button")) {
      auto state = std::make_shared<dom::ControlState>();
      state->kind = "button";
      const dom::Attr* type = element->FindAttribute("", "type");
      std::string t = type ? type->Value() : std::string();
      for (char& c : t) c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
      state->type = t == "button" || t == "reset" ? t : "submit";
      // (Disabled: by its attribute, or by a disabled fieldset it is in, but not in that fieldset's first legend.)
      bool disabled = element->FindAttribute("", "disabled") != nullptr;
      for (dom::Node* up = element->parentNode; up && !disabled; up = up->parentNode) {
        if (!up->IsElement() || !static_cast<dom::Element*>(up)->IsHtml("fieldset") || !static_cast<dom::Element*>(up)->FindAttribute("", "disabled")) continue;
        dom::Node* legend = up->firstChild;
        while (legend && !(legend->IsElement() && static_cast<dom::Element*>(legend)->IsHtml("legend"))) legend = legend->nextSibling;
        bool inLegend = false;
        for (dom::Node* n = element->parentNode; legend && n && n != up; n = n->parentNode) inLegend = inLegend || n == legend;
        disabled = !inLegend;
      }
      state->disabled = disabled;
      element->MakeRare().control = SharedControlState(std::move(state));
      dom::MarkPending(element, dom::kPendingControl);
      continue;
    }
    Value arguments[] = {qe::FromObject(element)};
    const Value meta = CallHelper(document, "formMeta", arguments, 1);
    if (!qe::IsObject(meta)) {
      if (element->rare) element->rare->control.reset();
      dom::MarkPending(element, dom::kPendingControl);
      continue;
    }
    const auto text = [&](const char* name) { Value v = qe::Get(ctx, meta, name); return qe::IsString(v) ? qe::ToWtf8(ctx, v) : std::string(); };
    const auto flag = [&](const char* name) { return qe::ToBoolean(qe::Get(ctx, meta, name)); };
    const auto number = [&](const char* name) { Value v = qe::Get(ctx, meta, name); return qe::IsNumber(v) ? static_cast<size_t>(qe::ToNumber(ctx, v)) : size_t(0); };
    auto state = std::make_shared<dom::ControlState>();
    state->kind = text("kind");
    state->type = text("type");
    state->value = text("value");
    state->placeholder = text("placeholder");
    state->label = text("label");
    state->checked = flag("checked");
    state->indeterminate = flag("indeterminate");
    state->disabled = flag("disabled");
    state->readOnly = flag("readonly");
    state->start = number("start");
    state->end = number("end");
    state->rows = std::max<size_t>(1, number("rows"));
    state->top = number("top");
    state->multiple = flag("multiple");
    {
      Value f = qe::Get(ctx, meta, "fraction");
      state->fraction = qe::IsNumber(f) ? qe::ToNumber(ctx, f) : 0;
    }
    {
      // The options come as one text: a record for each, its flags (1 selected, 2 disabled, 4 a group's heading) and its label, set apart by control characters.
      const std::string packed = text("options");
      size_t at = 0;
      while (at < packed.size()) {
        size_t end = packed.find('\x1e', at);
        if (end == std::string::npos) end = packed.size();
        const std::string record = packed.substr(at, end - at);
        const size_t split = record.find('\x1f');
        if (split != std::string::npos) {
          const int flags = std::atoi(record.substr(0, split).c_str());
          state->options.push_back({record.substr(split + 1), (flags & 1) != 0, (flags & 2) != 0, (flags & 4) != 0, (flags & 8) != 0});
        }
        at = end + 1;
      }
    }
    element->MakeRare().control = SharedControlState(std::move(state));
    dom::MarkPending(element, dom::kPendingControl);
  }
}

bool ChooseOption(dom::Document* document, dom::Element* select, size_t index, int mode) {
  if (!document || !document->context || !select) return false;
  Value arguments[] = {qe::FromObject(select), qe::FromNumber(static_cast<double>(index)), qe::FromNumber(mode)};
  const Value result = CallHelper(document, "choose", arguments, 3);
  return !qe::IsUndefined(result) && qe::ToBoolean(result);
}

void SetListTop(dom::Document* document, dom::Element* select, size_t top) {
  if (!document || !document->context || !select) return;
  Value arguments[] = {qe::FromObject(select), qe::FromNumber(static_cast<double>(top))};
  CallHelper(document, "listTop", arguments, 2);
}

bool FocusNext(dom::Document* document, bool backwards) {
  if (!document || !document->context) return false;
  Value arguments[] = {qe::FromBool(backwards)};
  const Value result = CallHelper(document, "tab", arguments, 1);
  return !qe::IsUndefined(result) && qe::ToBoolean(result);
}

bool SetRange(dom::Document* document, dom::Element* target, double fraction, bool final) {
  if (!document || !document->context || !target) return false;
  Value arguments[] = {qe::FromObject(target), qe::FromNumber(fraction), qe::FromBool(final)};
  const Value result = CallHelper(document, "range", arguments, 3);
  return !qe::IsUndefined(result) && qe::ToBoolean(result);
}

bool StepControl(dom::Document* document, dom::Element* target, int direction) {
  if (!document || !document->context || !target) return false;
  Value arguments[] = {qe::FromObject(target), qe::FromNumber(direction)};
  const Value result = CallHelper(document, "step", arguments, 2);
  return !qe::IsUndefined(result) && qe::ToBoolean(result);
}

bool MoveInRadioGroup(dom::Document* document, dom::Element* target, int direction) {
  if (!document || !document->context || !target) return false;
  Value arguments[] = {qe::FromObject(target), qe::FromNumber(direction)};
  const Value result = CallHelper(document, "radio", arguments, 2);
  return !qe::IsUndefined(result) && qe::ToBoolean(result);
}

bool HistoryStep(dom::Document* document, int delta) {
  if (!document || !document->context) return false;
  Value arguments[] = {qe::FromNumber(delta)};
  const Value result = CallHelper(document, "historyGo", arguments, 1);
  return !qe::IsUndefined(result) && qe::ToBoolean(result);
}

void SelectText(dom::Document* document, dom::Node* anchor, uint32_t anchorOffset, dom::Node* focus, uint32_t focusOffset) {
  if (!document || !document->context || !anchor || !focus) return;
  Value arguments[] = {qe::FromObject(anchor), qe::FromNumber(anchorOffset), qe::FromObject(focus), qe::FromNumber(focusOffset)};
  CallHelper(document, "selectText", arguments, 4);
}

void SelectContents(dom::Document* document, dom::Element* element) {
  if (!document || !document->context || !element) return;
  Value arguments[] = {qe::FromObject(element)};
  CallHelper(document, "selectBlock", arguments, 1);
}

void ClearSelection(dom::Document* document) {
  if (!document || !document->context) return;
  CallHelper(document, "clearSelection", nullptr, 0);
}

std::string DispatchDrag(dom::Document* document, const char* phase, dom::Element* target, double x, double y, const Quanta::Value* extra) {
  if (!document || !document->context) return std::string();
  Context& ctx = *document->context;
  Value arguments[] = {qe::FromUtf8(ctx, phase), target ? qe::FromObject(target) : qe::Null(), qe::FromNumber(x), qe::FromNumber(y), extra ? *extra : qe::Undefined()};
  const Value result = CallHelper(document, "drag", arguments, 5);
  return qe::IsString(result) ? qe::ToWtf8(ctx, result) : std::string();
}

std::string DispatchDrag(dom::Document* document, const char* phase, dom::Element* target, double x, double y, const std::string& extra) {
  if (!document || !document->context) return std::string();
  const Value text = qe::FromWtf8(*document->context, extra);
  return DispatchDrag(document, phase, target, x, y, &text);
}

std::optional<std::string> DispatchClipboard(dom::Document* document, dom::Element* target, const char* type, const std::string& text) {
  if (!document || !document->context) return std::nullopt;
  Context& ctx = *document->context;
  Value arguments[] = {target ? qe::FromObject(target) : qe::Null(), qe::FromUtf8(ctx, type), qe::FromUtf8(ctx, text)};
  const Value result = CallHelper(document, "clipboard", arguments, 3);
  if (!qe::IsString(result)) return std::nullopt;
  return qe::ToWtf8(ctx, result);
}

std::string SelectedText(dom::Document* document) {
  if (!document || !document->context) return "";
  const Value result = CallHelper(document, "selectedText", nullptr, 0);
  return qe::IsString(result) ? qe::ToWtf8(*document->context, result) : std::string();
}

bool DispatchWheel(dom::Document* document, dom::Element* target, double x, double y, double dx, double dy) {
  if (!document || !document->context || !target) return true;
  Value arguments[] = {qe::FromObject(target), qe::FromNumber(x), qe::FromNumber(y), qe::FromNumber(dx), qe::FromNumber(dy)};
  const Value result = CallHelper(document, "wheel", arguments, 5);
  return qe::IsUndefined(result) ? true : qe::ToBoolean(result);
}

void SetCaret(dom::Document* document, dom::Element* target, size_t start, size_t end) {
  if (!document || !document->context || !target) return;
  Value arguments[] = {qe::FromObject(target), qe::FromNumber(static_cast<double>(start)), qe::FromNumber(static_cast<double>(end))};
  CallHelper(document, "caret", arguments, 3);
}

void NoteElementScrolled(dom::Element* element) {
  dom::Document* document = element ? element->nodeDocument : nullptr;
  if (!document || !document->context) return;
  Context& ctx = *document->context;
  const Value note = qe::Get(ctx, qe::FromObject(ctx.get_global_object()), "__solarElementScrolled");
  if (!qe::IsCallable(note)) return;
  Value argument = dom::NodeValue(element);
  qe::Call(ctx, note, qe::Undefined(), qe::Args(&argument, 1));
}

void FireChange(dom::Document* document, dom::Element* target) {
  if (!document || !document->context || !target) return;
  Value arguments[] = {qe::FromObject(target)};
  CallHelper(document, "change", arguments, 1);
}

}  // namespace solar::html
