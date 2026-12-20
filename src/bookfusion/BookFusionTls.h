#pragma once

// Certificate check for every connection to BookFusion (see lib/BookFusionSync/BookFusionTrust.h for the
// pinned authorities and why). pluginhttp's transport calls prepare() before it connects, so the sync, the
// highlight sync, the sign-in screens and the BookFusion plugin all get it.

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

// Build switch. 1 (default): BookFusion connections verify the server certificate against the pinned roots,
// check the host name and the dates, and fail closed. 0: the connection is encrypted but not verified, as
// CrossInk does for every other server (only for a build that must work behind a TLS-inspecting network).
#ifndef CROSSINK_BOOKFUSION_TLS_PINNING
#define CROSSINK_BOOKFUSION_TLS_PINNING 1
#endif

#include <BookFusionTrust.h>

#include <cstdint>
#include <functional>
#include <string>

namespace freeink {
class SecureHttpClient;
}

namespace bookfusion {
namespace tls {

// What the heap check before a BookFusion handshake adds for the certificate check (bookfusion::net::
// heapAllowsTls()): nothing when the connection is not verified.
inline constexpr uint32_t kVerifyHeapBytes = CROSSINK_BOOKFUSION_TLS_PINNING ? trust::kPinnedVerifyHeapBytes : 0;

enum class Setup : uint8_t {
  NotBookFusion,  // another host (or pinning compiled out): the caller keeps its own trust settings
  Pinned,         // BookFusion and the clock is set: the caller must pin() its client before connecting
  ClockNotSet,    // BookFusion, but the clock is not set and no network time came: do not connect (logged)
  Aborted,        // the caller's abort fired while waiting for the clock
};

// Call before connecting to `url`. For a BookFusion URL this first makes sure the clock is set (the
// certificate dates are checked against it): it waits up to trust::kClockWaitMs for the network time, and
// never longer than the request's own `timeoutMs` (a delivery before sleep has a short one), polling
// `shouldAbort`, and does not wait again for trust::kClockRetryMs after a wait ran out. A clock that was only
// restored from before a power-off gets one short wait for the network time (trust::restoredClockWait()),
// then the request goes on with it. The caller takes the time spent here off the request's time limit.
Setup prepare(const std::string& url, const std::function<bool()>& shouldAbort, uint32_t timeoutMs);

// Makes `http` verify the server: the chain must end in a pinned root, and the TLS client then also checks
// the host name and the dates. Replaces a setInsecure() made before.
void pin(freeink::SecureHttpClient& http);

}  // namespace tls
}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
