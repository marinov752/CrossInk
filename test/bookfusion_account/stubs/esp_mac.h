#pragma once

#include <cstdint>
#include <cstring>

// Fixed test MAC: ObfuscationUtils caches the key on first use.
inline int esp_efuse_mac_get_default(uint8_t* mac) {
  static constexpr uint8_t TEST_MAC[6] = {0x24, 0x6F, 0x28, 0xA1, 0xB2, 0xC3};
  std::memcpy(mac, TEST_MAC, sizeof(TEST_MAC));
  return 0;
}
