/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/Settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

#include "solar/gui/Chrome.h"
#include "solar/url/Parser.h"
#include "solar/url/Serializer.h"

namespace solar::gui {

namespace {

const std::map<std::string, std::string>& Defaults() {
  static const std::map<std::string, std::string> defaults = {
      {"theme", "system"},      // system, light, dark
      {"palette", ""},           // the name of a theme of the themes' file; empty: the colours of the light or dark theme itself
      {"search", "duckduckgo"},  // the id of a search engine
      {"start", ""},             // an address; empty: the page of a new tab
      {"tabs", "top"},           // top: the tabs along the top of the window; bottom: along its bottom; side: in a column at its side; sidebar: the column has the buttons and the address as well
      {"tabSide", "left"},       // which side the column is at
      {"design", ""},            // what the editor of the interface made (JSON, read by the interface itself)
      {"customUi", "on"},        // on: the user's own style sheet and interface files are used
      {"downloads", ""},         // the folder files are kept in; empty: the system's folder of downloads
      {"downloadAsk", "off"},    // on: each file is asked where it is to be kept
      {"blockAds", "on"},        // on: the requests of advertisements and trackers (the lists of the content blocker) are refused
      {"titlebar", "app"},       // app: the browser draws the buttons of the window; system: the system's bar
      {"hardwareAcceleration", "on"},  // off: no use of the GPU; pages, the window and video are the processor's (from the next start)
      {"keepHistory", "on"},     // on: the pages visited are put in the history
      {"restore", "off"},        // on: a start without an address opens the tabs there were
      {"zoom", "100"},           // the zoom in percent of a site the user has not zoomed
      {"reduceMotion", "off"},   // on: pages are told by prefers-reduced-motion
      {"ntBackground", "sky"},   // the page of a new tab: sky, dots, plain, picture
      {"ntPicture", ""},         // the file of the user's picture (set by the browser, from the file window)
      {"ntClock", "on"},
      {"ntShortcuts", "on"},
      {"ntName", ""},            // what the greeting calls the user
  };
  return defaults;
}

// What the file of themes is made with where there is none.
const char* const kFirstThemes =
    "# Solar's themes, a line each:  name = tabstrip toolbar addressfield accent\n"
    "# Add lines of your own; the settings page reads this file each time it is opened. Delete the file to get these back.\n"
    "1 = #42275a #5d3b64 #6c4c72 #c592bc\n"
    "2 = #29323c #3a4551 #4c5661 #869cb3\n"
    "3 = #1e130c #625147 #706158 #c2ada2\n"
    "4 = #0f2027 #1f3c49 #334e59 #3696c0\n"
    "5 = #3c3b3f #504d3d #605d4f #b2a964\n"
    "6 = #1f1c2c #534f65 #625f73 #b1acca\n"
    "7 = #0f2027 #1d4431 #315544 #29a950\n"
    "8 = #2e1f1b #483731 #594944 #ad8878\n"
    "9 = #141e30 #263d5a #3a4f69 #5993d4\n"
    "10 = #2c0f12 #4f171b #5f2c30 #eb3743\n"
    "11 = #0b3037 #0f404c #25525d #049fc9\n"
    "12 = #2d1e2f #3f2541 #503852 #bd5cc0\n"
    "13 = #141e30 #1d2e44 #314155 #4485ce\n"
    "14 = #00c9ff #5fecbf #b7f6e2 #007a9b\n"
    "15 = #0f2027 #1f3c49 #334e59 #3696c0\n"
    "16 = #f8b500 #fbd77a #fdedc3 #966e00\n"
    "17 = #3e2f5b #82385d #8e4a6c #ff8b9e\n"
    "18 = #ada996 #dad8d2 #eeeeeb #726f63\n"
    "19 = #232526 #4c5260 #5c626e #a5aec6\n"
    "20 = #134e5e #1c5861 #316770 #62c178\n"
    "21 = #2c3e50 #455652 #566562 #a4b76b\n"
    "22 = #000428 #002d62 #174070 #007fee\n"
    "23 = #1a1a1a #5c5037 #6b5f49 #d5a74d\n"
    "24 = #2e003e #4f035b #5f1969 #e000f1\n"
    "25 = #232526 #343637 #464849 #878a8e\n";

std::string JsonText(const std::string& text) {
  std::string out = "\"";
  for (unsigned char c : text) {
    if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
    else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
    else out += static_cast<char>(c);
  }
  return out + "\"";
}

}  // namespace

const std::vector<SearchEngine>& Settings::Engines() {
  static const std::vector<SearchEngine> engines = {
      {"duckduckgo", "DuckDuckGo", "https://html.duckduckgo.com/html/?q="},
      {"google", "Google", "https://www.google.com/search?q="},
      {"bing", "Bing", "https://www.bing.com/search?q="},
      {"brave", "Brave Search", "https://search.brave.com/search?q="},
      {"ecosia", "Ecosia", "https://www.ecosia.org/search?q="},
  };
  return engines;
}

std::string Settings::Path() {
  if (const char* forced = std::getenv("SOLAR_SETTINGS_FILE")) return forced;
#if defined(_WIN32)
  // %LOCALAPPDATA%\\solar (where the other files of the browser are).
  if (const char* local = std::getenv("LOCALAPPDATA")) return std::string(local) + "\\solar\\settings.conf";
  return "settings.conf";
#elif defined(__APPLE__)
  if (const char* home = std::getenv("HOME")) return std::string(home) + "/Library/Application Support/solar/settings.conf";
  return "settings.conf";
#else
  if (const char* config = std::getenv("XDG_CONFIG_HOME")) return std::string(config) + "/solar/settings.conf";
  const char* home = std::getenv("HOME");
  return std::string(home ? home : ".") + "/.config/solar/settings.conf";
#endif
}

Settings& Settings::Instance() {
  static Settings settings;
  return settings;
}

Settings::Settings() : values_(Defaults()) {
  std::ifstream file(Path());
  std::string line;
  while (std::getline(file, line)) {
    const size_t equals = line.find('=');
    if (equals == std::string::npos) continue;
    const std::string key = line.substr(0, equals), value = line.substr(equals + 1);
    // (A file that was edited by hand may hold what a setting does not take: the default stays.)
    if (Defaults().count(key)) {
      const std::string kept = values_[key];
      values_[key] = value;
      if (!Set(key, value)) values_[key] = kept;
    }
  }
}

std::string Settings::Get(const std::string& key) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = values_.find(key);
  return found == values_.end() ? "" : found->second;
}

