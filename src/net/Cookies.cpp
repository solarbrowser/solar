/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/net/Cookies.h"

#include <algorithm>
#include <cstdlib>

#include "solar/net/HttpDate.h"
#include "solar/url/Host.h"
#include "solar/url/PublicSuffix.h"
#include "solar/url/Serializer.h"

namespace solar::net {

namespace {

using SystemClock = std::chrono::system_clock;
using namespace std::chrono_literals;

// RFC 6265bis limits: a cookie's name and value together, and each attribute's value.
constexpr size_t kMaxNameAndValue = 4096;
constexpr size_t kMaxAttributeValue = 1024;
// How far ahead a cookie may expire, however much its header asks.
constexpr auto kMaxLifetime = 400 * 24h;
// How many one registrable domain may keep, and how many the whole jar.
constexpr size_t kMaxPerDomain = 180;
constexpr size_t kMaxTotal = 3000;

bool IsAsciiDigit(char c) { return c >= '0' && c <= '9'; }

char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 0x20) : c; }

std::string Lowered(std::string_view text) {
  std::string out(text);
  for (char& c : out) c = Lower(c);
  return out;
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return Lower(x) == Lower(y); });
}

bool StartsWithIgnoreCase(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() && EqualsIgnoreCase(text.substr(0, prefix.size()), prefix);
}

std::string_view Trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
  return text;
}

// The host `domain` names or sits under, which an IP address never does: only the same address.
bool DomainMatches(std::string_view host, std::string_view domain) {
  if (host == domain) return true;
  if (url::IsIpAddressHost(host) || host.size() <= domain.size()) return false;
  return host.ends_with(domain) && host[host.size() - domain.size() - 1] == '.';
}

bool PathMatches(std::string_view requestPath, std::string_view cookiePath) {
  if (requestPath == cookiePath) return true;
  if (!requestPath.starts_with(cookiePath)) return false;
  return cookiePath.ends_with('/') || requestPath[cookiePath.size()] == '/';
}

// Where a cookie goes when its header names no path: the request's path up to its last slash.
std::string DefaultPath(std::string_view requestPath) {
  if (requestPath.empty() || requestPath.front() != '/') return "/";
  const size_t last = requestPath.rfind('/');
  return last == 0 ? "/" : std::string(requestPath.substr(0, last));
}

bool IsSecureUrl(const url::Url& url) { return url.scheme == "https" || url.scheme == "wss"; }

// Everything a Set-Cookie header says, before it is weighed against the request it answered.
struct ParsedCookie {
  Cookie cookie;
  std::optional<std::string> domain;
  std::optional<std::string> path;
  std::optional<SystemClock::time_point> expires;
  std::optional<int64_t> maxAge;
};

