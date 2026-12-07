/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace solar::gui {

// The pages the user has been on and the ones they marked, kept by the browser's process in the user's data directory (beside
// the cookies, wherever the system puts that). Any thread.
class Library {
 public:
  static Library& Instance();

  void Visit(const std::string& address);
  // The title of a page that is in the history or the bookmarks, once it is known.
  void Title(const std::string& address, const std::string& title);
  void Forget(const std::string& address);
  void ClearHistory();

  bool Bookmarked(const std::string& address) const;
  void ToggleBookmark(const std::string& address, const std::string& title);
  void RemoveBookmark(const std::string& address);
  void ClearBookmarks();

  // The icon of a site, as a data: address. It is written down only for a site that is in the history or the bookmarks.
  void Icon(const std::string& address, const std::string& data);

  // The tabs that are open, for the next start to have them again.
  void SaveTabs(const std::vector<std::string>& addresses, size_t active);
  std::vector<std::string> SavedTabs(size_t& active) const;
  void ForgetTabs();

  // The sites a new tab offers: the bookmarks, then the sites last visited. {"shortcuts":[..],"icons":{..}}
  std::string ShortcutsJson() const;
  // A picture of the user's as a data: address; empty where the file is none or too large.
  static std::string PictureAddress(const std::string& path);

  // {"history":[{"url":..,"title":..,"time":seconds,"host":..},..],"icons":{host:data}} newest first, and the same with "bookmarks".
  std::string HistoryJson() const;
  std::string BookmarksJson() const;

 private:
  struct Entry {
    std::string url, title;
    int64_t time = 0;
  };
  Library();
  static std::string PathOf(const char* name);
  static std::vector<Entry> Read(const std::string& path);
  static void Write(const std::string& path, const std::vector<Entry>& entries);
  std::string Json(const char* name, const std::vector<Entry>& entries) const;
  void WriteIcons() const;

  mutable std::mutex mutex_;
  std::vector<Entry> history_;    // oldest first
  std::vector<Entry> bookmarks_;  // oldest first
  std::map<std::string, std::string> icons_;  // by host
  std::string savedTabs_;
};

}  // namespace solar::gui
