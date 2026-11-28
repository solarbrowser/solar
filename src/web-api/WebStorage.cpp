/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/web-api/WebStorage.h"

#include <algorithm>
#include <atomic>
#include <map>

namespace solar::webapi {

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::Value;

namespace {

std::atomic<WebStorageBackend*> g_backend{nullptr};

class MemoryStorage final : public WebStorageBackend {
 public:
  WebStorageArea Load(bool session, const std::string& origin) override { return areas_[{session, origin}]; }
  void Change(bool session, const std::string& origin, const WebStorageChange& change) override { change.ApplyTo(areas_[{session, origin}]); }

 private:
  std::map<std::pair<bool, std::string>, WebStorageArea> areas_;
};

// The copies, and who is to hear of a change (the page's thread's).
using AreaKey = std::pair<bool, std::string>;
std::map<AreaKey, WebStorageArea> g_areas;
struct Listener {
  qe::Realm* realm;
  std::string origin;
  std::unique_ptr<qe::Persistent> callback;
};
std::vector<Listener> g_listeners;

WebStorageArea& AreaOf(bool session, const std::string& origin) {
  const auto found = g_areas.find({session, origin});
  if (found != g_areas.end()) return found->second;
  WebStorageBackend* backend = g_backend.load();
  return g_areas.emplace(AreaKey{session, origin}, backend ? backend->Load(session, origin) : WebStorageArea()).first->second;
}

// Tells the realms of the origin, but the one that made the change: callback(session, key, old value, new value, url).
void Tell(bool session, const std::string& origin, const qe::Realm* from, const WebStorageChange& change, const std::optional<std::string>& before) {
  std::vector<std::pair<qe::Realm*, qe::Persistent*>> heard;
  for (const Listener& listener : g_listeners) {
    if (listener.origin == origin && listener.realm != from) heard.emplace_back(listener.realm, listener.callback.get());
  }
  for (const auto& [realm, callback] : heard) {
    realm->Run([&, realm = realm, callback = callback] {
      Context& ctx = realm->GetContext();
      const Value arguments[] = {Value(session),
                                 change.op == WebStorageChange::Op::Clear ? qe::Null() : qe::FromWtf8(ctx, change.key),
                                 before ? qe::FromWtf8(ctx, *before) : qe::Null(),
                                 change.op == WebStorageChange::Op::Set ? qe::FromWtf8(ctx, change.value) : qe::Null(),
                                 qe::FromWtf8(ctx, change.url)};
      qe::Call(ctx, callback->Get(), qe::Undefined(), arguments);
    });
  }
}

// __solarStorage(session, origin, op, a, b, url): 0 length, 1 key(a), 2 getItem(a), 3 setItem(a, b) (false: over the quota), 4 removeItem(a), 5 clear, 6 the keys.
Value Storage(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 6) return qe::Undefined();
  const bool session = args[0].to_boolean();
  const std::string origin = qe::ToWtf8(ctx, args[1]);
  const int op = static_cast<int>(args[2].to_number());
  WebStorageArea& area = AreaOf(session, origin);
  if (op == 0) return Value(static_cast<double>(area.Keys().size()));
  if (op == 1) {
    const double index = args[3].to_number();
    if (!(index >= 0) || index >= static_cast<double>(area.Keys().size())) return qe::Null();
    return qe::FromWtf8(ctx, area.Keys()[static_cast<size_t>(index)]);
  }
  if (op == 6) {
    std::vector<Value> keys;
    keys.reserve(area.Keys().size());
    for (const std::string& key : area.Keys()) keys.push_back(qe::FromWtf8(ctx, key));
    return qe::NewArray(ctx, qe::Args(keys.data(), keys.size()));
  }
  WebStorageChange change;
  if (op != 5) change.key = qe::ToWtf8(ctx, args[3]);
  if (op == 2) {
    const std::string* value = area.Get(change.key);
    return value ? qe::FromWtf8(ctx, *value) : qe::Null();
  }
  change.url = qe::ToWtf8(ctx, args[5]);
  std::optional<std::string> before;
  if (const std::string* value = op == 5 ? nullptr : area.Get(change.key)) before = *value;
  if (op == 3) {
    change.value = qe::ToWtf8(ctx, args[4]);
    if (before && *before == change.value) return Value(true);  // (nothing changes, and nothing is told)
    if (!area.Set(change.key, change.value)) return Value(false);
  } else if (op == 4) {
    change.op = WebStorageChange::Op::Remove;
    if (!area.Remove(change.key)) return Value(true);
  } else {
    change.op = WebStorageChange::Op::Clear;
    if (area.Keys().empty()) return Value(true);
    area.Clear();
  }
  if (WebStorageBackend* backend = g_backend.load()) backend->Change(session, origin, change);
  Tell(session, origin, qe::Realm::FromContext(ctx), change, before);
  return Value(true);
}

// __solarStorageListen(origin, callback)
Value Listen(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 2) return qe::Undefined();
  g_listeners.push_back(Listener{qe::Realm::FromContext(ctx), qe::ToWtf8(ctx, args[0]), std::make_unique<qe::Persistent>(ctx, args[1])});
  return qe::Undefined();
}

}  // namespace

void SetWebStorageBackend(WebStorageBackend* backend) { g_backend.store(backend); }

std::unique_ptr<WebStorageBackend> MakeMemoryWebStorage() { return std::make_unique<MemoryStorage>(); }

void InstallWebStorageNatives(qe::Realm& realm) {
  if (!g_backend.load()) return;
  qe::DefineGlobalFunction(realm.GetContext(), "__solarStorage", Storage, 6);
  qe::DefineGlobalFunction(realm.GetContext(), "__solarStorageListen", Listen, 2);
}

void ForgetWebStorageRealm(qe::Realm* realm) {
  std::erase_if(g_listeners, [realm](const Listener& listener) { return listener.realm == realm; });
}

void ApplyWebStorageChange(bool session, const std::string& origin, const std::string& encoded) {
  WebStorageChange change;
  if (!WebStorageChange::Decode(encoded, change)) return;
  const auto found = g_areas.find({session, origin});
  if (found == g_areas.end()) return;  // (not read yet: it will be read as it is)
  std::optional<std::string> before;
  if (const std::string* value = change.op == WebStorageChange::Op::Clear ? nullptr : found->second.Get(change.key)) before = *value;
  change.ApplyTo(found->second);
  Tell(session, origin, nullptr, change, before);
}

}  // namespace solar::webapi
