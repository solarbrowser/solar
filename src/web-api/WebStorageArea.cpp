/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// What the browser and a page's process both do with a storage area (the browser links no script engine).
#include "solar/web-api/WebStorage.h"

#include <algorithm>

namespace solar::webapi {

namespace {

void Put(std::string& out, std::string_view text) {
  const uint32_t size = static_cast<uint32_t>(text.size());
  for (int shift = 0; shift < 32; shift += 8) out += static_cast<char>(size >> shift);
  out += text;
}

bool Take(std::string_view& in, std::string& text) {
  if (in.size() < 4) return false;
  uint32_t size = 0;
  for (int i = 0; i < 4; ++i) size |= static_cast<uint32_t>(static_cast<unsigned char>(in[static_cast<size_t>(i)])) << (8 * i);
  in.remove_prefix(4);
  if (in.size() < size) return false;
  text.assign(in.substr(0, size));
  in.remove_prefix(size);
  return true;
}

}  // namespace

const std::string* WebStorageArea::Get(const std::string& key) const {
  const auto found = values_.find(key);
  return found == values_.end() ? nullptr : &found->second;
}

bool WebStorageArea::Set(const std::string& key, const std::string& value) {
  const auto found = values_.find(key);
  const size_t before = found == values_.end() ? 0 : key.size() + found->second.size();
  if (bytes_ - before + key.size() + value.size() > kQuota) return false;
  bytes_ = bytes_ - before + key.size() + value.size();
  if (found == values_.end()) {
    keys_.push_back(key);
    values_.emplace(key, value);
  } else {
    found->second = value;
  }
  return true;
}

bool WebStorageArea::Remove(const std::string& key) {
  const auto found = values_.find(key);
  if (found == values_.end()) return false;
  bytes_ -= key.size() + found->second.size();
  values_.erase(found);
  keys_.erase(std::find(keys_.begin(), keys_.end(), key));
  return true;
}

void WebStorageArea::Clear() {
  keys_.clear();
  values_.clear();
  bytes_ = 0;
}

std::string WebStorageArea::Encode() const {
  std::string out;
  for (const std::string& key : keys_) {
    Put(out, key);
    Put(out, values_.at(key));
  }
  return out;
}

WebStorageArea WebStorageArea::Decode(std::string_view bytes) {
  WebStorageArea area;
  std::string key, value;
  while (Take(bytes, key) && Take(bytes, value)) area.Set(key, value);
  return area;
}

std::string WebStorageChange::Encode() const {
  std::string out(1, static_cast<char>(op));
  Put(out, key);
  Put(out, value);
  Put(out, url);
  return out;
}

bool WebStorageChange::Decode(std::string_view bytes, WebStorageChange& change) {
  if (bytes.empty() || static_cast<unsigned char>(bytes[0]) > static_cast<unsigned char>(Op::Clear)) return false;
  change.op = static_cast<Op>(bytes[0]);
  bytes.remove_prefix(1);
  return Take(bytes, change.key) && Take(bytes, change.value) && Take(bytes, change.url);
}

void WebStorageChange::ApplyTo(WebStorageArea& area) const {
  if (op == Op::Set) area.Set(key, value);
  else if (op == Op::Remove) area.Remove(key);
  else area.Clear();
}

}  // namespace solar::webapi
