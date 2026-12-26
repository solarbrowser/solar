/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <ostream>
#include <string>
#include <utility>

namespace solar::layout {

// A string that is one pointer, null while it is empty, and whose characters are shared by the copies of it (they are never changed: a change makes another string).
// A box style has some thirty strings, nearly all of them the same in nearly all styles, and most boxes have no text: a std::string was 32 bytes of each.
class ThinString {
 public:
  static constexpr size_t npos = std::string::npos;
  ThinString() = default;
  ThinString(std::string text) { *this = std::move(text); }
  ThinString(const char* text) { *this = std::string(text); }
  ThinString(const ThinString& other) : shared_(other.shared_) {
    if (shared_) shared_->uses.fetch_add(1, std::memory_order_relaxed);
  }
  ThinString(ThinString&& other) noexcept : shared_(std::exchange(other.shared_, nullptr)) {}
  ~ThinString() { Release(); }
  ThinString& operator=(const ThinString& other) {
    ThinString copy(other);
    std::swap(shared_, copy.shared_);
    return *this;
  }
  ThinString& operator=(ThinString&& other) noexcept {
    std::swap(shared_, other.shared_);
    return *this;
  }
  ThinString& operator=(std::string text) {
    Shared* made = text.empty() ? nullptr : new Shared{std::move(text)};
    Release();
    shared_ = made;
    return *this;
  }
  ThinString& operator=(const char* text) { return *this = std::string(text); }
  const std::string& str() const {
    static const std::string none;
    return shared_ ? shared_->text : none;
  }
  operator const std::string&() const { return str(); }
  size_t size() const { return shared_ ? shared_->text.size() : 0; }
  size_t length() const { return size(); }
  bool empty() const { return !shared_; }
  const char* data() const { return str().data(); }
  const char* c_str() const { return str().c_str(); }
  char operator[](size_t i) const { return str()[i]; }
  char front() const { return str().front(); }
  char back() const { return str().back(); }
  std::string::const_iterator begin() const { return str().begin(); }
  std::string::const_iterator end() const { return str().end(); }
  std::string substr(size_t at = 0, size_t n = npos) const { return str().substr(at, n); }
  bool starts_with(const char* with) const { return str().starts_with(with); }
  bool ends_with(const char* with) const { return str().ends_with(with); }
  int compare(size_t at, size_t n, const char* with) const { return str().compare(at, n, with); }
  size_t find(char c, size_t at = 0) const { return str().find(c, at); }
  size_t find(const char* what, size_t at = 0) const { return str().find(what, at); }
  size_t rfind(const char* what, size_t at = npos) const { return str().rfind(what, at); }
  size_t rfind(char c, size_t at = npos) const { return str().rfind(c, at); }
  size_t find_first_of(const char* set, size_t at = 0) const { return str().find_first_of(set, at); }
  size_t find_first_not_of(const char* set, size_t at = 0) const { return str().find_first_not_of(set, at); }
  size_t find_last_not_of(const char* set, size_t at = npos) const { return str().find_last_not_of(set, at); }
  void clear() { *this = ThinString(); }
  void resize(size_t n) {
    std::string made = str();
    made.resize(n);
    *this = std::move(made);
  }
  friend bool operator==(const ThinString& a, const ThinString& b) { return a.shared_ == b.shared_ || a.str() == b.str(); }
  friend bool operator==(const ThinString& a, const std::string& b) { return a.str() == b; }
  friend bool operator==(const ThinString& a, const char* b) { return a.str() == b; }
  friend std::ostream& operator<<(std::ostream& out, const ThinString& s) { return out << s.str(); }

 private:
  struct Shared {
    std::string text;
    std::atomic<uint32_t> uses{1};
  };
  void Release() {
    if (shared_ && shared_->uses.fetch_sub(1, std::memory_order_acq_rel) == 1) delete shared_;
    shared_ = nullptr;
  }
  Shared* shared_ = nullptr;
};

}  // namespace solar::layout
