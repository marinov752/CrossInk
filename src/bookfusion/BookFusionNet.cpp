#include "BookFusionNet.h"

#if CROSSINK_BOOKFUSION

#include <Arduino.h>
#include <BookFusionApi.h>
#include <BookFusionAuthApi.h>
#include <Logging.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>

#ifdef SIMULATOR
#include <cstdlib>
#else
#include <esp_phy_init.h>
#include <esp_wifi.h>
#include <lwip/sys.h>  // sys_thread_sem_get() (arch/sys_arch.h)
#include <mbedtls/aes.h>
#include <mbedtls/bignum.h>
#include <mbedtls/sha1.h>
#include <sdkconfig.h>
#endif

#include "BookFusionTls.h"
#include "WifiCredentialStore.h"
#include "util/PluginHttp.h"
#include "util/TaskWatchdog.h"

namespace bookfusion {
namespace net {
namespace {

constexpr const char* TAG = "BFNET";
constexpr uint32_t WIFI_POLL_MS = 50;
std::atomic<bool> radioRevokedFlag{false};

void wipeString(std::string& value) {
  std::fill(value.begin(), value.end(), '\0');
  value.clear();
}

#ifdef SIMULATOR
// Simulator only, opt-in (BookFusion low-heap tests): CROSSINK_SIM_WIFI_HEAP_BYTES=N holds N bytes of the
// simulated internal heap (CROSSINK_SIMULATOR_INTERNAL_FREE) while the radio is up, as the Wi-Fi and LwIP
// stack does on the X4 Pro. Unset: nothing is held.
std::atomic<void*> simWifiHeap{nullptr};

void simWifiHeapTake() {
  const char* value = std::getenv("CROSSINK_SIM_WIFI_HEAP_BYTES");
  const size_t bytes = value && *value ? static_cast<size_t>(std::strtoul(value, nullptr, 10)) : 0;
  if (bytes == 0 || simWifiHeap.load()) return;
  void* block = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL);
  void* expected = nullptr;
  if (block && !simWifiHeap.compare_exchange_strong(expected, block)) heap_caps_free(block);
  LOG_INF(TAG, "Simulated Wi-Fi heap: %u bytes held, free=%u", static_cast<unsigned>(bytes), ESP.getFreeHeap());
}

void simWifiHeapRelease() {
  if (void* block = simWifiHeap.exchange(nullptr)) {
    heap_caps_free(block);
    LOG_INF(TAG, "Simulated Wi-Fi heap released, free=%u", ESP.getFreeHeap());
  }
}

// Simulator only, opt-in (test/bookfusion_e2e s18): CROSSINK_SIM_BF_STUCK_MS=N holds the first request of the
// boot for N ms without looking at the cancel, as DNS and the TCP connect do on the X4 Pro. Unset: nothing.
std::atomic<bool> simStuckDone{false};

void simStuckRequest() {
  const char* value = std::getenv("CROSSINK_SIM_BF_STUCK_MS");
  const uint32_t ms = value && *value ? static_cast<uint32_t>(std::strtoul(value, nullptr, 10)) : 0;
  if (ms == 0 || simStuckDone.exchange(true)) return;
  LOG_INF(TAG, "Simulated stuck request: %u ms", static_cast<unsigned>(ms));
  const uint32_t started = millis();
  while (millis() - started < ms) delay(20);
  LOG_INF(TAG, "Simulated stuck request over");
}

// Simulator only, opt-in (test/bookfusion_e2e s15): CROSSINK_SIM_BF_SESSION_PIN_BYTES=N makes one small
// allocation that outlives the first radio session of the boot, as the reader and the network stack make while
// the radio is up on the X4 Pro. The session policy sends it to PSRAM;
// CROSSINK_SIM_BF_OLD_SESSION_POLICY=1 models the firmware before it: the internal heap, right after the
// simulated Wi-Fi buffers, so their release leaves that block split. Never freed. Unset: nothing.
std::atomic<bool> simSessionPinMade{false};

void simSessionPin() {
  const char* value = std::getenv("CROSSINK_SIM_BF_SESSION_PIN_BYTES");
  const size_t bytes = value && *value ? static_cast<size_t>(std::strtoul(value, nullptr, 10)) : 0;
  if (bytes == 0 || simSessionPinMade.exchange(true)) return;
  const char* old = std::getenv("CROSSINK_SIM_BF_OLD_SESSION_POLICY");
  const bool internal = old && old[0] == '1';
  // The session policy: PSRAM (none when CROSSINK_SIMULATOR_PSRAM_TOTAL is unset: then nothing is held).
  const void* pin = heap_caps_malloc(bytes, internal ? MALLOC_CAP_INTERNAL : MALLOC_CAP_SPIRAM);
  LOG_INF(TAG, "Simulated session allocation: %u bytes in %s (%s)", static_cast<unsigned>(bytes),
          internal ? "internal RAM" : "PSRAM", pin ? "held" : "none");
}
#endif

// The network owner (one job at a time, or the main task between jobs) writes it; others read sessionCount.
RadioSession session;
std::atomic<uint32_t> sessionCount{0};
std::atomic<bool> sessionOpenFlag{false};
std::atomic<bool> keptRadioFlag{false};
#ifndef SIMULATOR
bool staticBuffersBefore = false;
std::atomic<bool> radioPrepared{false};
// preferPsram() .. closeSession(): TLS takes its memory from PSRAM (heapAllowsTls(), any task).
std::atomic<bool> psramPolicy{false};
// Free places prepareEventList() leaves in Arduino's network event list: WiFi.mode(WIFI_STA) adds two
// callbacks, the soft AP one, WifiSelectionActivity four (once per boot).
constexpr int kEventListRoom = 8;

void noEvent(arduino_event_id_t) {}

// esp_wifi_init() takes the PHY access lock (a newlib lock: a FreeRTOS mutex made at its first use) in
// esp_phy_modem_init(), after the driver's buffers. Reference-counted: this pair leaves the lock only.
__attribute__((noinline)) void preparePhy() {
  esp_phy_modem_init();
  esp_phy_modem_deinit();
}

// The WPA2/WPA3 handshake's mbedtls crypto runs on the AES and SHA peripherals: their shared lock, the AES
// interrupt (esp_aes_init()) and the GDMA channel pair of the AES and SHA DMA are made at the first use.
__attribute__((noinline)) void prepareAesSha() {
  unsigned char block[32] = {};
  unsigned char digest[20];
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  if (mbedtls_aes_setkey_enc(&aes, block, 128) == 0) mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, block, block);
  mbedtls_aes_free(&aes);
  mbedtls_sha1(block, sizeof(block), digest);
}

// WPA3-SAE's modular exponentiation runs on the MPI peripheral: its lock and interrupt.
__attribute__((noinline)) void prepareMpi() {
  mbedtls_mpi result;
  mbedtls_mpi base;
  mbedtls_mpi exponent;
  mbedtls_mpi modulus;
  mbedtls_mpi_init(&result);
  mbedtls_mpi_init(&base);
  mbedtls_mpi_init(&exponent);
  mbedtls_mpi_init(&modulus);
  if (mbedtls_mpi_lset(&base, 3) == 0 && mbedtls_mpi_lset(&exponent, 5) == 0 && mbedtls_mpi_lset(&modulus, 7) == 0) {
    mbedtls_mpi_exp_mod(&result, &base, &exponent, &modulus, nullptr);
  }
  mbedtls_mpi_free(&modulus);
  mbedtls_mpi_free(&exponent);
  mbedtls_mpi_free(&base);
  mbedtls_mpi_free(&result);
}

// Arduino's network event list is a std::vector that keeps its room: WiFi.mode() adds its callbacks under the
// boot malloc() policy, right after the driver's buffers, and would grow it there.
__attribute__((noinline)) void prepareEventList() {
  network_event_handle_t ids[kEventListRoom];
  for (network_event_handle_t& id : ids) id = Network.onEvent(noEvent);
  for (const network_event_handle_t id : ids) {
    if (id != 0) Network.removeEvent(id);
  }
}

// The driver's init, before WiFi.mode(WIFI_STA) (whose own esp_wifi_init() then returns ESP_OK at once):
// sdkconfig's config with Arduino's 4 static RX buffers instead of 8. sdkconfig's static TX buffers stay: a
// dynamic one comes from the driver's malloc() at each send, which prefers PSRAM in the session, and the radio
// DMA needs internal RAM (ESP-IDF pairs its own PSRAM option for Wi-Fi and LwIP,
// SPIRAM_TRY_ALLOCATE_WIFI_LWIP, with static TX buffers too).
__attribute__((noinline)) void initWifiDriver() {
  wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
  config.static_rx_buf_num = kSessionStaticRxBuffers;
  const esp_err_t err = esp_wifi_init(&config);
  if (err != ESP_OK) {
    LOG_ERR(TAG, "Wi-Fi driver init failed (0x%x), WiFi.mode() tries its own", static_cast<unsigned>(err));
  }
}
#endif

// Objects of the network stack that are made lazily and never freed: made before the session's buffers
// exist, so they cannot end up between them in the internal heap.
void createLazyNetworkObjects() {
#ifndef SIMULATOR
  // esp_netif, LwIP and the event tasks (WiFi.mode() starts them otherwise; does nothing once started).
  Network.begin();
  // This task's LwIP semaphore (the sync worker's, or the main task's on the sleep path): made at its first
  // DNS lookup or connect otherwise, inside the session. Needs LwIP started (above).
  sys_thread_sem_get();
#endif
  prepareRadio();  // once per boot (main.cpp setup() runs it first when signed in)
}

// Before WiFi.mode(WIFI_STA).
void openSession() {
  createLazyNetworkObjects();
  session.before = sampleHeap();
  session.after = HeapSample();
  session.lowest = HeapSample();
  session.open = true;
  sessionOpenFlag.store(true, std::memory_order_release);
  ++session.id;
  sessionCount.store(session.id, std::memory_order_release);
#ifndef SIMULATOR
  // Static TX buffers for WiFi.mode()'s own init too (only used when the one below failed).
  staticBuffersBefore = WiFiGenericClass::useStaticBuffers();
  WiFiGenericClass::useStaticBuffers(true);
  initWifiDriver();
#endif
}

// In a session: lowers session.lowest to the heap now (the network owner).
void noteSessionHeap() {
  if (session.open) noteMinimum(session.lowest, sampleHeap());
}

// After WiFi.mode(WIFI_STA): the driver's init (its DMA buffers) ran under the boot policy. From here on every
// malloc() prefers PSRAM, of every task: the connection, LwIP, TLS and whatever the reader allocates meanwhile.
// DMA buffers, task stacks and FreeRTOS objects ask for internal RAM explicitly and stay there. closeSession()
// restores the boot policy.
void preferPsram() {
  if (!session.open) return;
  session.lowest = sampleHeap();
#ifndef SIMULATOR
  heap_caps_malloc_extmem_enable(0);
  psramPolicy.store(true, std::memory_order_release);
#endif
}

void closeSession() {
  if (!session.open) return;
#ifndef SIMULATOR
  psramPolicy.store(false, std::memory_order_release);
  heap_caps_malloc_extmem_enable(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL);  // as esp32-hal-psram.c sets it at boot
  WiFiGenericClass::useStaticBuffers(staticBuffersBefore);
#endif
  session.open = false;
  sessionOpenFlag.store(false, std::memory_order_release);
  session.after = sampleHeap();
  LOG_INF(TAG, "Radio session %u off: largest internal block %u -> %u (lowest %u), free %u -> %u (lowest %u)",
          static_cast<unsigned>(session.id), static_cast<unsigned>(session.before.internalMaxAlloc),
          static_cast<unsigned>(session.after.internalMaxAlloc), static_cast<unsigned>(session.lowest.internalMaxAlloc),
          static_cast<unsigned>(session.before.internalFree), static_cast<unsigned>(session.after.internalFree),
          static_cast<unsigned>(session.lowest.internalFree));
}

}  // namespace

