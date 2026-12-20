#pragma once

// The Wi-Fi driver's init for the probe (ProbeStubs.cpp): esp_wifi_init() allocates the driver's buffers (the
// radio_up mark: from here on the session's blocks share the internal heap with them) and takes the PHY lock;
// esp_wifi_deinit() frees them (radio_down). A second esp_wifi_init() returns ESP_OK at once, as ESP-IDF's.

typedef int esp_err_t;
#ifndef ESP_OK
#define ESP_OK 0
#endif

// The fields BookFusionNet and WiFiGeneric set (ESP-IDF's struct has more).
typedef struct {
  int static_rx_buf_num;
  int dynamic_rx_buf_num;
  int tx_buf_type;  // 0: static TX buffers, 1: dynamic
  int static_tx_buf_num;
  int dynamic_tx_buf_num;
  int cache_tx_buf_num;
} wifi_init_config_t;

// sdkconfig of the X4 Pro build (arduino-esp32 esp32s3 dio_opi): 8 static RX, 32 dynamic RX, 8 static TX.
#define WIFI_INIT_CONFIG_DEFAULT() {8, 32, 0, 8, 0, 0}

esp_err_t esp_wifi_init(const wifi_init_config_t* config);
esp_err_t esp_wifi_deinit();

// The config of the driver's last init (the probe's checks).
const wifi_init_config_t& probeWifiDriverConfig();
