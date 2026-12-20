#pragma once

// Wi-Fi for the probe, after arduino-esp32 3.3 (WiFiGeneric.cpp, STA.cpp, NetworkEvents.cpp):
// mode(WIFI_STA) inits the driver with Arduino's config unless it is up already (esp_wifi_init(): its buffers,
// the radio_up mark, esp_wifi.h) and adds WiFiGeneric's and the station's callbacks to Network's event list;
// begin() connects, running the WPA handshake's crypto (probeWpaHandshake()); mode(WIFI_OFF) frees the driver
// (radio_down) and removes the callbacks. The objects the driver and the crypto make lazily and never free are
// modeled in ProbeStubs.cpp.

#include <esp_wifi.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

typedef enum { WIFI_MODE_NULL = 0, WIFI_MODE_STA, WIFI_MODE_AP, WIFI_MODE_APSTA } wifi_mode_t;
#define WIFI_OFF WIFI_MODE_NULL
#define WIFI_STA WIFI_MODE_STA
typedef enum { WL_IDLE_STATUS = 0, WL_NO_SSID_AVAIL = 1, WL_CONNECTED = 3, WL_DISCONNECTED = 6 } wl_status_t;
typedef enum { ARDUINO_EVENT_WIFI_READY = 0, ARDUINO_EVENT_MAX = 64 } arduino_event_id_t;
using network_event_handle_t = size_t;
using NetworkEventCb = void (*)(arduino_event_id_t event);

void probeRadio(bool up);
// The WPA2/WPA3 handshake of begin(): mbedtls SHA-1 (PBKDF2, the MIC), AES (the key unwrap) and MPI (SAE).
void probeWpaHandshake();
// Connected, in the session (ProbeMain.cpp: the TLS gate with a heavy reader's heap).
void probeConnected();
// --no-prep (the firmware without prepareRadio()): the stubs ignore the calls made outside the modeled driver.
void probeIgnoreWarmup(bool ignore);
bool probeIgnoresCall();
// The modeled driver's own calls (mode(), begin(), esp_wifi_init()) in this scope.
class ProbeDriverScope {
 public:
  ProbeDriverScope();
  ~ProbeDriverScope();
  ProbeDriverScope(const ProbeDriverScope&) = delete;
  ProbeDriverScope& operator=(const ProbeDriverScope&) = delete;
};

// Arduino's network manager (Network.h). Its event list is a std::vector that never gives back its room.
struct ProbeNetwork {
  struct Callback {
    network_event_handle_t id;
    NetworkEventCb cb;
    std::function<void(arduino_event_id_t)> fcb;
    void* scb;
    arduino_event_id_t event;
  };
  bool begin() {
    started = true;
    return true;
  }
  network_event_handle_t onEvent(NetworkEventCb cb, arduino_event_id_t event = ARDUINO_EVENT_MAX) {
    if (!cb) return 0;
    if (probeIgnoresCall()) return ++lastId;
    events.push_back(Callback{++lastId, cb, nullptr, nullptr, event});
    return lastId;
  }
  // NetworkEvents::onSysEvent(): first in the list.
  network_event_handle_t onSysEvent(NetworkEventCb cb, arduino_event_id_t event = ARDUINO_EVENT_MAX) {
    events.insert(events.begin(), Callback{++lastId, cb, nullptr, nullptr, event});
    return lastId;
  }
  void removeEvent(const network_event_handle_t id) {
    events.erase(std::remove_if(events.begin(), events.end(), [id](const Callback& c) { return c.id == id; }),
                 events.end());
  }
  bool started = false;
  network_event_handle_t lastId = 0;
  std::vector<Callback> events;
};
inline ProbeNetwork Network;

// The static/dynamic Wi-Fi buffer switch of WiFiGeneric.h (read at the driver's init).
class WiFiGenericClass {
 public:
  static bool useStaticBuffers() { return staticBuffers; }
  static void useStaticBuffers(const bool on) { staticBuffers = on; }
  static inline bool staticBuffers = false;
};

class ProbeWiFi {
 public:
  wl_status_t status() const { return connected_ ? WL_CONNECTED : WL_DISCONNECTED; }
  wifi_mode_t getMode() const { return mode_; }
  void persistent(bool) {}
  bool mode(const wifi_mode_t m) {
    ProbeDriverScope driver;
    const bool wasOn = mode_ != WIFI_MODE_NULL;
    if (!wasOn && m != WIFI_MODE_NULL) {
      // wifiLowLevelInit(): Arduino's config (esp_wifi_init() returns at once when the driver is up).
      Network.begin();
      wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
      if (!WiFiGenericClass::useStaticBuffers()) {
        config.static_tx_buf_num = 0;
        config.dynamic_tx_buf_num = 32;
        config.tx_buf_type = 1;
        config.cache_tx_buf_num = 4;
        config.static_rx_buf_num = 4;
        config.dynamic_rx_buf_num = 32;
      }
      esp_wifi_init(&config);
      wifiEvents_ = Network.onSysEvent(onWifiEvent);  // WiFiGenericClass::mode()
      staEvents_ = Network.onSysEvent(onStaEvent);    // STAClass::onEnable()
    }
    if (wasOn && m == WIFI_MODE_NULL) {
      esp_wifi_deinit();                 // espWiFiStop(): wifiLowLevelDeinit()
      Network.removeEvent(staEvents_);   // STAClass::onDisable()
      Network.removeEvent(wifiEvents_);  // Network.removeEvent(_eventCallback)
      connected_ = false;
    }
    mode_ = m;
    return true;
  }
  void begin(const char*, const char*) {
    if (mode_ == WIFI_MODE_NULL) return;
    {
      ProbeDriverScope driver;
      probeWpaHandshake();
    }
    connected_ = true;
    probeConnected();
  }
  bool disconnect(bool = false, bool = false) {
    connected_ = false;
    return true;
  }

 private:
  static void onWifiEvent(arduino_event_id_t) {}
  static void onStaEvent(arduino_event_id_t) {}
  wifi_mode_t mode_ = WIFI_MODE_NULL;
  bool connected_ = false;
  network_event_handle_t wifiEvents_ = 0;
  network_event_handle_t staEvents_ = 0;
};
inline ProbeWiFi WiFi;
