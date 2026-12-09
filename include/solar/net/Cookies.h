/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "solar/url/Url.h"

namespace solar::net {

enum class SameSite { Default, None, Lax, Strict };

struct Cookie {
  std::string name;  // empty for a cookie that came as a bare value
  std::string value;
  std::string domain;  // lower case, without a leading dot
  std::string path;
  std::optional<std::chrono::system_clock::time_point> expires;  // none for a session cookie
  std::chrono::system_clock::time_point created;
  std::chrono::system_clock::time_point lastAccessed;
  bool hostOnly = false;  // sent only to the host that set it, not to its subdomains
  bool secure = false;
  bool httpOnly = false;
  SameSite sameSite = SameSite::Default;
  // Empty for a cookie of the site the user is on. A cookie a frame of another site set is kept under the site of the page at the top and goes back only there: the frame
  // of a service (a challenge, an embed) is not the same visitor in every page it is embedded in.
  std::string partition;
};

// What a request is, as far as which cookies it may carry.
struct CookieRequest {
  // Its URL and everything it was redirected through are same-site with the page that made it.
  bool sameSite = true;
  // It loads a page in the top-level browsing context, so a Lax cookie may go along cross-site.
  bool topLevelNavigation = false;
  // A script asks (document.cookie): HttpOnly cookies are not its to read, set or replace.
  bool script = false;
  // The site (scheme and registrable domain) of the page at the top when this request is made by a frame of another site; empty otherwise.
  std::string partition;
};

// The cookies a browser keeps (RFC 6265bis): what Set-Cookie headers give it and what it puts in
// Cookie headers. In memory; Save and Load keep them over a restart. Any thread.
// What a cookie of a frame is kept under: the scheme and registrable domain of the page at the top.
std::string CookiePartitionOf(const url::Url& top);

class CookieJar {
 public:
  using Clock = std::function<std::chrono::system_clock::time_point()>;

  // `clock` is for tests; the system's by default.
  explicit CookieJar(Clock clock = nullptr);

  // `setCookie` came in a response to a request for `url`. A cookie that the rules refuse, a
  // malformed one, one that has already expired and the like change nothing but what they delete.
  void Store(const url::Url& url, std::string_view setCookie, const CookieRequest& request);

  // The cookies a request for `url` carries, in the order they go in the header.
  std::vector<Cookie> Matching(const url::Url& url, const CookieRequest& request);
  // The Cookie header's value for those, empty if there are none.
  std::string HeaderFor(const url::Url& url, const CookieRequest& request);

  // The cookies that outlast the browser (those with a time they end), as bytes for a file, and back. A session cookie is not among them.
  std::string Save() const;
  void Load(std::string_view saved);
  // Forgets every cookie (the user asks for it).
  void Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    cookies_.clear();
    ++version_;
  }
  // Grows with every change of what Save would give.
  uint64_t version() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return version_;
  }
  size_t size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cookies_.size();
  }

 private:
  void RemoveExpired(std::chrono::system_clock::time_point now);
  void Evict(const std::string& domain);

  Clock clock_;
  mutable std::mutex mutex_;
  uint64_t version_ = 0;
  std::vector<Cookie> cookies_;  // oldest first
};

}  // namespace solar::net
