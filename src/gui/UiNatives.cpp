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
#include <vector>

#include "solar/gui/Wire.h"
#include "solar/web/FetchBindingsInternal.h"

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

// The picks that are not answered, with the files as they come in (the page's thread).
struct PickedFile {
  std::string name, type, bytes;
  uint64_t changed = 0;
};
struct Picking {
  qe::Realm* realm;
  std::unique_ptr<qe::Persistent> callback;
  std::vector<PickedFile> files;
};
std::map<uint32_t, Picking> g_picking;
std::function<void(int, int, const std::function<Value(Context&)>&)> g_drop;

Value FilesOf(Context& ctx, std::vector<PickedFile>& picked) {
  std::vector<Value> files;
  for (PickedFile& file : picked) files.push_back(qe::FromObject(web::NewFile(ctx, std::move(file.bytes), file.name, file.type, static_cast<int64_t>(file.changed))));
  return qe::NewArray(ctx, files);
}

Value PickFiles(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 3) return qe::Undefined();
  const std::string accept = qe::ToWtf8(ctx, args[0]);
  uint32_t id;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    id = g_nextDialog++;
  }
  g_picking[id] = Picking{qe::Realm::FromContext(ctx), std::make_unique<qe::Persistent>(ctx, args[2]), {}};
  SendDialog(id, wire::DialogKind::PickFiles, accept, qe::ToBoolean(args[1]) ? "multiple" : "");
  return qe::Undefined();
}

Value ClipboardWrite(Context& ctx, Value, qe::Args args, Value) {
  if (g_dialogLink && !args.empty()) {
    const std::string text = qe::ToWtf8(ctx, args[0]);
    if (text.size() <= wire::kMaxClipboard) g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::Clipboard), text);
  }
  return qe::Undefined();
}

void SendOpenWindow(net::ipc::Channel& link, const std::string& address, const std::string& method, const std::string& body, const std::string& type, bool activate) {
  if (address.size() > (size_t{1} << 16) || body.size() > wire::kMaxNavigationBody) return;
  net::ipc::Writer out;
  out.String(address);
  out.String(method);
  out.String(body);
  out.String(type);
  out.U8(activate ? 1 : 0);
  link.SendRaw(static_cast<uint8_t>(wire::ToBrowser::OpenWindow), out.bytes());
}

// __solarOpenWindow(address, method, body, type): the body is a text or a Blob.
Value Open(Context& ctx, Value, qe::Args args, Value) {
  if (!g_dialogLink || args.empty()) return qe::Undefined();
  const std::string address = qe::ToWtf8(ctx, args[0]);
  const std::string method = args.size() > 1 ? qe::ToWtf8(ctx, args[1]) : "GET";
  std::string body, type = args.size() > 3 ? qe::ToWtf8(ctx, args[3]) : std::string();
  if (args.size() > 2 && !qe::IsUndefined(args[2])) {
    const web::JsBlob* blob = Quanta::DOMObject::Cast<web::JsBlob>(args[2]);
    body = blob ? std::string(blob->Bytes()) : qe::ToWtf8(ctx, args[2]);
  }
  SendOpenWindow(*g_dialogLink, address, method, body, type, true);
  return qe::Undefined();
}

// The windows' listeners (__solarWindowListen), and the realm each opened window is talked to from (the page's thread).
std::map<qe::Realm*, std::unique_ptr<qe::Persistent>> g_windowListeners;
std::map<uint32_t, qe::Realm*> g_openedFrom;
qe::Realm* g_topWindow = nullptr;

Value WindowOpen(Context& ctx, Value, qe::Args args, Value) {
  Answer answer;
  const std::string address = args.size() > 0 ? qe::ToWtf8(ctx, args[0]) : std::string();
  const std::string origin = args.size() > 1 ? qe::ToWtf8(ctx, args[1]) : std::string();
  if (!AskAndWait(wire::DialogKind::OpenOpener, address, origin, answer) || !answer.ok) return Value(0.0);
  const uint32_t tab = static_cast<uint32_t>(std::strtoul(answer.text.c_str(), nullptr, 10));
  if (tab) g_openedFrom[tab] = qe::Realm::FromContext(ctx);
  return Value(static_cast<double>(tab));
}

Value Opener(Context&, Value, qe::Args, Value) {
  Answer answer;
  if (!AskAndWait(wire::DialogKind::Opener, "", "", answer)) return Value(0.0);
  return Value(static_cast<double>(std::strtoul(answer.text.c_str(), nullptr, 10)));
}

Value WindowAct(Context& ctx, Value, qe::Args args, Value) {
  if (!g_dialogLink || args.size() < 2) return qe::Undefined();
  net::ipc::Writer out;
  out.U32(static_cast<uint32_t>(args[0].to_number()));
  out.U8(static_cast<uint8_t>(args[1].to_number()));
  const std::string a = args.size() > 2 ? qe::ToWtf8(ctx, args[2]) : std::string();
  const std::string b = args.size() > 3 ? qe::ToWtf8(ctx, args[3]) : std::string();
  if (a.size() > wire::kMaxClipboard) return qe::Undefined();
  out.String(a);
  out.String(b);
  g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::WindowOp), out.bytes());
  return qe::Undefined();
}