std::optional<ParsedCookie> ParseSetCookie(std::string_view text) {
  for (char c : text) {
    const unsigned char u = static_cast<unsigned char>(c);
    if ((u <= 0x08) || (u >= 0x0A && u <= 0x1F) || u == 0x7F) return std::nullopt;
  }

  const size_t firstSemicolon = text.find(';');
  const std::string_view pair = text.substr(0, firstSemicolon);
  std::string_view attributes = firstSemicolon == std::string_view::npos ? std::string_view() : text.substr(firstSemicolon);

  ParsedCookie parsed;
  const size_t equals = pair.find('=');
  if (equals == std::string_view::npos) {
    parsed.cookie.value = std::string(Trim(pair));
  } else {
    parsed.cookie.name = std::string(Trim(pair.substr(0, equals)));
    parsed.cookie.value = std::string(Trim(pair.substr(equals + 1)));
  }
  if (parsed.cookie.name.empty() && parsed.cookie.value.empty()) return std::nullopt;
  if (parsed.cookie.name.size() + parsed.cookie.value.size() > kMaxNameAndValue) return std::nullopt;

  while (!attributes.empty()) {
    attributes.remove_prefix(1);  // the semicolon
    const size_t next = attributes.find(';');
    const std::string_view attribute = attributes.substr(0, next);
    attributes = next == std::string_view::npos ? std::string_view() : attributes.substr(next);

    const size_t eq = attribute.find('=');
    const std::string_view name = Trim(attribute.substr(0, eq));
    const std::string_view value = eq == std::string_view::npos ? std::string_view() : Trim(attribute.substr(eq + 1));
    if (value.size() > kMaxAttributeValue) continue;

    if (EqualsIgnoreCase(name, "expires")) {
      if (auto date = ParseHttpDate(value)) parsed.expires = *date;
    } else if (EqualsIgnoreCase(name, "max-age")) {
      if (value.empty() || !(IsAsciiDigit(value.front()) || value.front() == '-')) continue;
      const bool negative = value.front() == '-';
      const std::string_view digits = negative ? value.substr(1) : value;
      if (digits.empty() || !std::all_of(digits.begin(), digits.end(), IsAsciiDigit)) continue;
      int64_t seconds = 0;
      for (char c : digits) seconds = std::min<int64_t>(seconds * 10 + (c - '0'), int64_t{1} << 40);  // past any limit, short of overflowing here
      parsed.maxAge = negative ? -seconds : seconds;
    } else if (EqualsIgnoreCase(name, "domain")) {
      std::string_view domain = value;
      if (domain.starts_with('.')) domain.remove_prefix(1);
      if (!domain.empty()) parsed.domain = Lowered(domain);  // an empty one is ignored, and an earlier one stands
    } else if (EqualsIgnoreCase(name, "path")) {
      if (!value.empty() && value.front() == '/') {
        parsed.path = std::string(value);
      } else {
        parsed.path.reset();
      }
    } else if (EqualsIgnoreCase(name, "secure")) {
      parsed.cookie.secure = true;
    } else if (EqualsIgnoreCase(name, "httponly")) {
      parsed.cookie.httpOnly = true;
    } else if (EqualsIgnoreCase(name, "samesite")) {
      if (EqualsIgnoreCase(value, "strict")) parsed.cookie.sameSite = SameSite::Strict;
      else if (EqualsIgnoreCase(value, "lax")) parsed.cookie.sameSite = SameSite::Lax;
      else if (EqualsIgnoreCase(value, "none")) parsed.cookie.sameSite = SameSite::None;
      else parsed.cookie.sameSite = SameSite::Default;
    }
  }
  return parsed;
}

}  // namespace

std::string CookiePartitionOf(const url::Url& top) {
  const std::string host = top.host.value_or("");
  const std::string_view site = url::RegistrableDomain(host);
  return top.scheme + "://" + (site.empty() ? host : std::string(site));
}

CookieJar::CookieJar(Clock clock) : clock_(clock ? std::move(clock) : Clock([] { return std::chrono::system_clock::now(); })) {}

void CookieJar::RemoveExpired(SystemClock::time_point now) {
  std::erase_if(cookies_, [now](const Cookie& c) { return c.expires && *c.expires <= now; });
}

