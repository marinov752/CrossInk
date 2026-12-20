#include "BookFusionTls.h"

#if CROSSINK_BOOKFUSION

#include <Arduino.h>
#include <BookFusionTrust.h>
#include <Logging.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace bookfusion {
namespace tls {
namespace {

constexpr const char* TAG = "BFTLS";
constexpr uint32_t CLOCK_POLL_MS = 100;

// trust::ClockWait, shared by the sync worker and the sign-in screen. Atomics, not a mutex: a mutex would be
// created at its first lock, inside a radio session (see trustedtime::init()).
std::atomic<bool> clockWaitTimedOut{false};
std::atomic<uint32_t> clockWaitTimedOutAtMs{0};
std::atomic<uint32_t> clockWaitSpentMs{0};
std::atomic<uint32_t> clockWaitSpentAtMs{0};
// The one wait a start with a restored clock gets (trust::restoredClockWait()).
std::atomic<bool> restoredClockWaited{false};

// What the TLS library compares the certificate dates with.
int64_t clockNow() {
#ifdef SIMULATOR
  // Simulator only: the clock this check sees (the host clock is always set). 0 = never set.
  if (const char* value = std::getenv("CROSSINK_SIM_BF_CLOCK_EPOCH")) return std::strtoll(value, nullptr, 10);
#endif
  return static_cast<int64_t>(time(nullptr));
}

// True while the clock is the one saved before a power-off and no network time has confirmed it.
bool clockOnlyRestored() {
#ifdef SIMULATOR
  // Simulator only: behave as after a power-off with no time service (the host clock is never "restored").
  if (std::getenv("CROSSINK_SIM_BF_CLOCK_RESTORED")) return true;
#endif
  return trustedtime::restoredClockUnconfirmed();
}

#ifdef SIMULATOR
// Simulator only: CROSSINK_SIM_BF_CA_FILE names a PEM file with the one authority to trust instead of the
// pinned roots (the end-to-end tests' mock BookFusion uses a certificate made for the run). A file that
// cannot be read trusts nobody.
const char* simulatorRoots() {
  static const std::string roots = [] {
    std::string text;
    const char* path = std::getenv("CROSSINK_SIM_BF_CA_FILE");
    if (!path) return text;
    if (FILE* file = std::fopen(path, "rb")) {
      char chunk[1024];
      size_t got;
      while ((got = std::fread(chunk, 1, sizeof(chunk), file)) > 0 && text.size() < 64 * 1024) text.append(chunk, got);
      std::fclose(file);
    }
    if (text.empty()) text = "unreadable CROSSINK_SIM_BF_CA_FILE\n";
    LOG_INF(TAG, "Simulator: BookFusion trusts only the authority in CROSSINK_SIM_BF_CA_FILE");
    return text;
  }();
  return roots.empty() ? nullptr : roots.c_str();
}
#endif

const char* roots() {
#ifdef SIMULATOR
  if (const char* test = simulatorRoots()) return test;
#endif
  return trust::kPinnedRootsPem;
}

trust::ClockWait loadClockWait() {
  trust::ClockWait wait;
  wait.timedOut = clockWaitTimedOut.load();
  wait.timedOutAtMs = clockWaitTimedOutAtMs.load();
  wait.spentMs = clockWaitSpentMs.load();
  wait.spentAtMs = clockWaitSpentAtMs.load();
  return wait;
}

void storeClockWait(const trust::ClockWait& wait) {
  clockWaitTimedOutAtMs.store(wait.timedOutAtMs);
  clockWaitTimedOut.store(wait.timedOut);
  clockWaitSpentAtMs.store(wait.spentAtMs);
  clockWaitSpentMs.store(wait.spentMs);
}

enum class Clock : uint8_t { Ready, NotSet, Aborted };

Clock waitForClock(const std::function<bool()>& shouldAbort, const uint32_t timeoutMs) {
  if (trust::clockReady(clockNow())) {
    clockWaitTimedOut.store(false);
    clockWaitSpentMs.store(0);
    if (clockOnlyRestored() && !restoredClockWaited.exchange(true)) {
      // The device was off: the clock is the time saved before, so a certificate renewed since would be "not
      // valid yet". Give the network time a moment (once per start), then go on with what there is.
      const uint32_t budget = trust::restoredClockWait(timeoutMs);
      LOG_INF(TAG, "Clock restored from before the power-off: waiting up to %u ms for the network time",
              static_cast<unsigned>(budget));
      trustedtime::startSync();
      const uint32_t started = millis();
      bool confirmed = false;
      while (!confirmed && static_cast<uint32_t>(millis() - started) < budget) {
        if (shouldAbort && shouldAbort()) return Clock::Aborted;
        delay(CLOCK_POLL_MS);
        confirmed = !clockOnlyRestored();
      }
      if (!confirmed) {
        LOG_INF(TAG, "No network time yet: the certificate dates are checked against the restored clock");
      }
    }
    return Clock::Ready;
  }
  trust::ClockWait wait = loadClockWait();
  const uint32_t budget = wait.budget(millis(), timeoutMs);
  if (budget > 0) {
    LOG_INF(TAG, "Clock not set: waiting up to %u ms for the network time", static_cast<unsigned>(budget));
    trustedtime::startSync();  // no-op while it is running (every Wi-Fi connect starts it)
    const uint32_t started = millis();
    while (static_cast<uint32_t>(millis() - started) < budget) {
      if (shouldAbort && shouldAbort()) {
        // Cut off (a page layout takes the radio, the book is closed): the time waited counts, so the next
        // request waits for the rest only and a sync cut off again and again still ends at "not sent".
        const uint32_t now = millis();
        wait.noteCutOff(now, now - started);
        storeClockWait(wait);
        return Clock::Aborted;
      }
      delay(CLOCK_POLL_MS);
      if (trust::clockReady(clockNow())) {
        wait.noteReady();
        storeClockWait(wait);
        trustedtime::note();
        return Clock::Ready;
      }
    }
    wait.noteTimeout(millis());
    storeClockWait(wait);
  }
  LOG_ERR(TAG,
          "BookFusion request not sent: the clock is not set and no network time arrived, so the server "
          "certificate's dates cannot be checked");
  return Clock::NotSet;
}

}  // namespace

Setup prepare(const std::string& url, const std::function<bool()>& shouldAbort, const uint32_t timeoutMs) {
#if CROSSINK_BOOKFUSION_TLS_PINNING
  if (!trust::isPinnedUrl(url.c_str())) return Setup::NotBookFusion;
  switch (waitForClock(shouldAbort, timeoutMs)) {
    case Clock::Aborted:
      return Setup::Aborted;
    case Clock::NotSet:
      return Setup::ClockNotSet;
    case Clock::Ready:
      break;
  }
  return Setup::Pinned;
#else
  (void)url;
  (void)shouldAbort;
  (void)timeoutMs;
  return Setup::NotBookFusion;
#endif
}

void pin(freeink::SecureHttpClient& http) { http.setCACert(roots()); }

}  // namespace tls
}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
