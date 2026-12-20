#pragma once

#include <Arduino.h>

#include <cstddef>
#include <cstdint>

// Arduino-ESP32 base64::encode (standard alphabet, padded).
class base64 {
 public:
  static String encode(const uint8_t* data, size_t length) {
    static constexpr char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    String out;
    for (size_t i = 0; i < length; i += 3) {
      const uint32_t b0 = data[i];
      const uint32_t b1 = i + 1 < length ? data[i + 1] : 0;
      const uint32_t b2 = i + 2 < length ? data[i + 2] : 0;
      const uint32_t n = (b0 << 16) | (b1 << 8) | b2;
      out.push_back(ALPHABET[(n >> 18) & 63]);
      out.push_back(ALPHABET[(n >> 12) & 63]);
      out.push_back(i + 1 < length ? ALPHABET[(n >> 6) & 63] : '=');
      out.push_back(i + 2 < length ? ALPHABET[n & 63] : '=');
    }
    return out;
  }
};