void CookieJar::Store(const url::Url& requestUrl, std::string_view setCookie, const CookieRequest& request) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::optional<ParsedCookie> parsedOr = ParseSetCookie(setCookie);
  if (!parsedOr || !requestUrl.host) return;
  ParsedCookie& parsed = *parsedOr;
  Cookie& cookie = parsed.cookie;
  const std::string& host = *requestUrl.host;
  const auto now = clock_();
  const bool secureRequest = IsSecureUrl(requestUrl);

  // Which host the cookie is for.
  if (parsed.domain) {
    std::string_view suffix = url::PublicSuffix(*parsed.domain);
    const bool isSuffix = !suffix.empty() && suffix.size() == parsed.domain->size();
    if (isSuffix) {
      // A cookie for "com" or "co.uk" would reach every site under it. Only the host that is that
      // name may have one, and then it is for that host alone.
      if (host != *parsed.domain) return;
      parsed.domain.reset();
    }
  }
  if (parsed.domain) {
    if (!DomainMatches(host, *parsed.domain)) return;
    cookie.domain = *parsed.domain;
    cookie.hostOnly = false;
  } else {
    cookie.domain = host;
    cookie.hostOnly = true;
  }
  const std::string requestPath = url::SerializePath(requestUrl);
  cookie.path = parsed.path ? *parsed.path : DefaultPath(requestPath);

  // How long it lasts. Max-Age beats Expires, and neither goes past the limit.
  if (parsed.maxAge) {
    // Cut to the limit before it is added to the time, which a header can make overflow.
    const auto lifetime = std::min<std::chrono::seconds>(std::chrono::seconds(*parsed.maxAge), kMaxLifetime);
    cookie.expires = *parsed.maxAge <= 0 ? SystemClock::time_point::min() : now + lifetime;
  } else if (parsed.expires) {
    cookie.expires = *parsed.expires;
  }
  if (cookie.expires && *cookie.expires > now + kMaxLifetime) cookie.expires = now + kMaxLifetime;

  // What the request may set.
  if (request.script && cookie.httpOnly) return;
  if (cookie.secure && !secureRequest) return;
  if (cookie.sameSite == SameSite::None && !cookie.secure) return;
  if ((cookie.sameSite == SameSite::Strict || cookie.sameSite == SameSite::Lax) && !request.sameSite) return;
  if (StartsWithIgnoreCase(cookie.name, "__Secure-") && !(cookie.secure && secureRequest)) return;
  if (StartsWithIgnoreCase(cookie.name, "__Host-") && !(cookie.secure && secureRequest && cookie.hostOnly && cookie.path == "/")) return;
  if (cookie.name.empty() && (StartsWithIgnoreCase(cookie.value, "__Secure-") || StartsWithIgnoreCase(cookie.value, "__Host-"))) return;

  RemoveExpired(now);
  // A page that is not secure must not overwrite a secure cookie, which could not have come from it.
  if (!secureRequest) {
    for (const Cookie& old : cookies_) {
      if (old.secure && old.partition == cookie.partition && old.name == cookie.name && (DomainMatches(cookie.domain, old.domain) || DomainMatches(old.domain, cookie.domain)) &&
          PathMatches(cookie.path, old.path)) {
        return;
      }
    }
  }

  cookie.created = now;
  cookie.lastAccessed = now;
  cookie.partition = request.partition;
  auto same = std::find_if(cookies_.begin(), cookies_.end(),
                           [&](const Cookie& c) { return c.name == cookie.name && c.domain == cookie.domain && c.path == cookie.path && c.partition == cookie.partition; });
  if (same != cookies_.end()) {
    if (request.script && same->httpOnly) return;
    cookie.created = same->created;  // it is the old cookie, changed
    if (cookie.expires || same->expires) ++version_;
    if (cookie.expires && *cookie.expires <= now) {
      cookies_.erase(same);
      return;
    }
    *same = std::move(cookie);
    return;
  }
  if (cookie.expires && *cookie.expires <= now) return;
  if (cookie.expires) ++version_;
  cookies_.push_back(std::move(cookie));
  Evict(cookies_.back().domain);
}

// Over a limit the cookie that was used longest ago goes first.
void CookieJar::Evict(const std::string& domain) {
  const auto oldest = [this](const auto& belongs) {
    auto victim = cookies_.end();
    for (auto it = cookies_.begin(); it != cookies_.end(); ++it) {
      if (belongs(*it) && (victim == cookies_.end() || it->lastAccessed < victim->lastAccessed)) victim = it;
    }
    return victim;
  };
  const auto siteOf = [](const std::string& host) {
    const std::string_view site = url::RegistrableDomain(host);
    return site.empty() ? host : std::string(site);
  };

  const std::string site = siteOf(domain);
  while (static_cast<size_t>(std::count_if(cookies_.begin(), cookies_.end(), [&](const Cookie& c) { return siteOf(c.domain) == site; })) > kMaxPerDomain) {
    cookies_.erase(oldest([&](const Cookie& c) { return siteOf(c.domain) == site; }));
  }
  while (cookies_.size() > kMaxTotal) cookies_.erase(oldest([](const Cookie&) { return true; }));
}

