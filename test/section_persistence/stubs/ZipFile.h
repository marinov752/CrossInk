#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <cstdint>

class ZipFileStreamReader {};

// Only the CRC helpers Section uses to check an extracted chapter copy.
class ZipFile {
 public:
  static uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
      crc ^= data[i];
      for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
  }
  static bool crc32OfOpenFile(HalFile& file, uint8_t* buf, size_t bufSize, uint32_t* crc32, size_t* size) {
    if (!file || !buf || bufSize == 0) return false;
    uint32_t crc = 0;
    size_t total = 0;
    for (int got; (got = file.read(buf, bufSize)) > 0;) {
      crc = crc32Update(crc, buf, static_cast<size_t>(got));
      total += static_cast<size_t>(got);
    }
    *crc32 = crc;
    *size = total;
    return true;
  }
};
