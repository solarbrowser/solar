/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/Library.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>

#include "solar/web-api/Storage.h"

namespace solar::gui {

namespace {

constexpr size_t kMostHistory = 3000;
constexpr size_t kMostText = 2048;
constexpr size_t kMostIcons = 300;
constexpr size_t kMostIcon = 64 * 1024;
constexpr size_t kMostShortcuts = 12;
constexpr size_t kMostPicture = 8 * 1024 * 1024;

bool Kept(const std::string& address) { return address.size() <= kMostText && (address.rfind("http://", 0) == 0 || address.rfind("https://", 0) == 0 || address.rfind("file:", 0) == 0); }

// (A line holds one entry: what would break it is a space.)
std::string OneLine(const std::string& text) {
  std::string out = text.substr(0, kMostText);
  for (char& c : out) {
    if (c == '\t' || c == '\n' || c == '\r') c = ' ';
  }
  return out;
}

std::string HostIn(const std::string& address) {
  if (address.rfind("http://", 0) != 0 && address.rfind("https://", 0) != 0) return "";
  const size_t start = address.find("//") + 2;
  return address.substr(start, address.find_first_of("/?#", start) - start);
}

std::string JsonText(const std::string& text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char escaped[8];
      std::snprintf(escaped, sizeof escaped, "\\u%04x", c);
      out += escaped;
    } else {
      out += c;
    }
  }
  return out + "\"";
}

}  // namespace

Library& Library::Instance() {
  static Library library;
  return library;
}

std::string Library::PathOf(const char* name) {
  const std::string storage = webapi::StorageDirectory();
  if (storage.empty()) return "";
  if (std::getenv("SOLAR_IDB_DIR")) return storage + "-" + name;  // (tests name a place of their own, as for the cookies)
  return (std::filesystem::path(storage).parent_path() / name).string();
}

std::vector<Library::Entry> Library::Read(const std::string& path) {
  std::vector<Entry> entries;
  std::ifstream in(path, std::ios::binary);
  for (std::string line; std::getline(in, line);) {
    const size_t first = line.find('\t'), second = first == std::string::npos ? first : line.find('\t', first + 1);
    if (second == std::string::npos) continue;
    entries.push_back({line.substr(first + 1, second - first - 1), line.substr(second + 1), std::atoll(line.c_str())});
  }
  return entries;
}

void Library::Write(const std::string& path, const std::vector<Entry>& entries) {
  if (path.empty()) return;
  namespace fs = std::filesystem;
  std::error_code error;
  fs::create_directories(fs::path(path).parent_path(), error);
  const std::string temporary = path + ".new";
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) return;
    fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write, error);  // (where the user has been is the user's)
    for (const Entry& e : entries) out << e.time << '\t' << e.url << '\t' << e.title << '\n';
    if (!out.flush()) return;
  }
  fs::rename(temporary, path, error);
}

std::string Library::Json(const char* name, const std::vector<Entry>& entries) const {
  std::string json = std::string("{\"") + name + "\":[";
  bool first = true;
  std::set<std::string> hosts;
  for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
    if (!first) json += ",";
    first = false;
    const std::string host = HostIn(it->url);
    if (icons_.count(host)) hosts.insert(host);
    json += "{\"url\":" + JsonText(it->url) + ",\"title\":" + JsonText(it->title) + ",\"time\":" + std::to_string(it->time) + ",\"host\":" + JsonText(host) + "}";
  }
  json += "],\"icons\":{";
  first = true;
  for (const std::string& host : hosts) {
    if (!first) json += ",";
    first = false;
    json += JsonText(host) + ":" + JsonText(icons_.at(host));
  }
  return json + "}}";
}

void Library::WriteIcons() const {
  std::set<std::string> used;
  for (const std::vector<Entry>* entries : {&history_, &bookmarks_}) {
    for (const Entry& e : *entries) used.insert(HostIn(e.url));
  }
  std::vector<Entry> kept;
  for (const auto& [host, data] : icons_) {
    if (used.count(host)) kept.push_back({host, data, 0});
  }
  Write(PathOf("icons"), kept);
}

