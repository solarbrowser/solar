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
#include <unordered_map>
#include <vector>

#include "quanta/Embed.h"

// localStorage and sessionStorage (src/web-api/js/webstorage.js). What an origin has is kept by the backend: in a window by the browser, which has the disk and tells the other
// pages of a change; in the tests' programs in memory. A page's process holds a copy of each area it has read, so that reading asks no one, and sends its changes without waiting.
namespace solar::webapi {

// One origin's items, in the order they were first set.
class WebStorageArea {
 public:
  // The most the keys and values of an area come to, in bytes.
  static constexpr size_t kQuota = size_t{10} << 20;

  const std::string* Get(const std::string& key) const;
  bool Set(const std::string& key, const std::string& value);  // false: over the quota
  bool Remove(const std::string& key);
  void Clear();
  const std::vector<std::string>& Keys() const { return keys_; }

  std::string Encode() const;
  static WebStorageArea Decode(std::string_view bytes);

 private:
  std::vector<std::string> keys_;
  std::unordered_map<std::string, std::string> values_;
  size_t bytes_ = 0;
};

struct WebStorageChange {
  enum class Op : uint8_t { Set, Remove, Clear } op = Op::Set;
  std::string key, value;
  std::string url;  // of the document that made it
  std::string Encode() const;
  static bool Decode(std::string_view bytes, WebStorageChange& change);
  void ApplyTo(WebStorageArea& area) const;
};

class WebStorageBackend {
 public:
  virtual ~WebStorageBackend() = default;
  virtual WebStorageArea Load(bool session, const std::string& origin) = 0;
  virtual void Change(bool session, const std::string& origin, const WebStorageChange& change) = 0;
};
void SetWebStorageBackend(WebStorageBackend* backend);  // not owned
// Keeps nothing but in this process.
std::unique_ptr<WebStorageBackend> MakeMemoryWebStorage();

// __solarStorage and __solarStorageListen, where there is a backend. A realm that goes is forgotten.
void InstallWebStorageNatives(Quanta::Embed::Realm& realm);
void ForgetWebStorageRealm(Quanta::Embed::Realm* realm);
// A change another page made (the page's thread): the copy takes it and the realms of the origin hear of it.
void ApplyWebStorageChange(bool session, const std::string& origin, const std::string& change);

}  // namespace solar::webapi