// __solarWindowListen(listener, top): listener(kind, tab, origin, data, wanted).
Value WindowListen(Context& ctx, Value, qe::Args args, Value) {
  if (args.empty()) return qe::Undefined();
  qe::Realm* realm = qe::Realm::FromContext(ctx);
  g_windowListeners[realm] = std::make_unique<qe::Persistent>(ctx, args[0]);
  if (args.size() > 1 && qe::ToBoolean(args[1])) g_topWindow = realm;
  return qe::Undefined();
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

Value ClipboardRead(Context& ctx, Value, qe::Args args, Value) {
  if (!args.empty()) AskLater(ctx, wire::DialogKind::ClipboardRead, "", args[0]);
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
  qe::DefineGlobalFunction(ctx, "__solarPickFiles", PickFiles, 3);
  qe::DefineGlobalFunction(ctx, "__solarClipboardWrite", ClipboardWrite, 1);
  qe::DefineGlobalFunction(ctx, "__solarClipboardRead", ClipboardRead, 1);
  qe::DefineGlobalFunction(ctx, "__solarOpenWindow", Open, 4);
  qe::DefineGlobalFunction(ctx, "__solarWindowOpen", WindowOpen, 2);
  qe::DefineGlobalFunction(ctx, "__solarWindowOpener", Opener, 0);
  qe::DefineGlobalFunction(ctx, "__solarWindowAct", WindowAct, 4);
  qe::DefineGlobalFunction(ctx, "__solarWindowListen", WindowListen, 2);
}

void OpenWindow(net::ipc::Channel& link, const std::string& address, bool activate) { SendOpenWindow(link, address, "GET", "", "", activate); }

bool DeliverDialogReply(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t id = in.U32();
  const bool ok = in.Bool();
  std::string text = in.String(wire::kMaxClipboard);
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
  const std::string text = in.String(wire::kMaxClipboard);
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

void DeliverPicked(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t id = in.U32();
  const uint8_t part = in.U8();
  // (The id 0 is what was dropped on the page: nothing asked for it.)
  if (in.ok() && id == 0 && part == static_cast<uint8_t>(wire::PickedPart::File)) g_picking.try_emplace(0, Picking{nullptr, nullptr, {}});
  const auto found = g_picking.find(id);
  if (!in.ok() || found == g_picking.end()) return;
  if (part == static_cast<uint8_t>(wire::PickedPart::File)) {
    PickedFile file;
    file.name = in.String(size_t{1} << 16);
    file.type = in.String(size_t{1} << 10);
    file.changed = in.U64();
    if (in.ok()) found->second.files.push_back(std::move(file));
    return;
  }
  if (part == static_cast<uint8_t>(wire::PickedPart::Bytes)) {
    const std::string piece = in.String(wire::kPickedPiece);
    if (in.ok() && !found->second.files.empty()) found->second.files.back().bytes += piece;
    return;
  }
  const bool any = in.Bool();
  const int x = in.I32(), y = in.I32();
  Picking picking = std::move(found->second);
  g_picking.erase(found);
  if (id == 0) {
    if (in.ok() && any && g_drop) g_drop(x, y, [&](Context& ctx) { return FilesOf(ctx, picking.files); });
    return;
  }
  picking.realm->Run([&] {
    Context& ctx = picking.realm->GetContext();
    const Value answer = in.ok() && any ? FilesOf(ctx, picking.files) : qe::Null();
    const Value arguments[] = {answer};
    qe::Call(ctx, picking.callback->Get(), qe::Undefined(), arguments);
  });
}

void DeliverWindowEvent(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint8_t kind = in.U8();
  const uint32_t tab = in.U32();
  const std::string origin = in.String(1 << 16);
  const std::string data = in.String(wire::kMaxClipboard);
  const std::string wanted = in.String(1 << 16);
  if (!in.ok()) return;
  const auto from = g_openedFrom.find(tab);
  const auto listener = g_windowListeners.find(from != g_openedFrom.end() ? from->second : g_topWindow);
  if (listener == g_windowListeners.end()) return;
  qe::Realm* realm = listener->first;
  realm->Run([&] {
    Context& ctx = realm->GetContext();
    const Value arguments[] = {Value(static_cast<double>(kind)), Value(static_cast<double>(tab)), qe::FromWtf8(ctx, origin), qe::FromWtf8(ctx, data), qe::FromWtf8(ctx, wanted)};
    qe::Call(ctx, listener->second->Get(), qe::Undefined(), arguments);
  });
}

void SetDropHandler(std::function<void(int, int, const std::function<Value(Context&)>&)> handler) { g_drop = std::move(handler); }

void EndDialogs() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_ended = true;
  g_answered.notify_all();
}

void ForgetDialogRealm(qe::Realm* realm) {
  std::erase_if(g_asked, [realm](const auto& entry) { return entry.second.realm == realm; });
  std::erase_if(g_picking, [realm](const auto& entry) { return entry.second.realm == realm; });
  g_windowListeners.erase(realm);
  std::erase_if(g_openedFrom, [realm](const auto& entry) { return entry.second == realm; });
  if (g_topWindow == realm) g_topWindow = nullptr;
}

void InstallUiNatives(qe::Realm& realm, net::ipc::Channel& link) {
  g_link = &link;
  qe::DefineGlobalFunction(realm.GetContext(), "__solarUiSend", Send, 1);
}

}  // namespace solar::gui