HeapSample sampleHeap() {
  HeapSample sample;
  sample.internalFree = ESP.getFreeHeap();
  sample.internalMaxAlloc = ESP.getMaxAllocHeap();
  sample.psramFree = ESP.getFreePsram();
  return sample;
}

void noteMinimum(HeapSample& min, const HeapSample& now) {
  min.internalFree = std::min(min.internalFree, now.internalFree);
  min.internalMaxAlloc = std::min(min.internalMaxAlloc, now.internalMaxAlloc);
  min.psramFree = std::min(min.psramFree, now.psramFree);
}

bool heapAllowsTls() {
  trust::TlsHeap now;
  now.internalFree = ESP.getFreeHeap();
  now.internalBlock = ESP.getMaxAllocHeap();
  bool psramPreferred = false;
  uint32_t verifyBytes = tls::kVerifyHeapBytes;
#ifndef SIMULATOR
  now.psramFree = ESP.getFreePsram();
  now.psramBlock = ESP.getMaxAllocPsram();
  psramPreferred = psramPolicy.load(std::memory_order_acquire);
#else
  verifyBytes = 0;  // the simulator verifies with the host's TLS library and the host's memory
#endif
  return trust::heapAllowsTls(now, {kMinFreeHeapForTls, kMinMaxAllocForTls, kSessionStaticTxBytes}, psramPreferred,
                              verifyBytes);
}