void Library::Icon(const std::string& address, const std::string& data) {
  const std::string host = OneLine(HostIn(address));
  if (host.empty() || data.size() > kMostIcon || data.rfind("data:image/", 0) != 0 || data.find_first_of("\t\n\r") != std::string::npos) return;
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = icons_.find(host);
  if (found != icons_.end() && found->second == data) return;
  if (found == icons_.end() && icons_.size() >= kMostIcons) icons_.erase(icons_.begin());
  icons_[host] = data;
  WriteIcons();
}

void Library::SaveTabs(const std::vector<std::string>& addresses, size_t active) {
  std::string text = std::to_string(active) + "\n";
  for (std::string line : addresses) {
    std::replace(line.begin(), line.end(), '\n', ' ');
    std::replace(line.begin(), line.end(), '\r', ' ');
    text += line.substr(0, 4 * kMostText) + "\n";
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (text == savedTabs_) return;
  savedTabs_ = text;
  const std::string path = PathOf("tabs");
  if (path.empty()) return;
  namespace fs = std::filesystem;
  std::error_code error;
  fs::create_directories(fs::path(path).parent_path(), error);
  const std::string temporary = path + ".new";
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) return;
    fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write, error);
    out << text;
    if (!out.flush()) return;
  }
  fs::rename(temporary, path, error);
}

std::vector<std::string> Library::SavedTabs(size_t& active) const {
  std::vector<std::string> addresses;
  std::ifstream in(PathOf("tabs"), std::ios::binary);
  std::string line;
  active = 0;
  if (!std::getline(in, line)) return addresses;
  active = static_cast<size_t>(std::max(0, std::atoi(line.c_str())));
  while (std::getline(in, line) && addresses.size() < 100) addresses.push_back(line);
  if (active >= addresses.size()) active = 0;
  return addresses;
}

void Library::ForgetTabs() {
  std::lock_guard<std::mutex> lock(mutex_);
  savedTabs_.clear();
  std::error_code error;
  std::filesystem::remove(PathOf("tabs"), error);
}

Library::Library() : history_(Read(PathOf("history"))), bookmarks_(Read(PathOf("bookmarks"))) {
  // (The lines of the icons are as the others are: the host where an address is, the picture where a title is.)
  for (Entry& e : Read(PathOf("icons"))) icons_[e.url] = std::move(e.title);
}

void Library::Visit(const std::string& address) {
  if (!Kept(address)) return;
  std::lock_guard<std::mutex> lock(mutex_);
  const std::string url = OneLine(address);
  std::string title;
  // (An address is in the history once, where it was last.)
  const auto found = std::find_if(history_.begin(), history_.end(), [&](const Entry& e) { return e.url == url; });
  if (found != history_.end()) {
    title = found->title;
    history_.erase(found);
  }
  history_.push_back({url, title, static_cast<int64_t>(std::time(nullptr))});
  if (history_.size() > kMostHistory) history_.erase(history_.begin());
  Write(PathOf("history"), history_);
}

void Library::Title(const std::string& address, const std::string& title) {
  const std::string url = OneLine(address), text = OneLine(title);
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto [entries, name] : {std::pair<std::vector<Entry>*, const char*>{&history_, "history"}, {&bookmarks_, "bookmarks"}}) {
    for (auto it = entries->rbegin(); it != entries->rend(); ++it) {
      if (it->url != url) continue;
      if (it->title != text && !text.empty()) {
        it->title = text;
        Write(PathOf(name), *entries);
      }
      break;
    }
  }
}

void Library::Forget(const std::string& address) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::erase_if(history_, [&](const Entry& e) { return e.url == address; });
  Write(PathOf("history"), history_);
}

void Library::ClearHistory() {
  std::lock_guard<std::mutex> lock(mutex_);
  history_.clear();
  Write(PathOf("history"), history_);
  icons_.clear();
  WriteIcons();
}

