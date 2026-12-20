#pragma once

// BookFusion transport and Wi-Fi helpers (DESIGN.md §5.3). Network only: no
// SD, no Epub, no renderer, so the sync worker task may call everything here
// except copySavedCredential() (main task: it reads WifiCredentialStore).
//
// Never log the token, the Authorization header or the device code.

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <WString.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace freeink {
class SecureHttpClient;
}

namespace bookfusion {
namespace net {

inline constexpr uint32_t kHttpTimeoutMs = 8000;
inline constexpr uint32_t kWifiConnectMs = 6000;
// TLS handshake floor, same values as KOReaderSyncClient's MIN_FREE_HEAP_FOR_TLS
// and MIN_MAX_ALLOC_HEAP_FOR_TLS (BookFusionAuthActivity asks heapAllowsTls()).
inline constexpr uint32_t kMinFreeHeapForTls = 35000;
inline constexpr uint32_t kMinMaxAllocForTls = 20000;
// The Wi-Fi driver config of a radio session on the X4 Pro (see RadioSession):
// static RX buffers as Arduino's default config (the one this firmware used
// before radio sessions) and sdkconfig's static TX buffers (8), about 1.6 KB of
// internal RAM each while the radio is on.
inline constexpr int kSessionStaticRxBuffers = 4;
inline constexpr uint32_t kSessionStaticTxBytes = 8 * 1600;
// send() results besides HTTP statuses (pluginhttp uses -1 for transport failures).
inline constexpr int kLowMemory = -2;  // bookfusion::STATUS_LOW_MEMORY: not sent
inline constexpr int kNotSent = -3;    // cancelled before sending

using AbortFn = std::function<bool()>;

struct HeapSample {
  uint32_t internalFree = 0;
  uint32_t internalMaxAlloc = 0;
  uint32_t psramFree = 0;
};
HeapSample sampleHeap();
// Lowers each field of `min` to `now` where `now` is smaller.
void noteMinimum(HeapSample& min, const HeapSample& now);
// The TLS floor (kMinFreeHeapForTls, kMinMaxAllocForTls) in internal RAM. In a
// radio session on the X4 Pro, whose malloc() prefers PSRAM, TLS takes its
// memory from PSRAM instead: then PSRAM must meet the floor, and internal RAM
// the floor less the static TX buffers the session holds there (so a heap state
// that met the floor with Arduino's dynamic TX buffers still does). The
// certificate check of a pinned connection needs tls::kVerifyHeapBytes more, in
// internal RAM above the floor or in PSRAM (trust::heapAllowsTls()).
bool heapAllowsTls();

// One BookFusion API request: Accept, Content-Type (with a body) and
// Authorization headers, kMaxResponseBytes cap, abortable. The timeout is 8 s,
// or the time left until `deadlineMs` (millis(), 0 = none) when that is
// sooner: it also bounds DNS and the TCP connect, which do not poll `abort`.
// Returns the HTTP status (4xx/5xx included), -1 on a transport failure,
// kLowMemory when the heap is below the TLS floor, kNotSent when aborted first
// (or the deadline passed).
int send(freeink::SecureHttpClient* session, const char* method, const char* path, const char* body, size_t bodyLength,
         const std::string& token, String& out, const AbortFn& abort, uint32_t deadlineMs);

struct WifiCredentialCopy {
  std::string ssid;
  std::string password;
  void wipe();
};
// Main task: the last connected network's saved credential (no UI, no scan).
bool copySavedCredential(WifiCredentialCopy& out);
bool hasSavedCredential();

// RadioBusy: another owner holds the radio (see radioHeldByOther()); nothing
// was touched and it is not a Wi-Fi failure (no backoff).
enum class WifiResult : uint8_t { AlreadyConnected, Connected, Failed, Aborted, RadioBusy };
const char* wifiResultName(WifiResult result);
// Connected or AlreadyConnected: requests can be sent.
inline bool wifiUsable(const WifiResult result) {
  return result == WifiResult::Connected || result == WifiResult::AlreadyConnected;
}
// The radio is on but not a connected station: an ESP-NOW screen (Nearby
// transfer/position/stats sync), the file-transfer hotspot, or a connection
// some screen is still making. BookFusion then leaves it alone.
bool radioHeldByOther();
// Station mode on the saved network, polled until connected, `timeoutMs` or
// abort. On failure the radio is switched off again (unless revoked).
WifiResult bringUp(const WifiCredentialCopy& credential, uint32_t timeoutMs, const AbortFn& abort);
// Only for a connection bringUp() made (WifiResult::Connected). Does nothing
// once the radio was revoked (except ending the radio session below).
void tearDown();

// One radio session of BookFusion: from bringUp() switching the radio on to the
// tearDown() that switches it off (a kept radio lasts into the follow-up job).
// The X4 Pro starts the Wi-Fi driver itself (kSessionStaticRxBuffers static RX
// and static TX buffers) and, once the driver is up, sends the ordinary
// malloc() of every task to PSRAM first until the radio is off
// (heap_caps_malloc_extmem_enable(0)). Without it the Wi-Fi, LwIP and TLS
// blocks fill the largest internal block, small allocations that live on (the
// reader's among them) land in the gaps between them, and after tear-down that
// block stays split until a reboot: the reader's background chapter layout then
// never gets its 32 KB block. Objects the network stack makes lazily at a
// session and never frees are made before the driver's buffers (prepareRadio()).
// `before` is sampled just before the radio comes up, `after` right after it is
// off, `lowest` holds the lowest samples while it was on (after the driver's
// init, at each request and before tear-down). `id` counts the sessions of this
// boot (0: none yet).
struct RadioSession {
  HeapSample before;
  HeapSample after;
  HeapSample lowest;
  uint32_t id = 0;
  bool open = false;
};
// The last session. Main task, while no job runs (the job owns it meanwhile).
RadioSession radioSession();
// Sessions this boot so far (any task).
uint32_t radioSessionsThisBoot();
// A session is open: BookFusion has the radio on (any task).
bool radioSessionOpen();

// A radio a finished job left on for its follow-up job. Whoever takes the claim owns its
// tear-down (or hands it to the follow-up job): the main task, or the sync worker when a page
// layout needs the memory (SyncWorker::requestRadioOff()). Any task.
void noteRadioKept();
bool takeKeptRadio();

// Makes the objects of the network stack that a radio session would otherwise
// make lazily, after the Wi-Fi driver's buffers, and never free: the PHY access
// lock (esp_wifi_init()), the crypto peripherals' locks, interrupts and shared
// DMA channels (the WPA2/WPA3 handshake) and the room of Arduino's network
// event list (WiFi.mode() adds its callbacks). Once per boot: main.cpp setup()
// calls it before the reader starts (signed in), the first radio session before
// the driver's init otherwise. X4 Pro only (nothing in the simulator).
void prepareRadio();

// Radio revocation (main task): another owner took the radio while a worker
// job was still running (a cancel that timed out, or an ESP-NOW screen). The
// job then makes no further WiFi.* calls, tear-down included; its requests
// fail on their own. Cleared before the next job starts.
void revokeRadio();
void clearRadioRevoked();
bool radioRevoked();

}  // namespace net
}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