void prepareRadio() {
#ifndef SIMULATOR
  if (radioPrepared.exchange(true)) return;
  const HeapSample before = sampleHeap();
  preparePhy();
  prepareAesSha();
  prepareMpi();
  prepareEventList();
  const HeapSample after = sampleHeap();
  LOG_INF(TAG, "Radio objects made: %d bytes of internal RAM, largest block %u -> %u",
          static_cast<int>(before.internalFree) - static_cast<int>(after.internalFree),
          static_cast<unsigned>(before.internalMaxAlloc), static_cast<unsigned>(after.internalMaxAlloc));
#endif
}

int send(freeink::SecureHttpClient* session, const char* method, const char* path, const char* body,
         const size_t bodyLength, const std::string& token, String& out, const AbortFn& abort,
         const uint32_t deadlineMs) {
  if (abort && abort()) return kNotSent;
  uint32_t timeoutMs = kHttpTimeoutMs;
  if (deadlineMs != 0) {
    const int32_t left = static_cast<int32_t>(deadlineMs - millis());
    if (left <= 0) return kNotSent;
    timeoutMs = std::min<uint32_t>(timeoutMs, static_cast<uint32_t>(left));
  }
  if (!heapAllowsTls()) {
    LOG_ERR(TAG, "Low heap for TLS (%u free, %u max block)", static_cast<unsigned>(ESP.getFreeHeap()),
            static_cast<unsigned>(ESP.getMaxAllocHeap()));
    return kLowMemory;
  }
#ifdef SIMULATOR
  simStuckRequest();
  if (abort && abort()) return kNotSent;
#endif
  // Heap strings keep this frame small: pluginhttp::request takes std::string arguments.
  std::string url(api::kUrlBufferSize, '\0');
  if (!api::buildUrl(path, &url[0], url.size())) {
    LOG_ERR(TAG, "Request path too long");
    return -1;
  }
  url.resize(std::strlen(url.c_str()));
  pluginhttp::Headers headers;
  headers.reserve(3);
  headers.emplace_back("Accept", api::kAcceptHeader);
  if (bodyLength > 0) headers.emplace_back("Content-Type", api::kContentType);
  headers.emplace_back("Authorization", bearerHeaderValue(token));
  const std::string methodText(method);
  const std::string bodyText(body ? body : "", body ? bodyLength : 0);
  // pluginhttp sets its own User-Agent ("CrossInk"); a second header would be sent twice.
  const int status = pluginhttp::request(session, url, methodText, bodyText, headers, out, api::kMaxResponseBytes,
                                         nullptr, abort, timeoutMs);
  for (auto& header : headers) wipeString(header.second);
  noteSessionHeap();
  return status;
}

