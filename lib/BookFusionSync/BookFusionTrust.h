#pragma once

// Who the firmware accepts as BookFusion (pure: no Arduino, no network).
//
// Every request to BookFusion carries the sign-in token, and the highlight requests carry note text. The
// connection is therefore accepted only when the server proves it is www.bookfusion.com with a certificate
// that chains to one of the certificate authorities pinned here, the certificate names the host, and its
// dates are valid. Anything else fails closed: the request is not sent and the sync reports a network error.
//
// Pinned roots (BookFusionTrust.cpp), read from one anonymous handshake with www.bookfusion.com:443 on
// 2026-12-20 (leaf "bookfusion.com" <- "Sectigo Public Server Authentication CA DV R36" <- root R46):
//   1. Sectigo Public Server Authentication Root R46 (self-signed, valid to 2046-03-21)
//      SHA-256 7B:B6:47:A6:2A:EE:AC:88:BF:25:7A:A5:22:D0:1F:FE:A3:95:E0:AB:45:C7:3F:93:F6:56:54:EC:38:F2:5A:06
//   2. USERTrust RSA Certification Authority (valid to 2038-01-18), which cross-signs root R46: the server
//      sends that cross-signed R46, so either root completes the chain.
//      SHA-256 E7:93:C9:B0:2F:D8:AA:13:E2:1C:31:22:8A:CC:B0:81:19:64:3B:74:9C:89:89:64:B1:74:6D:46:C3:D4:CB:D2
// The roots are pinned, not the server certificate (renewed every few months) or the intermediate. If
// BookFusion moves to another authority, sync stops with a certificate error until the pins are updated here
// (test/bookfusion_sync/trust_pins_check.py lists what to change).

#include <cstddef>
#include <cstdint>

