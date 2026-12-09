/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <atomic>
#include "solar/net/UserAgent.h"

#include <cstdlib>
#include <string>

namespace solar::net {

namespace {

// How each platform names the processors it runs on, which is why they differ below.
#if defined(__x86_64__) || defined(_M_X64)
#define SOLAR_ARCH_X64 1
#elif defined(__aarch64__) || defined(_M_ARM64)
#define SOLAR_ARCH_ARM64 1
#elif defined(__arm__) || defined(_M_ARM)
#define SOLAR_ARCH_ARM32 1
#elif defined(__i386__) || defined(_M_IX86)
#define SOLAR_ARCH_X86 1
#endif

const char* PlatformToken() {
#if defined(_WIN32)
#if defined(SOLAR_ARCH_X64)
  return "Windows NT 10.0; Win64; x64";
#elif defined(SOLAR_ARCH_ARM64)
  return "Windows NT 10.0; Win64; ARM64";
#else
  return "Windows NT 10.0";
#endif
#elif defined(__APPLE__)
  // (As every browser says it on a Mac, whatever the processor and the version: it is frozen.)
  return "Macintosh; Intel Mac OS X 10_15_7";
#else
#if defined(SOLAR_ARCH_X64)
  return "X11; Linux x86_64";
#elif defined(SOLAR_ARCH_ARM64)
  return "X11; Linux aarch64";
#elif defined(SOLAR_ARCH_ARM32)
  return "X11; Linux armv7l";
#elif defined(SOLAR_ARCH_X86)
  return "X11; Linux i686";
#else
  return "X11; Linux";
#endif
#endif
}

}  // namespace

// The major version of Chrome that the page is told Solar is like. Sites that look at the User-Agent (Google's sign-in script answers 403 to one it does not know) look for the engine's name
// (AppleWebKit and Chrome, or Gecko and Firefox) and for a version that is recent; the third part of a version is no longer sent by Chrome, so it is not here.
constexpr int kChromeMajor = 142;

namespace {
std::atomic<bool> g_prefersDark{false};
}  // namespace

void SetPrefersDark(bool dark) { g_prefersDark.store(dark); }
bool PrefersDark() { return g_prefersDark.load(); }

std::string DefaultUserAgent() {
  // SOLAR_USER_AGENT: another, for trying what a site does with it.
  if (const char* given = std::getenv("SOLAR_USER_AGENT")) {
    if (*given) return given;
  }
  // The way Chrome says it, and what Solar is after it as the browsers that are made of Chrome's engine do it (Edge has Edg/, Opera OPR/).
  return std::string("Mozilla/5.0 (") + PlatformToken() + ") AppleWebKit/537.36 (KHTML, like Gecko) Chrome/" + std::to_string(kChromeMajor) + ".0.0.0 Safari/537.36 Solar/1.0";
}

std::string UserAgentFor(const std::string& host) {
  std::string agent = DefaultUserAgent();
  // (web.whatsapp.com answers "update Chrome" to a name it does not know, however it is written.)
  static const char* const kChromeOnly[] = {"web.whatsapp.com"};
  for (const char* only : kChromeOnly) {
    if (host != only) continue;
    if (const size_t at = agent.rfind(" Solar/"); at != std::string::npos) agent.resize(at);
  }
  return agent;
}

std::string BrandsHintFor(const std::string& agent) {
  const auto version = [&](const char* name) {
    const size_t at = agent.find(name);
    if (at == std::string::npos) return std::string();
    const size_t from = at + std::string(name).size();
    return agent.substr(from, agent.find_first_not_of("0123456789", from) - from);
  };
  const std::string chrome = version("Chrome/"), solar = version("Solar/");
  if (chrome.empty()) return {};
  std::string out = "\"Not_A Brand\";v=\"24\", \"Chromium\";v=\"" + chrome + "\"";
  if (!solar.empty()) out += ", \"Solar\";v=\"" + solar + "\"";
  return out;
}

std::optional<std::string> ClientHintValue(const std::string& name, const std::string& agent) {
  const auto version = [&](const char* word) {
    const size_t at = agent.find(word);
    if (at == std::string::npos) return std::string();
    const size_t from = at + std::string(word).size();
    return agent.substr(from, agent.find_first_not_of("0123456789.", from) - from);
  };
  const std::string chrome = version("Chrome/"), solar = version("Solar/");
  if (chrome.empty()) return std::nullopt;
  const std::string full = chrome.find('.') == std::string::npos ? chrome + ".0.0.0" : chrome;
  if (name == "sec-ch-ua-arch") return std::string("\"x86\"");
  if (name == "sec-ch-ua-bitness") return std::string("\"64\"");
  if (name == "sec-ch-ua-full-version") return "\"" + full + "\"";
  if (name == "sec-ch-ua-full-version-list") {
    std::string out = "\"Not_A Brand\";v=\"24.0.0.0\", \"Chromium\";v=\"" + full + "\"";
    if (!solar.empty()) out += ", \"Solar\";v=\"" + (solar.find('.') == std::string::npos ? solar + ".0.0.0" : solar) + "\"";
    return out;
  }
  if (name == "sec-ch-ua-model") return std::string("\"\"");
  if (name == "sec-ch-ua-platform-version") return std::string("\"6.0.0\"");
  if (name == "sec-ch-ua-wow64") return std::string("?0");
  if (name == "sec-ch-ua-form-factors") return std::string("\"Desktop\"");
  if (name == "sec-ch-ua-mobile") return std::string("?0");
  return std::nullopt;
}

const char* PlatformHint() {
#if defined(_WIN32)
  return "\"Windows\"";
#elif defined(__APPLE__)
  return "\"macOS\"";
#else
  return "\"Linux\"";
#endif
}

std::string NavigatorPlatform() {
#if defined(_WIN32)
  return "Win32";
#elif defined(__APPLE__)
  return "MacIntel";
#elif defined(SOLAR_ARCH_X64)
  return "Linux x86_64";
#elif defined(SOLAR_ARCH_ARM64)
  return "Linux aarch64";
#else
  return "Linux";
#endif
}

}  // namespace solar::net
