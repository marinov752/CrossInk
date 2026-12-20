// Link-time stand-ins for the firmware pieces the probe does not build: trusted time, the BookFusion store's
// save, FreeRTOS tasks (a std::thread runs the sync worker, as the BFSync task does on the device), the
// reader-stats / sync-pending hooks ClippingStore.cpp calls (as test/bookfusion_bridge does), and the Wi-Fi
// driver, PHY and mbedtls hardware crypto with the objects they make lazily (the end of this file).

#include <AllocProbe.h>
#include <ArduinoJson.h>
#include <BookFusionStore.h>
#include <HalStorage.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <esp_phy_init.h>
#include <esp_wifi.h>
#include <freertos/task.h>
#include <lwip/sys.h>
#include <mbedtls/aes.h>
#include <mbedtls/bignum.h>
#include <mbedtls/sha1.h>

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "activities/reader/ReadingStatsUtils.h"
#include "sync/SyncPending.h"

// ---- trusted time --------------------------------------------------------------------------------------
std::atomic<int64_t> probeNow{1797000000};  // 2026-12 (advanced by the driver between opens)

namespace trustedtime {
int64_t trustedNow() { return probeNow.load(); }
// On the device this starts SNTP (configTzTime) on the first connect of a boot; see the report notes.
void startSync() {}
void note() {}
}  // namespace trustedtime

// ---- BookFusionStore ------------------------------------------------------------------------------------
void BookFusionStore::setLastStatus(const char* text, const uint32_t epoch) {
  // assignBounded(): std::string::assign (reallocates only when the text outgrows the capacity).
  const char* s = text ? text : "";
  lastStatus.assign(s, strnlen(s, 96));
  lastStatusEpoch = epoch;
}

bool BookFusionStore::saveToFile() {
  // The firmware serializes the store with ArduinoJson and writes it through PersistableStore.
  JsonDocument doc;
  doc["token"] = "obfuscated-token-base64-of-typical-length-for-the-probe-000000000000";
  doc["accountId"] = accountId;
  doc["username"] = username;
  doc["openSync"] = static_cast<int>(openSync);
  doc["closeSync"] = static_cast<int>(closeSync);
  doc["syncHighlights"] = syncHighlights;
  doc["needsRelink"] = needsRelink;
  doc["lastStatus"] = lastStatus;
  doc["lastStatusEpoch"] = lastStatusEpoch;
  doc["wifiFailEpoch"] = wifiFailEpoch;
  std::string json;
  serializeJson(doc, json);
  HalFile file;
  if (!Storage.openFileForWrite("BFS", "/.crosspoint/bookfusion.json", file)) return false;
  file.write(json.data(), json.size());
  file.close();
  return true;
}

// ---- FreeRTOS on std::thread ------------------------------------------------------------------------------
namespace {
struct ProbeTask {
  TaskFunction_t fn = nullptr;
  void* param = nullptr;
  std::mutex m;
  std::condition_variable cv;
  uint32_t notified = 0;
};
ProbeTask* workerTask = nullptr;
}  // namespace

TaskHandle_t xTaskCreateStatic(TaskFunction_t fn, const char* name, uint32_t, void* param, UBaseType_t, StackType_t*,
                               StaticTask_t*) {
  PROBE_MUTE;  // the task's stack and TCB are static on the device (xTaskCreateStatic)
  auto* task = new ProbeTask();
  task->fn = fn;
  task->param = param;
  workerTask = task;
  std::string taskName = name ? name : "task";
  std::thread([task, taskName]() {
    probe::setThreadName("worker");
    (void)taskName;
    task->fn(task->param);
  }).detach();
  return task;
}

TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t fn, const char* name, uint32_t depth, void* param,
                                           UBaseType_t prio, StackType_t* stack, StaticTask_t* tcb, BaseType_t) {
  return xTaskCreateStatic(fn, name, depth, param, prio, stack, tcb);
}

BaseType_t xTaskNotify(TaskHandle_t handle, uint32_t, eNotifyAction) {
  auto* task = static_cast<ProbeTask*>(handle);
  {
    std::lock_guard<std::mutex> lock(task->m);
    ++task->notified;
  }
  task->cv.notify_one();
  return pdPASS;
}