namespace bookfusion {
namespace trust {

// The pinned roots as concatenated PEM blocks (static storage: TLS clients keep the pointer).
extern const char kPinnedRootsPem[];
inline constexpr size_t kPinnedRootCount = 2;

// True when `url` is an https URL whose host is www.bookfusion.com or bookfusion.com. The host is read the
// way the HTTP client reads it (freeink::SecureHttpClient::parseUrl): the authority ends at the first of
// / ? #, userinfo before the last '@' and a ":port" are dropped; the comparison ignores case.
bool isPinnedUrl(const char* url);

// The certificate dates can only be checked against a clock that was set. No real time is earlier than the
// day the roots above were pinned (2026-12-01T00:00:00Z), so an earlier clock was never set, or was restored
// from far in the past.
inline constexpr int64_t kMinClockEpoch = 1796083200;
constexpr bool clockReady(const int64_t nowEpoch) { return nowEpoch >= kMinClockEpoch; }

// How long one request may wait for the network time when the clock is not ready, and how long later
// requests do not wait again after a wait ran out (so a network without time service costs one wait, not
// one per request).
inline constexpr uint32_t kClockWaitMs = 8000;
inline constexpr uint32_t kClockRetryMs = 60000;

// Memory the TLS library takes, on top of an unverified handshake, to hold the pinned roots and check the
// chain BookFusion sends (RSA-4096 roots, an RSA-3072 intermediate, SHA-384 signatures; the big numbers are
// heap blocks in the device's wolfSSL build). Measured with the device's wolfSSL source and configuration
// built for the host (32-bit): 22.6 KB at the peak, largest block 5.4 KB (test/bookfusion_tls, which fails when the
// need grows past this figure). Not measured on the device.
inline constexpr uint32_t kPinnedVerifyHeapBytes = 28000;

// The heap check before a TLS handshake. `floor` is what an unverified handshake needs in internal RAM (free
// bytes and largest block) and the internal bytes a radio session's static TX buffers hold.
struct TlsHeap {
  uint32_t internalFree = 0;
  uint32_t internalBlock = 0;
  uint32_t psramFree = 0;
  uint32_t psramBlock = 0;
};
struct TlsHeapFloor {
  uint32_t free = 0;
  uint32_t block = 0;
  uint32_t sessionTxBytes = 0;
};
// True when the handshake may start. `verifyBytes` is the extra need of the certificate check (0 when the
// connection is not verified); with 0 this is the check as it was before certificates were verified.
//  - Internal RAM meets the floor: the certificate check must fit as well, in the internal RAM above the
//    floor or in PSRAM (malloc() on the X4 Pro takes PSRAM when internal RAM cannot serve a request, and
//    prefers it in a radio session).
//  - Otherwise only in a radio session whose malloc() prefers PSRAM (`psramPreferred`): TLS then takes its
//    memory from PSRAM, which must hold the floor and the certificate check; internal RAM must meet the
//    floor less the session's static TX buffers.
constexpr bool heapAllowsTls(const TlsHeap& now, const TlsHeapFloor& floor, const bool psramPreferred,
                             const uint32_t verifyBytes) {
  if (now.internalFree >= floor.free && now.internalBlock >= floor.block) {
    return now.internalFree - floor.free >= verifyBytes ||
           (now.psramFree >= verifyBytes && now.psramBlock >= floor.block);
  }
  if (!psramPreferred) return false;
  return now.internalFree + floor.sessionTxBytes >= floor.free &&
         now.internalBlock + floor.sessionTxBytes >= floor.block &&
         now.psramFree >= floor.free + verifyBytes && now.psramBlock >= floor.block;
}

// A clock that passes clockReady() can still be old: after a power-off the firmware restores the time it
// saved before (trustedtime), which is behind by as long as the device was off. A server certificate renewed
// meanwhile is "not valid yet" against it. So the first BookFusion request after such a start gives the
// network time this long to arrive, and never more than half of the request's own time limit; after that it
// goes on with the restored clock (a network without a time service must not stop the sync).
inline constexpr uint32_t kRestoredClockWaitMs = 3000;
constexpr uint32_t restoredClockWait(const uint32_t requestTimeoutMs) {
  return requestTimeoutMs / 2 < kRestoredClockWaitMs ? requestTimeoutMs / 2 : kRestoredClockWaitMs;
}

// What is left of a request's time limit after it waited `waitedMs` for the clock: the wait is part of the
// limit, so a delivery before sleep ends at its deadline whether or not the network time came. 0: do not
// connect.
constexpr uint32_t timeLeftAfterClockWait(const uint32_t requestTimeoutMs, const uint32_t waitedMs) {
  return waitedMs >= requestTimeoutMs ? 0 : requestTimeoutMs - waitedMs;
}

// Wait budget bookkeeping (millis() arithmetic, wrap-safe). Not thread-safe: the caller keeps its own lock
// or atomics.
struct ClockWait {
  bool timedOut = false;
  uint32_t timedOutAtMs = 0;
  // Waited in earlier waits that a stop cut off (a page layout takes the radio from a sync, the book is
  // closed), and when the last of them ended. Such a wait is part of the one wait: the next request waits
  // only for the rest, so a sync that is cut off again and again does not start a full wait each time.
  uint32_t spentMs = 0;
  uint32_t spentAtMs = 0;

  // Milliseconds a request starting at `nowMs` may wait for the clock (0: fail at once). Never longer than
  // the request's own time limit `requestTimeoutMs`: a delivery before sleep has only what is left of its
  // deadline, and the clock wait must not run past it.
  uint32_t budget(const uint32_t nowMs, const uint32_t requestTimeoutMs) const {
    if (timedOut && static_cast<uint32_t>(nowMs - timedOutAtMs) < kClockRetryMs) return 0;
    const uint32_t left = kClockWaitMs - spentRecently(nowMs);
    return requestTimeoutMs < left ? requestTimeoutMs : left;
  }
  void noteTimeout(const uint32_t nowMs) {
    timedOut = true;
    timedOutAtMs = nowMs;
    spentMs = 0;
  }
  // A stop ended a wait after `waitedMs`. When the cut-off waits add up to the whole wait, it has run out.
  void noteCutOff(const uint32_t nowMs, const uint32_t waitedMs) {
    const uint32_t before = spentRecently(nowMs);
    if (waitedMs >= kClockWaitMs - before) {
      noteTimeout(nowMs);
      return;
    }
    spentMs = before + waitedMs;
    spentAtMs = nowMs;
  }
  void noteReady() {
    timedOut = false;
    spentMs = 0;
  }

 private:
  // Cut-off waits older than kClockRetryMs no longer count (as a wait that ran out is tried again then).
  uint32_t spentRecently(const uint32_t nowMs) const {
    if (static_cast<uint32_t>(nowMs - spentAtMs) >= kClockRetryMs) return 0;
    return spentMs < kClockWaitMs ? spentMs : kClockWaitMs;
  }
};

}  // namespace trust
}  // namespace bookfusion