void WifiCredentialCopy::wipe() {
  wipeString(ssid);
  wipeString(password);
}

bool copySavedCredential(WifiCredentialCopy& out) {
  out.wipe();
  const std::string last = WIFI_STORE.getLastConnectedSsid();
  if (last.empty()) return false;
  auto credential = WIFI_STORE.findCredential(last);
  if (!credential || credential->ssid.empty()) return false;
  out.ssid = credential->ssid;
  out.password = credential->password;
  wipeString(credential->password);
  return true;
}

bool hasSavedCredential() {
  const std::string last = WIFI_STORE.getLastConnectedSsid();
  if (last.empty()) return false;
  auto credential = WIFI_STORE.findCredential(last);
  if (!credential) return false;
  wipeString(credential->password);
  return true;
}

const char* wifiResultName(const WifiResult result) {
  switch (result) {
    case WifiResult::AlreadyConnected:
      return "already";
    case WifiResult::Connected:
      return "connected";
    case WifiResult::Failed:
      return "failed";
    case WifiResult::Aborted:
      return "aborted";
    case WifiResult::RadioBusy:
      return "radio_busy";
  }
  return "?";
}

bool radioHeldByOther() { return WiFi.getMode() != WIFI_MODE_NULL && WiFi.status() != WL_CONNECTED; }

