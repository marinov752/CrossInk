#pragma once

#include <cstddef>
#include <cstdint>

// Host implementation of mbedtls_base64_decode with mbedTLS's contract:
// with a null/short destination it reports the needed size through *olen and
// returns MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL.
#define MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL -0x002A
#define MBEDTLS_ERR_BASE64_INVALID_CHARACTER -0x002C

inline int mbedtls_base64_decode(unsigned char* dst, size_t dlen, size_t* olen, const unsigned char* src, size_t slen) {
  auto value = [](unsigned char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  size_t symbols = 0, padding = 0;
  for (size_t i = 0; i < slen; ++i) {
    if (src[i] == '=') {
      ++padding;
      continue;
    }
    if (padding > 0 || value(src[i]) < 0) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
    ++symbols;
  }
  if (padding > 2 || (symbols + padding) % 4 != 0) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
  const size_t needed = (symbols * 6) / 8;
  if (!dst || dlen < needed) {
    *olen = needed;
    return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
  }
  uint32_t acc = 0;
  int bits = 0;
  size_t written = 0;
  for (size_t i = 0; i < slen && src[i] != '='; ++i) {
    acc = (acc << 6) | static_cast<uint32_t>(value(src[i]));
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      dst[written++] = static_cast<unsigned char>((acc >> bits) & 0xFF);
    }
  }
  *olen = written;
  return 0;
}