bool Settings::Set(const std::string& key, const std::string& rawValue) {
  if (!Defaults().count(key) || rawValue.size() > 2048 || rawValue.find_first_of("\n\r") != std::string::npos) return false;
  std::string value = rawValue;
  if (key == "theme") {
    if (value != "system" && value != "light" && value != "dark") return false;
  } else if (key == "palette") {
    if (value.size() > 30) return false;
  } else if (key == "search") {
    bool known = false;
    for (const SearchEngine& engine : Engines()) known = known || value == engine.id;
    if (!known) return false;
  } else if (key == "ntBackground") {
    if (value != "sky" && value != "dots" && value != "plain" && value != "picture") return false;
  } else if (key == "ntName") {
    if (value.size() > 160) return false;
  } else if (key == "zoom") {
    if (value != "80" && value != "90" && value != "100" && value != "110" && value != "125" && value != "150" && value != "175") return false;
  } else if (key == "downloadAsk" || key == "blockAds" || key == "keepHistory" || key == "restore" || key == "reduceMotion" || key == "ntClock" || key == "ntShortcuts" || key == "customUi" || key == "hardwareAcceleration") {
    if (value != "on" && value != "off") return false;
  } else if (key == "downloads") {
    // (A folder as a full path, or from the user's own: ~/Downloads/Solar. Empty is the system's.)
    while (!value.empty() && value.front() == ' ') value.erase(value.begin());
    while (!value.empty() && value.back() == ' ') value.pop_back();
    if (value.rfind("~/", 0) == 0) {
      const char* home = std::getenv("HOME");
      if (!home) return false;
      value = std::string(home) + value.substr(1);
    }
    const bool absolute = value.empty() || value[0] == '/' || (value.size() > 2 && value[1] == ':' && (value[2] == '\\' || value[2] == '/'));
    if (!absolute || value.find("..") != std::string::npos) return false;
  } else if (key == "tabs") {
    if (value != "top" && value != "bottom" && value != "side" && value != "sidebar") return false;
  } else if (key == "design") {
    if (!value.empty() && (value.front() != '{' || value.back() != '}')) return false;
  } else if (key == "tabSide") {
    if (value != "left" && value != "right") return false;
  } else if (key == "titlebar") {
    if (value != "app" && value != "system") return false;
  } else if (key == "start") {
    // (What was typed is made an address as the address bar does; empty is the page of a new tab.)
    while (!value.empty() && value.front() == ' ') value.erase(value.begin());
    while (!value.empty() && value.back() == ' ') value.pop_back();
    if (!value.empty()) {
      if (value.rfind("solar://", 0) != 0) value = AddressFromInput(value, "https://html.duckduckgo.com/html/?q=");
      const std::optional<url::Url> parsed = url::Parse(value);
      if (!parsed || (parsed->scheme != "http" && parsed->scheme != "https" && parsed->scheme != "file" && parsed->scheme != "solar")) return false;
      value = url::Serialize(*parsed);
    }
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    values_[key] = value;
  }
  Save();
  return true;
}

void Settings::Reset() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    values_ = Defaults();
  }
  Save();
}

void Settings::Save() const {
  std::map<std::string, std::string> copy;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    copy = values_;
  }
  const std::filesystem::path path = Path();
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  const std::filesystem::path temporary = path.string() + ".tmp";
  {
    std::ofstream out(temporary, std::ios::trunc);
    if (!out) return;
    for (const auto& [key, value] : copy) out << key << '=' << value << '\n';
  }
  std::filesystem::rename(temporary, path, error);
}

