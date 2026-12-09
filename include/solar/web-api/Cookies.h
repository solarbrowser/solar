/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <memory>
#include <string>

#include "quanta/Embed.h"

#include "solar/net/Cookies.h"

// document.cookie and cookieStore (src/web-api/js/cookies.js): the cookies are the network's, where its requests take them from. A page asks for those a script may see (no
// HttpOnly ones) through the backend: in a window it is the browser that is asked, in the tests' programs the jar of their own client.
namespace solar::webapi {

class CookieBackend {
 public:
  virtual ~CookieBackend() = default;
  // "a=1; b=2" for the document at `url`; `sameSite` where it is of the same site as the page it is in; `partition` is the site of the page at the top where the document is a frame of another site (see net::Cookie), else empty.
  virtual std::string Get(const std::string& url, bool sameSite, const std::string& partition) = 0;
  // A line as a Set-Cookie header has it, set by a script of the document at `url`.
  virtual void Set(const std::string& url, const std::string& line, bool sameSite, const std::string& partition) = 0;
};
void SetCookieBackend(CookieBackend* backend);  // not owned
// The backend of a jar that is in this process.
std::unique_ptr<CookieBackend> MakeJarCookies(std::shared_ptr<net::CookieJar> jar);

// __solarCookie(url, line or null to read, url of the page at the top), where there is a backend.
void InstallCookieNatives(Quanta::Embed::Realm& realm);

}  // namespace solar::webapi
