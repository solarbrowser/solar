/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/UiNatives.h"

#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>

#include "solar/gui/Wire.h"

namespace solar::gui {

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::Value;

namespace {

net::ipc::Channel* g_link = nullptr;

Value Send(Context& ctx, Value, qe::Args args, Value) {
  if (!g_link || args.empty()) return qe::Undefined();
  const std::string text = qe::ToWtf8(ctx, args[0]);
  if (text.size() > (size_t{1} << 16)) return qe::Undefined();
  g_link->SendRaw(static_cast<uint8_t>(wire::ToBrowser::UiCommand), text);
  return qe::Undefined();
}

net::ipc::Channel* g_dialogLink = nullptr;

struct Answer {
  bool arrived = false, ok = false;
  std::string text;
};
std::mutex g_mutex;
std::condition_variable g_answered;
std::map<uint32_t, Answer*> g_waiting;  // (under the lock)
bool g_ended = false;
uint32_t g_nextDialog = 1;

// The permission requests that are not answered (the page's thread).
struct Asked {
  qe::Realm* realm;
  std::unique_ptr<qe::Persistent> callback;
};
std::map<uint32_t, Asked> g_asked;

bool SendDialog(uint32_t id, wire::DialogKind kind, const std::string& text, const std::string& value) {
  net::ipc::Writer out;
  out.U32(id);
  out.U8(static_cast<uint8_t>(kind));
  out.String(text.substr(0, wire::kMaxDialogText));
  out.String(value.substr(0, wire::kMaxDialogText));
  return g_dialogLink && g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::Dialog), out.bytes());
}

// Sends and waits, however long the user takes.
bool AskAndWait(wire::DialogKind kind, const std::string& text, const std::string& value, Answer& answer) {
  uint32_t id;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_ended) return false;
    id = g_nextDialog++;
    g_waiting[id] = &answer;
  }
  const bool sent = SendDialog(id, kind, text, value);
  std::unique_lock<std::mutex> lock(g_mutex);
  if (sent) g_answered.wait(lock, [&] { return answer.arrived || g_ended; });
  g_waiting.erase(id);
  return answer.arrived;
}

Value Dialog(Context& ctx, Value, qe::Args args, Value) {
  const int kind = args.size() > 0 ? static_cast<int>(args[0].to_number()) : 0;
  if (kind < 0 || kind > 2) return qe::Null();
  const std::string message = args.size() > 1 ? qe::ToWtf8(ctx, args[1]) : std::string();
  const std::string value = args.size() > 2 ? qe::ToWtf8(ctx, args[2]) : std::string();
  Answer answer;
  if (!AskAndWait(static_cast<wire::DialogKind>(kind), message, value, answer) || !answer.ok) return qe::Null();
  return qe::FromWtf8(ctx, answer.text);
}

Value PermissionState(Context& ctx, Value, qe::Args args, Value) {
  Answer answer;
  if (args.empty() || !AskAndWait(wire::DialogKind::PermissionState, qe::ToWtf8(ctx, args[0]), "", answer)) return qe::FromWtf8(ctx, "prompt");
  return qe::FromWtf8(ctx, answer.text);
}

// Asks something that is answered later: callback(text, ok).
void AskLater(Context& ctx, wire::DialogKind kind, const std::string& text, const Value& callback) {
  uint32_t id;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    id = g_nextDialog++;
  }
  g_asked[id] = Asked{qe::Realm::FromContext(ctx), std::make_unique<qe::Persistent>(ctx, callback)};
  SendDialog(id, kind, text, "");
}

Value PermissionRequest(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() >= 2) AskLater(ctx, wire::DialogKind::Permission, qe::ToWtf8(ctx, args[0]), args[1]);
  return qe::Undefined();
}

Value Position(Context& ctx, Value, qe::Args args, Value) {
  if (!args.empty()) AskLater(ctx, wire::DialogKind::Position, "", args[0]);
  return qe::Undefined();
}

}  // namespace

void InstallDialogNatives(qe::Realm& realm, net::ipc::Channel& link) {
  g_dialogLink = &link;
  Context& ctx = realm.GetContext();
  qe::DefineGlobalFunction(ctx, "__solarDialog", Dialog, 3);
  qe::DefineGlobalFunction(ctx, "__solarPermission", PermissionState, 1);
  qe::DefineGlobalFunction(ctx, "__solarPermissionRequest", PermissionRequest, 2);
  qe::DefineGlobalFunction(ctx, "__solarPosition", Position, 1);
}

bool DeliverDialogReply(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t id = in.U32();
  const bool ok = in.Bool();
  std::string text = in.String(wire::kMaxDialogText);
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto found = g_waiting.find(id);
  if (!in.ok() || found == g_waiting.end()) return false;
  found->second->arrived = true;
  found->second->ok = ok;
  found->second->text = std::move(text);
  g_answered.notify_all();
  return true;
}

void DeliverPermissionReply(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t id = in.U32();
  const bool ok = in.Bool();
  const std::string text = in.String(wire::kMaxDialogText);
  const auto found = g_asked.find(id);
  if (!in.ok() || found == g_asked.end()) return;
  Asked asked = std::move(found->second);
  g_asked.erase(found);
  asked.realm->Run([&] {
    Context& ctx = asked.realm->GetContext();
    const Value argument = qe::FromWtf8(ctx, text);
    const Value arguments[] = {argument, Value(ok)};
    qe::Call(ctx, asked.callback->Get(), qe::Undefined(), arguments);
  });
}

void EndDialogs() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_ended = true;
  g_answered.notify_all();
}

void ForgetDialogRealm(qe::Realm* realm) {
  std::erase_if(g_asked, [realm](const auto& entry) { return entry.second.realm == realm; });
}

void InstallUiNatives(qe::Realm& realm, net::ipc::Channel& link) {
  g_link = &link;
  qe::DefineGlobalFunction(realm.GetContext(), "__solarUiSend", Send, 1);
}

}  // namespace solar::gui
