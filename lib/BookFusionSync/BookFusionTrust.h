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

// Wait budget bookkeeping (millis() arithmetic, wrap-safe). Not thread-safe: the caller keeps its own lock
// or atomics.
struct ClockWait {
  bool timedOut = false;
  uint32_t timedOutAtMs = 0;

  // Milliseconds a request starting at `nowMs` may wait for the clock (0: fail at once). Never longer than
  // the request's own time limit `requestTimeoutMs`: a delivery before sleep has only what is left of its
  // deadline, and the clock wait must not run past it.
  uint32_t budget(const uint32_t nowMs, const uint32_t requestTimeoutMs) const {
    if (timedOut && static_cast<uint32_t>(nowMs - timedOutAtMs) < kClockRetryMs) return 0;
    return requestTimeoutMs < kClockWaitMs ? requestTimeoutMs : kClockWaitMs;
  }
  void noteTimeout(const uint32_t nowMs) {
    timedOut = true;
    timedOutAtMs = nowMs;
  }
  void noteReady() { timedOut = false; }
};

}  // namespace trust
}  // namespace bookfusion
