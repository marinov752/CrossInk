#pragma once

// ESP-IDF's PHY modem init (esp_phy/include/esp_phy_init.h), reference-counted. The first call makes the PHY
// access lock (a newlib lock: a FreeRTOS mutex in internal RAM, never freed); each init at reference 0 also
// allocates the PHY register backup, which the deinit at reference 0 frees (ProbeStubs.cpp).

void esp_phy_modem_init();
void esp_phy_modem_deinit();
