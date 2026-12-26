/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <new>
#include <utility>

namespace solar::layout {

// A vector that is one pointer, null while it holds nothing: the size and the room are kept with the elements, in the one block. A box tree has several vectors in every
// box, nearly all of them empty or of a few elements, and three pointers apiece were a sixth of a box. What of std::vector layout uses is here, with the same meaning.
template <typename T>
class ThinVector {
 public:
  using value_type = T;
  using iterator = T*;
  using const_iterator = const T*;
  using reverse_iterator = std::reverse_iterator<T*>;
  using const_reverse_iterator = std::reverse_iterator<const T*>;
  using size_type = size_t;

  ThinVector() = default;
  ThinVector(std::initializer_list<T> list) { assign(list.begin(), list.end()); }
  template <typename It>
  ThinVector(It first, It last) { assign(first, last); }
  ThinVector(const ThinVector& other) { assign(other.begin(), other.end()); }
  ThinVector(ThinVector&& other) noexcept : head_(std::exchange(other.head_, nullptr)) {}
  ThinVector& operator=(const ThinVector& other) {
    if (this != &other) assign(other.begin(), other.end());
    return *this;
  }
  ThinVector& operator=(ThinVector&& other) noexcept {
    if (this != &other) {
      Free();
      head_ = std::exchange(other.head_, nullptr);
    }
    return *this;
  }
  ~ThinVector() { Free(); }

  size_t size() const { return head_ ? head_->size : 0; }
  size_t capacity() const { return head_ ? head_->room : 0; }
  bool empty() const { return !size(); }
  T* data() { return head_ ? Elements(head_) : nullptr; }
  const T* data() const { return head_ ? Elements(head_) : nullptr; }
  T* begin() { return data(); }
  T* end() { return data() + size(); }
  const T* begin() const { return data(); }
  const T* end() const { return data() + size(); }
  reverse_iterator rbegin() { return reverse_iterator(end()); }
  reverse_iterator rend() { return reverse_iterator(begin()); }
  const_reverse_iterator rbegin() const { return const_reverse_iterator(end()); }
  const_reverse_iterator rend() const { return const_reverse_iterator(begin()); }
  T& operator[](size_t i) { return Elements(head_)[i]; }
  const T& operator[](size_t i) const { return Elements(head_)[i]; }
  T& front() { return (*this)[0]; }
  const T& front() const { return (*this)[0]; }
  T& back() { return (*this)[size() - 1]; }
  const T& back() const { return (*this)[size() - 1]; }

  void reserve(size_t room) {
    if (room > capacity()) Reallocate(room);
  }
  void shrink_to_fit() {
    if (head_ && head_->room > head_->size) Reallocate(head_->size);
  }
  template <typename... Args>
  T& emplace_back(Args&&... args) {
    if (size() == capacity()) {
      T made(std::forward<Args>(args)...);  // (an argument may be an element of this vector)
      Reallocate(head_ ? head_->room + head_->room / 2 + 1 : 1);
      ::new (static_cast<void*>(Elements(head_) + head_->size)) T(std::move(made));
    } else {
      ::new (static_cast<void*>(Elements(head_) + head_->size)) T(std::forward<Args>(args)...);
    }
    return Elements(head_)[head_->size++];
  }
  void push_back(const T& value) { emplace_back(value); }
  void push_back(T&& value) { emplace_back(std::move(value)); }
  void pop_back() { Elements(head_)[--head_->size].~T(); }
  void clear() { Free(); }
  void resize(size_t n) {
    reserve(n);
    while (size() < n) emplace_back();
    while (size() > n) pop_back();
  }
  template <typename It>
  void assign(It first, It last) {
    ThinVector made;
    made.reserve(static_cast<size_t>(std::distance(first, last)));
    for (; first != last; ++first) made.emplace_back(*first);
    *this = std::move(made);
  }
  T* insert(const T* at, T value) {
    const size_t i = static_cast<size_t>(at - data());
    emplace_back(std::move(value));
    std::rotate(begin() + i, end() - 1, end());
    return begin() + i;
  }
  template <typename It>
  T* insert(const T* at, It first, It last) {
    const size_t i = static_cast<size_t>(at - data()), before = size();
    reserve(before + static_cast<size_t>(std::distance(first, last)));
    for (; first != last; ++first) emplace_back(*first);
    std::rotate(begin() + i, begin() + before, end());
    return begin() + i;
  }
  T* erase(const T* first, const T* last) {
    T* const from = begin() + (first - data());
    if (first != last) {
      T* const kept = std::move(begin() + (last - data()), end(), from);
      while (end() != kept) pop_back();
    }
    return from;
  }
  T* erase(const T* at) { return erase(at, at + 1); }
  void swap(ThinVector& other) noexcept { std::swap(head_, other.head_); }

 private:
  struct Head {
    uint32_t size, room;
  };
  static T* Elements(Head* head) { return reinterpret_cast<T*>(reinterpret_cast<char*>(head) + Offset()); }
  static constexpr size_t Offset() { return std::max(sizeof(Head), alignof(T)); }
  void Reallocate(size_t room) {
    static_assert(alignof(T) <= alignof(std::max_align_t));
    if (!room) {
      Free();
      return;
    }
    Head* made = static_cast<Head*>(::operator new(Offset() + room * sizeof(T)));
    made->size = static_cast<uint32_t>(size());
    made->room = static_cast<uint32_t>(room);
    for (size_t i = 0; i < size(); ++i) {
      ::new (static_cast<void*>(Elements(made) + i)) T(std::move(Elements(head_)[i]));
      Elements(head_)[i].~T();
    }
    ::operator delete(head_);
    head_ = made;
  }
  void Free() {
    if (!head_) return;
    for (size_t i = head_->size; i-- > 0;) Elements(head_)[i].~T();
    ::operator delete(std::exchange(head_, nullptr));
  }
  Head* head_ = nullptr;
};

}  // namespace solar::layout