bool Library::Bookmarked(const std::string& address) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return std::any_of(bookmarks_.begin(), bookmarks_.end(), [&](const Entry& e) { return e.url == address; });
}

void Library::ToggleBookmark(const std::string& address, const std::string& title) {
  if (!Kept(address)) return;
  std::lock_guard<std::mutex> lock(mutex_);
  const std::string url = OneLine(address);
  if (std::erase_if(bookmarks_, [&](const Entry& e) { return e.url == url; }) == 0) bookmarks_.push_back({url, OneLine(title), static_cast<int64_t>(std::time(nullptr))});
  Write(PathOf("bookmarks"), bookmarks_);
}

void Library::RemoveBookmark(const std::string& address) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::erase_if(bookmarks_, [&](const Entry& e) { return e.url == address; });
  Write(PathOf("bookmarks"), bookmarks_);
}

void Library::ClearBookmarks() {
  std::lock_guard<std::mutex> lock(mutex_);
  bookmarks_.clear();
  Write(PathOf("bookmarks"), bookmarks_);
}

std::string Library::ShortcutsJson() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<Entry> chosen;  // (the one to show first is last, as the lists are kept)
  std::set<std::string> taken;
  for (auto it = bookmarks_.rbegin(); it != bookmarks_.rend() && chosen.size() < kMostShortcuts; ++it) {
    chosen.insert(chosen.begin(), *it);
    taken.insert(HostIn(it->url));
  }
  for (auto it = history_.rbegin(); it != history_.rend() && chosen.size() < 6; ++it) {
    const std::string host = HostIn(it->url);
    if (host.empty() || !taken.insert(host).second) continue;
    const std::string name = host.rfind("www.", 0) == 0 ? host.substr(4) : host;
    chosen.insert(chosen.begin(), {it->url.substr(0, it->url.find("//") + 2) + host + "/", name, it->time});
  }
  return Json("shortcuts", chosen);
}

std::string Library::PictureAddress(const std::string& path) {
  std::error_code error;
  if (path.empty() || !std::filesystem::is_regular_file(path, error) || std::filesystem::file_size(path, error) > kMostPicture || error) return "";
  std::ifstream in(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const char* type = bytes.rfind("\x89PNG", 0) == 0 ? "png" : bytes.rfind("\xff\xd8\xff", 0) == 0 ? "jpeg" : bytes.rfind("GIF8", 0) == 0 ? "gif" : bytes.size() > 12 && bytes.compare(8, 4, "WEBP") == 0 ? "webp" : nullptr;
  if (!type) return "";
  static const char* const kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string address = std::string("data:image/") + type + ";base64,";
  address.reserve(address.size() + bytes.size() / 3 * 4 + 4);
  for (size_t i = 0; i < bytes.size(); i += 3) {
    const size_t left = bytes.size() - i;
    const unsigned a = static_cast<unsigned char>(bytes[i]), b = left > 1 ? static_cast<unsigned char>(bytes[i + 1]) : 0, c = left > 2 ? static_cast<unsigned char>(bytes[i + 2]) : 0;
    const unsigned bits = a << 16 | b << 8 | c;
    address += kDigits[bits >> 18];
    address += kDigits[bits >> 12 & 63];
    address += left > 1 ? kDigits[bits >> 6 & 63] : '=';
    address += left > 2 ? kDigits[bits & 63] : '=';
  }
  return address;
}

std::string Library::HistoryJson() const {
  std::lock_guard<std::mutex> lock(mutex_);
  // (The page shows the latest: more than this is not read.)
  std::vector<Entry> latest(history_.end() - static_cast<std::ptrdiff_t>(std::min<size_t>(history_.size(), 300)), history_.end());
  return Json("history", latest);
}

std::string Library::BookmarksJson() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return Json("bookmarks", bookmarks_);
}

}  // namespace solar::gui