std::vector<Cookie> CookieJar::Matching(const url::Url& requestUrl, const CookieRequest& request) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<Cookie> matches;
  if (!requestUrl.host) return matches;
  const std::string& host = *requestUrl.host;
  const std::string path = url::SerializePath(requestUrl);
  const bool secureRequest = IsSecureUrl(requestUrl);
  const auto now = clock_();
  RemoveExpired(now);

  for (Cookie& cookie : cookies_) {
    if (cookie.partition != request.partition) continue;
    if (cookie.hostOnly ? host != cookie.domain : !DomainMatches(host, cookie.domain)) continue;
    if (!PathMatches(path, cookie.path)) continue;
    if (cookie.secure && !secureRequest) continue;
    if (request.script && cookie.httpOnly) continue;
    // A cookie that does not say is held to Lax, so a cross-site request carries it only when it is
    // a navigation: the user went there, rather than a page sending the browser.
    if (!request.sameSite) {
      const bool lax = cookie.sameSite == SameSite::Lax || cookie.sameSite == SameSite::Default;
      if (cookie.sameSite == SameSite::Strict) continue;
      if (lax && !request.topLevelNavigation) continue;
    }
    cookie.lastAccessed = now;
    matches.push_back(cookie);
  }
  // Longer paths first, then the older cookie; the sort is stable, so the jar's own order breaks ties.
  std::stable_sort(matches.begin(), matches.end(), [](const Cookie& a, const Cookie& b) {
    if (a.path.size() != b.path.size()) return a.path.size() > b.path.size();
    return a.created < b.created;
  });
  return matches;
}

std::string CookieJar::HeaderFor(const url::Url& requestUrl, const CookieRequest& request) {
  std::string header;
  for (const Cookie& cookie : Matching(requestUrl, request)) {
    if (!header.empty()) header += "; ";
    header += cookie.name.empty() ? cookie.value : cookie.name + "=" + cookie.value;
  }
  return header;
}

// A line for each cookie, its fields apart by tabs (which no field holds: a cookie with a control character is refused as it comes).
std::string CookieJar::Save() const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto now = clock_();
  const auto seconds = [](SystemClock::time_point at) { return std::to_string(std::chrono::duration_cast<std::chrono::seconds>(at.time_since_epoch()).count()); };
  std::string out;
  for (const Cookie& c : cookies_) {
    if (!c.expires || *c.expires <= now) continue;
    const std::string fields[] = {c.name, c.value, c.domain, c.path, seconds(*c.expires), seconds(c.created),
                                  std::string{c.hostOnly ? '1' : '0', c.secure ? '1' : '0', c.httpOnly ? '1' : '0', static_cast<char>('0' + static_cast<int>(c.sameSite))}, c.partition};
    // (A tab inside a value is one a header may carry: such a cookie is not kept.)
    bool plain = true;
    for (const std::string& field : fields) plain = plain && field.find_first_of("\t\n") == std::string::npos;
    if (!plain) continue;
    for (const std::string& field : fields) out += field + "\t";
    out.back() = '\n';
  }
  return out;
}

void CookieJar::Load(std::string_view saved) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto now = clock_();
  while (!saved.empty()) {
    const size_t end = saved.find('\n');
    std::string_view line = saved.substr(0, end);
    saved = end == std::string_view::npos ? std::string_view() : saved.substr(end + 1);
    std::vector<std::string_view> fields;
    for (size_t tab; (tab = line.find('\t')) != std::string_view::npos; line.remove_prefix(tab + 1)) fields.push_back(line.substr(0, tab));
    fields.push_back(line);
    if ((fields.size() != 7 && fields.size() != 8) || fields[6].size() != 4) continue;
    const auto time = [](std::string_view text) { return SystemClock::time_point(std::chrono::seconds(std::strtoll(std::string(text).c_str(), nullptr, 10))); };
    Cookie cookie;
    cookie.name = fields[0];
    cookie.value = fields[1];
    cookie.domain = fields[2];
    cookie.path = fields[3];
    cookie.expires = time(fields[4]);
    cookie.created = time(fields[5]);
    cookie.lastAccessed = now;
    cookie.hostOnly = fields[6][0] == '1';
    cookie.secure = fields[6][1] == '1';
    cookie.httpOnly = fields[6][2] == '1';
    if (fields.size() == 8) cookie.partition = std::string(fields[7]);
    cookie.sameSite = static_cast<SameSite>(std::clamp(fields[6][3] - '0', 0, 3));
    if (*cookie.expires > now && !cookie.domain.empty() && cookies_.size() < kMaxTotal) cookies_.push_back(std::move(cookie));
  }
}

}  // namespace solar::net