WifiResult bringUp(const WifiCredentialCopy& credential, const uint32_t timeoutMs, const AbortFn& abort) {
  if (radioRevoked()) return WifiResult::Aborted;
  if (WiFi.status() == WL_CONNECTED) return WifiResult::AlreadyConnected;
  if (radioHeldByOther()) return WifiResult::RadioBusy;
  if (credential.ssid.empty()) return WifiResult::Failed;
  // Credentials are managed by WifiCredentialStore; keep the SDK's NVS copy out of it.
  WiFi.persistent(false);
  openSession();
  WiFi.mode(WIFI_STA);
  preferPsram();
#ifdef SIMULATOR
  simWifiHeapTake();
  simSessionPin();
#endif
  WiFi.begin(credential.ssid.c_str(), credential.password.c_str());
  const uint32_t started = millis();
  while (WiFi.status() != WL_CONNECTED) {
    resetTaskWatchdogIfSubscribed();
    if (abort && abort()) {
      tearDown();
      return WifiResult::Aborted;
    }
    if (millis() - started >= timeoutMs) {
      LOG_ERR(TAG, "Wi-Fi did not connect within %u ms", static_cast<unsigned>(timeoutMs));
      tearDown();
      return WifiResult::Failed;
    }
    delay(WIFI_POLL_MS);
  }
  noteSessionHeap();
  trustedtime::startSync();
  return WifiResult::Connected;
}

void tearDown() {
  noteSessionHeap();
  // Revoked: the radio belongs to another owner now (its session still ends: the PSRAM policy is undone).
  if (radioRevoked()) {
    closeSession();
    return;
  }
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
#ifdef SIMULATOR
  simWifiHeapRelease();
#endif
  closeSession();
}

RadioSession radioSession() { return session; }

uint32_t radioSessionsThisBoot() { return sessionCount.load(std::memory_order_acquire); }

bool radioSessionOpen() { return sessionOpenFlag.load(std::memory_order_acquire); }

void noteRadioKept() { keptRadioFlag.store(true, std::memory_order_release); }
bool takeKeptRadio() { return keptRadioFlag.exchange(false, std::memory_order_acq_rel); }

void revokeRadio() { radioRevokedFlag.store(true, std::memory_order_release); }
void clearRadioRevoked() { radioRevokedFlag.store(false, std::memory_order_release); }
bool radioRevoked() { return radioRevokedFlag.load(std::memory_order_acquire); }

}  // namespace net
}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
