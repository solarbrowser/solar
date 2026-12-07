/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/Chrome.h"
#include "solar/gui/Settings.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "solar/web/Scripts.h"

namespace solar::gui {

// Where a page says {{icon:name}}, the icon is put.
static std::string ExpandIcons(std::string text) {
  for (size_t at = 0; (at = text.find("{{icon:", at)) != std::string::npos;) {
    const size_t end = text.find("}}", at);
    if (end == std::string::npos) break;
    const std::string name = text.substr(at + 7, end - at - 7);
    std::string svg;
    for (const Icon* icon = kIcons; icon->name; ++icon) {
      if (name == icon->name) svg = icon->svg;
    }
    text.replace(at, end + 2 - at, svg);
    at += svg.size();
  }
  return text;
}

static std::string Joined(const char* const* pieces) {
  std::string text;
  for (const char* const* piece = pieces; *piece; ++piece) text += *piece;
  return text;
}

// What About says, in the page of its own and in the settings: {{include:about}}, with the logo in it as a data: address.
static std::string ExpandAbout(std::string text) {
  const size_t at = text.find("{{include:about}}");
  if (at == std::string::npos) return text;
  text.replace(at, std::strlen("{{include:about}}"), Joined(solar::web::kScriptAboutContent));
  const std::string svg = Joined(solar::web::kScriptSolarLogo);
  static const char* const kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string address = "data:image/svg+xml;base64,";
  for (size_t i = 0; i < svg.size(); i += 3) {
    const size_t left = svg.size() - i;
    const unsigned a = static_cast<unsigned char>(svg[i]), b = left > 1 ? static_cast<unsigned char>(svg[i + 1]) : 0, c = left > 2 ? static_cast<unsigned char>(svg[i + 2]) : 0;
    const unsigned bits = a << 16 | b << 8 | c;
    address += kDigits[bits >> 18];
    address += kDigits[bits >> 12 & 63];
    address += left > 1 ? kDigits[bits >> 6 & 63] : '=';
    address += left > 2 ? kDigits[bits & 63] : '=';
  }
  const size_t logo = text.find("{{logo}}");
  if (logo != std::string::npos) text.replace(logo, std::strlen("{{logo}}"), address);
  return text;
}

// The two layouts of the interface share a style and a script: {{include:css}} and {{include:js}}.
static std::string ExpandInterface(std::string text) {
  for (const auto& [name, pieces] : {std::pair<const char*, const char* const*>{"{{include:css}}", solar::web::kScriptUiCommonCss}, {"{{include:js}}", solar::web::kScriptUiCommonJs}, {"{{include:menu}}", solar::web::kScriptUiMenu}, {"{{include:design}}", solar::web::kScriptUiDesign}}) {
    const size_t at = text.find(name);
    if (at != std::string::npos) text.replace(at, std::strlen(name), Joined(pieces));
  }
  return ExpandIcons(text);
}

// The user's file of that name where there is one (in the folder of the settings), the browser's own otherwise.
static std::string Own(const char* name, const char* const* builtIn) {
  if (Settings::Instance().Get("customUi") == "on") {
    std::ifstream in(std::filesystem::path(Settings::UserInterfaceDirectory()) / name, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!text.empty()) return text;
  }
  return Joined(builtIn);
}

void ExportInterface() {
  const std::filesystem::path folder = Settings::UserInterfaceDirectory();
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  for (const auto& [name, pieces] : {std::pair<const char*, const char* const*>{"chrome.html", solar::web::kScriptChromeUi}, {"sidetabs.html", solar::web::kScriptSideTabsUi},
                                     {"sidebar.html", solar::web::kScriptSidebarUi}, {"newtab.html", solar::web::kScriptNewTab}}) {
    // (What the user has changed is not written over.)
    if (!std::filesystem::exists(folder / name, error)) std::ofstream(folder / name, std::ios::binary) << Joined(pieces);
  }
}

std::string ChromeDocument() { return ExpandInterface(Own("chrome.html", solar::web::kScriptChromeUi)); }

std::string SideTabsDocument() { return ExpandInterface(Own("sidetabs.html", solar::web::kScriptSideTabsUi)); }

std::string SidebarDocument() { return ExpandInterface(Own("sidebar.html", solar::web::kScriptSidebarUi)); }

bool IsInterfaceAddress(const std::string& address) { return address == kChromeAddress || address == kSideTabsAddress || address == kSidebarAddress; }

std::string NewTabDocument() { return ExpandIcons(Own("newtab.html", solar::web::kScriptNewTab)); }

std::string SettingsDocument() {
  std::string text = Joined(solar::web::kScriptSettingsPage);
  const size_t at = text.find("{{include:design}}");
  if (at != std::string::npos) text.replace(at, std::strlen("{{include:design}}"), Joined(solar::web::kScriptUiDesign));
  return ExpandIcons(ExpandAbout(text));
}

std::string DownloadsDocument() { return ExpandIcons(Joined(solar::web::kScriptDownloadsPage)); }

std::string TaskManagerDocument() { return ExpandIcons(Joined(solar::web::kScriptTaskManagerPage)); }

std::string AddressFromInput(const std::string& input, const std::string& searchAddress) {
  size_t first = 0, last = input.size();
  while (first < last && std::isspace(static_cast<unsigned char>(input[first]))) ++first;
  while (last > first && std::isspace(static_cast<unsigned char>(input[last - 1]))) --last;
  const std::string text = input.substr(first, last - first);
  if (text.empty()) return "";
  const auto startsWith = [&](const char* prefix) {
    const std::string p = prefix;
    return text.size() >= p.size() && std::equal(p.begin(), p.end(), text.begin(), [](char a, char b) { return a == std::tolower(static_cast<unsigned char>(b)); });
  };
  if (startsWith("http://") || startsWith("https://") || startsWith("file://") || startsWith("about:") || startsWith("data:") || startsWith("solar://")) return text;
  const bool spaces = text.find(' ') != std::string::npos;
  if (!spaces) {
    const std::string host = text.substr(0, text.find_first_of("/?#"));
    const bool local = host == "localhost" || host.rfind("localhost:", 0) == 0;
    const bool address = host.find('.') != std::string::npos || host.find(':') != std::string::npos;
    if (local) return "http://" + text;
    if (address) {
      // (A number with dots, or a name with a dot in it: an address; a plain word is a search.)
      const bool digits = std::all_of(host.begin(), host.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) || c == '.' || c == ':'; });
      return (digits ? "http://" : "https://") + text;
    }
  }
  std::string query;
  for (unsigned char c : text) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') query += static_cast<char>(c);
    else if (c == ' ') query += '+';
    else {
      static const char* hex = "0123456789ABCDEF";
      query += '%';
      query += hex[c >> 4];
      query += hex[c & 15];
    }
  }
  return searchAddress + query;
}

}  // namespace solar::gui