uint32_t ulTaskNotifyTake(BaseType_t clearOnExit, TickType_t) {
  ProbeTask* task = workerTask;
  std::unique_lock<std::mutex> lock(task->m);
  task->cv.wait(lock, [task] { return task->notified > 0; });
  const uint32_t value = task->notified;
  task->notified = clearOnExit ? 0 : value - 1;
  return value;
}

UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 4096; }

// ---- hooks of ClippingStore.cpp (no-ops, as in test/bookfusion_bridge) --------------------------------------
bool ReadingStatsDate::isValid() const { return false; }
uint32_t readingStatsDayIndex(const ReadingStatsDate&) { return 0; }
void SyncPending::SessionMarker::mark(const std::string&, uint8_t) {}

// ---- LwIP per-thread semaphore (stubs/lwip/sys.h) --------------------------------------------------------
// xSemaphoreCreateBinary() of the ESP-IDF port: about 80 bytes of internal RAM per task, never freed.
sys_sem_t* sys_thread_sem_get() {
  static thread_local sys_sem_t* sem = nullptr;
  if (!sem) {
    probe::ExplicitInternal internal;
    sem = static_cast<sys_sem_t*>(std::malloc(80));
  }
  return sem;
}

// ---- the Wi-Fi driver, the PHY and the handshake's crypto (stubs/esp_wifi.h, esp_phy_init.h, mbedtls/) -----
// The objects ESP-IDF makes lazily at their first use and never frees, in internal RAM (FreeRTOS objects,
// interrupt handles, GDMA channels: ExplicitInternal). Sizes are rough ESP32 sizes; only where and when they
// are made matters. prepareRadio() makes them before a radio session; the modeled driver otherwise makes them
// inside it, after its buffers.
namespace {
std::mutex lazyMutex;
bool ignoreWarmup = false;
thread_local int driverDepth = 0;
bool wifiInited = false;
wifi_init_config_t driverConfig = {};
int phyRefs = 0;
void* phyRegisterBackup = nullptr;
void* phyAccessLock = nullptr;
void* shaAesLock = nullptr;
void* aesInterrupt = nullptr;
void* cryptoGdmaTx = nullptr;
void* cryptoGdmaRx = nullptr;
void* mpiLock = nullptr;
void* mpiInterrupt = nullptr;

void makeLazy(void*& slot, const size_t bytes) {
  if (probeIgnoresCall()) return;
  std::lock_guard<std::mutex> lock(lazyMutex);
  if (slot) return;
  probe::ExplicitInternal internal;
  slot = std::malloc(bytes);
}
}  // namespace

void probeIgnoreWarmup(const bool ignore) { ignoreWarmup = ignore; }
bool probeIgnoresCall() { return ignoreWarmup && driverDepth == 0; }
ProbeDriverScope::ProbeDriverScope() { ++driverDepth; }
ProbeDriverScope::~ProbeDriverScope() { --driverDepth; }

// esp_phy_modem_init(): _lock_acquire(&s_phy_access_lock) makes the lock; at reference 0 the register backup
// (s_phy_digital_regs_mem, DMA) is allocated, and freed again by the deinit at reference 0.
void esp_phy_modem_init() {
  if (probeIgnoresCall()) return;
  makeLazy(phyAccessLock, 88);
  std::lock_guard<std::mutex> lock(lazyMutex);
  if (phyRefs++ == 0) {
    probe::ExplicitInternal internal;
    phyRegisterBackup = std::malloc(84);
  }
}

void esp_phy_modem_deinit() {
  if (probeIgnoresCall()) return;
  std::lock_guard<std::mutex> lock(lazyMutex);
  if (phyRefs > 0 && --phyRefs == 0) {
    std::free(phyRegisterBackup);
    phyRegisterBackup = nullptr;
  }
}

esp_err_t esp_wifi_init(const wifi_init_config_t* config) {
  if (wifiInited) return ESP_OK;
  ProbeDriverScope driver;
  wifiInited = true;
  driverConfig = *config;
  probeRadio(true);  // esp_wifi_init_internal(): the driver's buffers
  esp_phy_modem_init();
  return ESP_OK;
}