std::string Settings::Json() const {
  std::map<std::string, std::string> copy;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    copy = values_;
  }
  std::string json = "{\"settings\":{";
  bool first = true;
  for (const auto& [key, value] : copy) {
    if (!first) json += ",";
    first = false;
    json += JsonText(key) + ":" + JsonText(value);
  }
  json += "},\"themesPath\":" + JsonText(ThemesPath()) + ",\"themes\":[";
  first = true;
  for (const Theme& theme : Themes()) {
    if (!first) json += ",";
    first = false;
    json += "{\"name\":" + JsonText(theme.name) + ",\"colors\":[" + JsonText(theme.colors[0]) + "," + JsonText(theme.colors[1]) + "," + JsonText(theme.colors[2]) + "," + JsonText(theme.colors[3]) + "]}";
  }
  json += "],\"engines\":[";
  first = true;
  for (const SearchEngine& engine : Engines()) {
    if (!first) json += ",";
    first = false;
    json += std::string("{\"id\":") + JsonText(engine.id) + ",\"name\":" + JsonText(engine.name) + "}";
  }
  return json + "]}";
}

std::string Settings::SearchAddress() const {
  const std::string chosen = Get("search");
  for (const SearchEngine& engine : Engines()) {
    if (chosen == engine.id) return engine.address;
  }
  return Engines().front().address;
}

std::string Settings::StartAddress() const {
  const std::string start = Get("start");
  return start.empty() ? kNewTabAddress : start;
}

std::string Settings::UserStylePath() { return (std::filesystem::path(Path()).parent_path() / "ui.css").string(); }

std::string Settings::UserInterfaceDirectory() { return (std::filesystem::path(Path()).parent_path() / "ui").string(); }

std::string Settings::UserStyle() {
  std::ifstream in(UserStylePath(), std::ios::binary);
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (text.size() > 60000) text.resize(60000);
  return text;
}

void Settings::SetUserStyle(const std::string& text) {
  std::error_code error;
  std::filesystem::create_directories(std::filesystem::path(UserStylePath()).parent_path(), error);
  std::ofstream(UserStylePath(), std::ios::binary | std::ios::trunc) << text;
}

std::string Settings::UserStyleJson() const { return "{\"userCss\":" + JsonText(Get("customUi") == "on" ? UserStyle() : "") + "}"; }

std::string Settings::CustomizeJson() const {
  return "{\"customize\":{\"css\":" + JsonText(UserStyle()) + ",\"cssPath\":" + JsonText(UserStylePath()) + ",\"folder\":" + JsonText(UserInterfaceDirectory()) + "}}";
}

std::string Settings::ThemesPath() { return (std::filesystem::path(Path()).parent_path() / "themes.conf").string(); }

std::vector<Theme> Settings::Themes() {
  std::error_code error;
  if (!std::filesystem::exists(ThemesPath(), error)) {
    std::filesystem::create_directories(std::filesystem::path(ThemesPath()).parent_path(), error);
    std::ofstream(ThemesPath()) << kFirstThemes;
  }
  std::vector<Theme> themes;
  std::ifstream file(ThemesPath());
  for (std::string line; std::getline(file, line) && themes.size() < 200;) {
    const size_t equals = line.find('=');
    if (line.empty() || line[0] == '#' || equals == std::string::npos) continue;
    Theme theme;
    theme.name = line.substr(0, equals);
    while (!theme.name.empty() && (theme.name.back() == ' ' || theme.name.back() == '\t')) theme.name.pop_back();
    std::istringstream words(line.substr(equals + 1));
    int count = 0;
    for (std::string word; count < 4 && words >> word; ++count) {
      if (word.size() != 7 || word[0] != '#' || word.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) break;
      theme.colors[count] = word;
    }
    if (count == 4 && !theme.colors[3].empty() && !theme.name.empty() && theme.name.size() <= 30) themes.push_back(theme);
  }
  return themes;
}

bool Settings::AddTheme(const std::string& colors) {
  std::istringstream words(colors);
  std::string line, word;
  int count = 0;
  for (; words >> word; ++count) {
    if (word.size() != 7 || word[0] != '#' || word.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) return false;
    line += " " + word;
  }
  if (count != 4) return false;
  // (Its name is the next number that no theme has.)
  const std::vector<Theme> themes = Themes();
  if (themes.size() >= 200) return false;
  int number = 1;
  while (std::any_of(themes.begin(), themes.end(), [&](const Theme& t) { return t.name == std::to_string(number); })) ++number;
  std::ofstream(ThemesPath(), std::ios::app) << number << " =" << line << "\n";
  return Set("palette", std::to_string(number));
}

std::string Settings::DownloadDirectory() const { return Get("downloads"); }

bool Settings::SystemTitleBar() const {
  const char* forced = std::getenv("SOLAR_SYSTEM_TITLE");
  if (forced && *forced) return std::strcmp(forced, "0") != 0;
  return Get("titlebar") == "system";
}

}  // namespace solar::gui
