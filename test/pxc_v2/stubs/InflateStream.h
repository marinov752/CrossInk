#pragma once
#include <cstddef>
#include <cstdint>
class InflateStream {
 public:
  enum class Status { Done, Ok, Error };
  inline static unsigned initCalls = 0;
  bool init(bool) {
    ++initCalls;
    return false;
  }
  void deinit() {}
  void setSource(const uint8_t*, size_t) {}
  void setFill(size_t (*)(void*, const uint8_t**), void*) {}
  bool read(uint8_t*, size_t) { return false; }
  Status readAtMost(uint8_t*, size_t, size_t* produced) {
    *produced = 0;
    return Status::Error;
  }
  // Bitwise reference CRC-32 (the firmware uses miniz's table version).
  static uint32_t crc32(uint32_t crc, const uint8_t* data, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
      crc ^= data[i];
      for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
  }
};
