#pragma once

// Arduino String for the allocation probe: a malloc-backed buffer that grows like arduino-esp32 WString
// (realloc to the requested capacity, no geometric growth of its own), with the methods BookFusion uses.

#include <cstddef>
#include <cstdlib>
#include <cstring>

class String {
 public:
  String() = default;
  String(const char* text) { assign(text, text ? std::strlen(text) : 0); }
  String(const String& other) { assign(other.c_str(), other.len_); }
  String(String&& other) noexcept : buf_(other.buf_), len_(other.len_), cap_(other.cap_) {
    other.buf_ = nullptr;
    other.len_ = other.cap_ = 0;
  }
  ~String() { std::free(buf_); }
  String& operator=(const String& other) {
    if (this != &other) assign(other.c_str(), other.len_);
    return *this;
  }
  String& operator=(String&& other) noexcept {
    if (this != &other) {
      std::free(buf_);
      buf_ = other.buf_;
      len_ = other.len_;
      cap_ = other.cap_;
      other.buf_ = nullptr;
      other.len_ = other.cap_ = 0;
    }
    return *this;
  }
  String& operator=(const char* text) {
    assign(text, text ? std::strlen(text) : 0);
    return *this;
  }
  bool reserve(const size_t size) {
    if (buf_ && cap_ >= size) return true;
    char* next = static_cast<char*>(std::realloc(buf_, size + 1));
    if (!next) return false;
    if (!buf_) next[0] = 0;
    buf_ = next;
    cap_ = size;
    return true;
  }
  bool concat(const char* data, const size_t length) {
    if (length == 0) return true;
    if (!reserve(len_ + length)) return false;
    std::memcpy(buf_ + len_, data, length);
    len_ += length;
    buf_[len_] = 0;
    return true;
  }
  bool concat(const char* text) { return concat(text, std::strlen(text)); }
  void remove(const size_t index) {
    if (index >= len_) return;
    len_ = index;
    buf_[len_] = 0;
  }
  const char* c_str() const { return buf_ ? buf_ : ""; }
  size_t length() const { return len_; }
  bool isEmpty() const { return len_ == 0; }

 private:
  void assign(const char* text, const size_t length) {
    if (length == 0) {
      if (buf_) {
        len_ = 0;
        buf_[0] = 0;
      }
      return;
    }
    if (!reserve(length)) return;
    std::memcpy(buf_, text, length);
    len_ = length;
    buf_[len_] = 0;
  }
  char* buf_ = nullptr;
  size_t len_ = 0;
  size_t cap_ = 0;
};
