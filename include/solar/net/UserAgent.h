/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <optional>
#include <string>

namespace solar::net {

// The User-Agent a client sends when it has not been given one, and what a page's `navigator.userAgent` says (the two are the same). It is shaped as Chrome's is (a site that looks at the
// User-Agent looks for the engine's name, and Google's sign-in script is refused to one it does not know), with Solar's name at its end: Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36
// (KHTML, like Gecko) Chrome/142.0.0.0 Safari/537.36 Solar/1.0. The part in parentheses is the system the build was made for. SOLAR_USER_AGENT sets another.
std::string DefaultUserAgent();
// The same for a request to (or a page of) `host`: a few sites refuse a Chrome that says any other name after it, and are told the Chrome part only.
std::string UserAgentFor(const std::string& host);
// What the User-Agent says as the Sec-CH-UA client hints have it (the brands are the ones navigator.userAgentData lists): empty for one that does not say Chrome.
std::string BrandsHintFor(const std::string& agent);
// The value of a client hint a server asked for with Accept-CH or Critical-CH (the name in lower case), as navigator.userAgentData tells it to a script; none for a hint Solar does not give.
std::optional<std::string> ClientHintValue(const std::string& name, const std::string& agent);
// The system as Sec-CH-UA-Platform names it.
const char* PlatformHint();
// What a browser takes for a document.
// (No image/avif here, nor where pictures are asked for or chosen: Skia as it is built decodes none, and a server that is told it may sends it.)
inline constexpr const char* kDocumentAccept = "text/html,application/xhtml+xml,application/xml;q=0.9,image/webp,image/apng,*/*;q=0.8";
// What `navigator.languages` says, as Accept-Language.
inline constexpr const char* kAcceptLanguage = "en-US,en;q=0.9";
// What `navigator.platform` says: Win32, MacIntel or Linux x86_64.
std::string NavigatorPlatform();
// The colour scheme the user wants (what prefers-color-scheme says to the pages), sent to https servers as Sec-CH-Prefers-Color-Scheme. A site that draws its theme on the server (YouTube) reads it;
// without it the page came light while matchMedia said dark, and YouTube took the difference for a toggle of the system's theme and reloaded the page with themeRefresh=1.
void SetPrefersDark(bool dark);
bool PrefersDark();

}  // namespace solar::net