esp_err_t esp_wifi_deinit() {
  if (!wifiInited) return 1;  // ESP_ERR_WIFI_NOT_INIT
  ProbeDriverScope driver;
  esp_phy_modem_deinit();
  wifiInited = false;
  probeRadio(false);
  return ESP_OK;
}

const wifi_init_config_t& probeWifiDriverConfig() { return driverConfig; }

// esp_aes_init(): esp_aes_intr_alloc() (CONFIG_MBEDTLS_AES_USE_INTERRUPT).
void mbedtls_aes_init(mbedtls_aes_context* ctx) {
  std::memset(ctx, 0, sizeof(*ctx));
  makeLazy(aesInterrupt, 48);
}

void mbedtls_aes_free(mbedtls_aes_context* ctx) { std::memset(ctx, 0, sizeof(*ctx)); }

int mbedtls_aes_setkey_enc(mbedtls_aes_context* ctx, const unsigned char* key, const unsigned int keybits) {
  if (keybits != 128 && keybits != 256) return -0x20;  // MBEDTLS_ERR_AES_INVALID_KEY_LENGTH
  std::memcpy(ctx->key, key, keybits / 8);
  ctx->keyBytes = static_cast<unsigned char>(keybits / 8);
  return 0;
}

// esp_aes_crypt_ecb(): the SHA/AES lock and the AES DMA (the crypto GDMA channel pair, made at the first use).
int mbedtls_aes_crypt_ecb(mbedtls_aes_context*, int, const unsigned char input[16], unsigned char output[16]) {
  makeLazy(shaAesLock, 88);
  makeLazy(cryptoGdmaTx, 112);
  makeLazy(cryptoGdmaRx, 112);
  std::memmove(output, input, 16);
  return 0;
}

int mbedtls_sha1(const unsigned char*, size_t, unsigned char output[20]) {
  makeLazy(shaAesLock, 88);
  std::memset(output, 0, 20);
  return 0;
}

void mbedtls_mpi_init(mbedtls_mpi* X) { *X = mbedtls_mpi{1, 0, nullptr}; }

void mbedtls_mpi_free(mbedtls_mpi* X) {
  std::free(X->p);
  *X = mbedtls_mpi{1, 0, nullptr};
}

int mbedtls_mpi_lset(mbedtls_mpi* X, const mbedtls_mpi_sint z) {
  if (!X->p) {
    X->p = static_cast<mbedtls_mpi_uint*>(std::calloc(1, sizeof(mbedtls_mpi_uint)));
    if (!X->p) return -0x0010;  // MBEDTLS_ERR_MPI_ALLOC_FAILED
    X->n = 1;
  }
  X->p[0] = static_cast<mbedtls_mpi_uint>(z < 0 ? -z : z);
  X->s = z < 0 ? -1 : 1;
  return 0;
}

// esp_mpi_exp_mod(): the MPI lock and esp_mpi_isr_initialise() (CONFIG_MBEDTLS_MPI_USE_INTERRUPT).
int mbedtls_mpi_exp_mod(mbedtls_mpi* X, const mbedtls_mpi*, const mbedtls_mpi*, const mbedtls_mpi*, mbedtls_mpi*) {
  makeLazy(mpiLock, 88);
  makeLazy(mpiInterrupt, 48);
  return mbedtls_mpi_lset(X, 1);
}

// The supplicant's crypto in a WPA2-PSK connect (PBKDF2 and the EAPOL MIC: HMAC-SHA-1; the group key unwrap:
// AES) and a WPA3-SAE one (the commit's modular exponentiation).
void probeWpaHandshake() {
  unsigned char block[64] = {};
  unsigned char digest[20];
  mbedtls_sha1(block, sizeof(block), digest);
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  if (mbedtls_aes_setkey_enc(&aes, block, 128) == 0) mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, block, block);
  mbedtls_aes_free(&aes);
  mbedtls_mpi x;
  mbedtls_mpi a;
  mbedtls_mpi_init(&x);
  mbedtls_mpi_init(&a);
  if (mbedtls_mpi_lset(&a, 2) == 0) mbedtls_mpi_exp_mod(&x, &a, &a, &a, nullptr);
  mbedtls_mpi_free(&a);
  mbedtls_mpi_free(&x);
}
