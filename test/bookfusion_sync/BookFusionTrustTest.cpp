// Which URLs get the pinned certificate check, and the clock rule in front of it (lib/BookFusionSync/BookFusionTrust).
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <string>

#include "BookFusionApi.h"
#include "BookFusionTrust.h"

namespace trust = bookfusion::trust;

TEST(BookFusionTrust, EveryBookFusionRequestUrlIsPinned) {
  EXPECT_TRUE(trust::isPinnedUrl(bookfusion::api::kBaseUrl));
  EXPECT_TRUE(trust::isPinnedUrl("https://www.bookfusion.com"));
  EXPECT_TRUE(trust::isPinnedUrl("https://www.bookfusion.com/api/user/books/10000001/reading_position"));
  EXPECT_TRUE(trust::isPinnedUrl("https://www.bookfusion.com/api/user/highlights/search"));
  EXPECT_TRUE(trust::isPinnedUrl("https://www.bookfusion.com/api/user/auth/device"));
  EXPECT_TRUE(trust::isPinnedUrl("https://bookfusion.com/api/user/profile"));
  // The URL built for a request (api::buildUrl) is one of these.
  char url[bookfusion::api::kUrlBufferSize];
  ASSERT_TRUE(bookfusion::api::buildUrl("/api/user/books/search", url, sizeof(url)));
  EXPECT_TRUE(trust::isPinnedUrl(url));
}

TEST(BookFusionTrust, HostIsReadLikeTheHttpClientReadsIt) {
  EXPECT_TRUE(trust::isPinnedUrl("HTTPS://WWW.BookFusion.COM/api"));
  EXPECT_TRUE(trust::isPinnedUrl("https://www.bookfusion.com:443/api"));
  EXPECT_TRUE(trust::isPinnedUrl("https://www.bookfusion.com:8443"));
  EXPECT_TRUE(trust::isPinnedUrl("https://www.bookfusion.com?x=1"));
  EXPECT_TRUE(trust::isPinnedUrl("https://www.bookfusion.com#frag"));
  // Userinfo is dropped by the client: the host dialed is the one after the last '@'.
  EXPECT_TRUE(trust::isPinnedUrl("https://other.example@www.bookfusion.com/api"));
  EXPECT_TRUE(trust::isPinnedUrl("https://user:pw@www.bookfusion.com:443/api"));
}

TEST(BookFusionTrust, OtherHostsAreNotPinned) {
  EXPECT_FALSE(trust::isPinnedUrl(nullptr));
  EXPECT_FALSE(trust::isPinnedUrl(""));
  EXPECT_FALSE(trust::isPinnedUrl("https://"));
  EXPECT_FALSE(trust::isPinnedUrl("https"));
  EXPECT_FALSE(trust::isPinnedUrl("http://www.bookfusion.com/api"));  // no TLS: nothing to pin
  EXPECT_FALSE(trust::isPinnedUrl("https://example.org/api"));
  EXPECT_FALSE(trust::isPinnedUrl("https://www.bookfusion.com.example.org/api"));
  EXPECT_FALSE(trust::isPinnedUrl("https://notbookfusion.com/api"));
  EXPECT_FALSE(trust::isPinnedUrl("https://api.bookfusion.com/"));
  EXPECT_FALSE(trust::isPinnedUrl("https://example.org/www.bookfusion.com"));
  EXPECT_FALSE(trust::isPinnedUrl("https://example.org?u=https://www.bookfusion.com/"));
  EXPECT_FALSE(trust::isPinnedUrl("https://www.bookfusion.com@example.org/api"));  // dials example.org
  EXPECT_FALSE(trust::isPinnedUrl("https://www.bookfusion.com:443@example.org/api"));
}

TEST(BookFusionTrust, PinnedRootsAreTwoPemCertificates) {
  const std::string pem = trust::kPinnedRootsPem;
  size_t begins = 0, ends = 0;
  for (size_t at = pem.find("-----BEGIN CERTIFICATE-----"); at != std::string::npos;
       at = pem.find("-----BEGIN CERTIFICATE-----", at + 1))
    ++begins;
  for (size_t at = pem.find("-----END CERTIFICATE-----"); at != std::string::npos;
       at = pem.find("-----END CERTIFICATE-----", at + 1))
    ++ends;
  EXPECT_EQ(begins, trust::kPinnedRootCount);
  EXPECT_EQ(ends, trust::kPinnedRootCount);
  EXPECT_EQ(pem.find("PRIVATE KEY"), std::string::npos);
  EXPECT_EQ(pem.back(), '\n');
}

TEST(BookFusionTrust, ClockMustBeSetBeforeTheFirstRequest) {
  EXPECT_FALSE(trust::clockReady(0));           // never set
  EXPECT_FALSE(trust::clockReady(86400));       // cold boot, 1970
  EXPECT_FALSE(trust::clockReady(1735689600));  // 2025-01-01: the firmware's "plausible" floor is not enough
  EXPECT_FALSE(trust::clockReady(trust::kMinClockEpoch - 1));
  EXPECT_TRUE(trust::clockReady(trust::kMinClockEpoch));
  EXPECT_TRUE(trust::clockReady(1797768000));  // 2026-12-20
  EXPECT_FALSE(trust::clockReady(-1));
}

TEST(BookFusionTrust, OneWaitForTheClockThenNoneForAWhile) {
  constexpr uint32_t kLong = 30000;  // an ordinary request time limit
  trust::ClockWait wait;
  EXPECT_EQ(wait.budget(1000, kLong), trust::kClockWaitMs);
  wait.noteTimeout(9000);
  EXPECT_EQ(wait.budget(9000, kLong), 0u);
  EXPECT_EQ(wait.budget(9000 + trust::kClockRetryMs - 1, kLong), 0u);
  EXPECT_EQ(wait.budget(9000 + trust::kClockRetryMs, kLong), trust::kClockWaitMs);
  // millis() wraps after 49 days.
  wait.noteTimeout(0xFFFFFF00u);
  EXPECT_EQ(wait.budget(0x00000010u, kLong), 0u);
  EXPECT_EQ(wait.budget(0xFFFFFF00u + trust::kClockRetryMs, kLong), trust::kClockWaitMs);
  // A request with less time than the clock wait (a delivery before sleep) waits only that long.
  EXPECT_EQ(wait.budget(0xFFFFFF00u + trust::kClockRetryMs, 1500), 1500u);
  EXPECT_EQ(wait.budget(0xFFFFFF00u + trust::kClockRetryMs, 0), 0u);
  // Once the clock was seen ready, a later loss waits again.
  wait.noteTimeout(5000);
  wait.noteReady();
  EXPECT_EQ(wait.budget(5001, kLong), trust::kClockWaitMs);
}

// The wait for the clock is part of the request's time limit: when the network time arrives late in the
// wait, the connection gets only what is left, so a delivery before sleep still ends at its deadline.
TEST(BookFusionTrust, TheClockWaitComesOffTheRequestsTimeLimit) {
  EXPECT_EQ(trust::timeLeftAfterClockWait(8000, 0), 8000u);
  EXPECT_EQ(trust::timeLeftAfterClockWait(3000, 2900), 100u);  // wait 2.9 s + request 0.1 s = the 3 s limit
  EXPECT_EQ(trust::timeLeftAfterClockWait(3000, 3000), 0u);    // nothing left: do not connect
  EXPECT_EQ(trust::timeLeftAfterClockWait(3000, 5000), 0u);
  for (uint32_t limit : {1u, 1500u, 8000u, 30000u}) {
    for (uint32_t waited : {0u, 1u, 1499u, 1500u, 7999u, 8000u, 40000u}) {
      EXPECT_LE(waited + trust::timeLeftAfterClockWait(limit, waited), std::max(limit, waited));
    }
  }
}

// A clock restored after a power-off is old: one short wait for the network time, never more than half of
// the request's time limit (so the request itself still has time), then on with the restored clock.
TEST(BookFusionTrust, ARestoredClockGetsOneShortWaitForTheNetworkTime) {
  EXPECT_EQ(trust::restoredClockWait(8000), trust::kRestoredClockWaitMs);
  EXPECT_EQ(trust::restoredClockWait(30000), trust::kRestoredClockWaitMs);
  EXPECT_EQ(trust::restoredClockWait(3000), 1500u);
  EXPECT_EQ(trust::restoredClockWait(1), 0u);
  EXPECT_EQ(trust::restoredClockWait(0), 0u);
  EXPECT_LT(trust::kRestoredClockWaitMs, trust::kClockWaitMs);
  // What is left for the request after the longest such wait.
  EXPECT_EQ(trust::timeLeftAfterClockWait(8000, trust::restoredClockWait(8000)), 5000u);
  EXPECT_GE(trust::timeLeftAfterClockWait(3000, trust::restoredClockWait(3000)), 1500u);
}

namespace {
// The firmware's figures (src/bookfusion/BookFusionNet.h).
constexpr trust::TlsHeapFloor kFloor{35000, 20000, 8 * 1600};
constexpr uint32_t kVerify = trust::kPinnedVerifyHeapBytes;

// The heap check as it was before certificates were verified (BookFusionNet.cpp, heapAllowsTls()).
bool checkBeforePinning(const trust::TlsHeap& now, const bool psramPreferred) {
  if (now.internalFree >= kFloor.free && now.internalBlock >= kFloor.block) return true;
  if (psramPreferred) {
    return now.internalFree + kFloor.sessionTxBytes >= kFloor.free &&
           now.internalBlock + kFloor.sessionTxBytes >= kFloor.block && now.psramFree >= kFloor.free &&
           now.psramBlock >= kFloor.block;
  }
  return false;
}
}  // namespace

// The certificate check takes memory an unverified handshake did not: a heap that only just met the old
// floor must not start a pinned handshake unless the extra fits somewhere.
TEST(BookFusionTrust, HeapCheckCountsTheCertificateCheck) {
  // Internal RAM exactly at the floor, no PSRAM: enough before, not enough with the certificate check.
  EXPECT_TRUE(trust::heapAllowsTls({35000, 20000, 0, 0}, kFloor, false, 0));
  EXPECT_FALSE(trust::heapAllowsTls({35000, 20000, 0, 0}, kFloor, false, kVerify));
  EXPECT_FALSE(trust::heapAllowsTls({35000 + kVerify - 1, 40000, 0, 0}, kFloor, false, kVerify));
  EXPECT_TRUE(trust::heapAllowsTls({35000 + kVerify, 20000, 0, 0}, kFloor, false, kVerify));
  // ... or the extra fits in PSRAM.
  EXPECT_TRUE(trust::heapAllowsTls({35000, 20000, 3000000, 2000000}, kFloor, false, kVerify));
  EXPECT_TRUE(trust::heapAllowsTls({35000, 20000, kVerify, 20000}, kFloor, false, kVerify));
  EXPECT_FALSE(trust::heapAllowsTls({35000, 20000, kVerify - 1, 20000}, kFloor, false, kVerify));
  EXPECT_FALSE(trust::heapAllowsTls({35000, 20000, 3000000, 19999}, kFloor, false, kVerify));
  // In a radio session TLS lives in PSRAM: it must hold the floor and the certificate check.
  const uint32_t heavyFree = 35000 - kFloor.sessionTxBytes;
  const uint32_t heavyBlock = 20000 - kFloor.sessionTxBytes;
  EXPECT_TRUE(trust::heapAllowsTls({heavyFree, heavyBlock, 3000000, 2000000}, kFloor, true, kVerify));
  EXPECT_TRUE(trust::heapAllowsTls({heavyFree, heavyBlock, 35000 + kVerify, 20000}, kFloor, true, kVerify));
  EXPECT_FALSE(trust::heapAllowsTls({heavyFree, heavyBlock, 35000 + kVerify - 1, 20000}, kFloor, true, kVerify));
  EXPECT_TRUE(trust::heapAllowsTls({heavyFree, heavyBlock, 35000, 20000}, kFloor, true, 0));
  EXPECT_FALSE(trust::heapAllowsTls({heavyFree - 1, heavyBlock, 3000000, 2000000}, kFloor, true, kVerify));
  // Below the floor outside a session: never.
  EXPECT_FALSE(trust::heapAllowsTls({heavyFree, heavyBlock, 3000000, 2000000}, kFloor, false, kVerify));
  // The figure itself: above the measured need (test/bookfusion_tls prints it), below the floor it is added to.
  EXPECT_GE(kVerify, 22700u);
  EXPECT_LE(kVerify, 35000u);
}

// Without a certificate check (pinning compiled out) the heap check answers exactly as before.
TEST(BookFusionTrust, HeapCheckWithoutACertificateCheckIsUnchanged) {
  const uint32_t frees[] = {0, 22199, 22200, 34999, 35000, 62999, 63000, 200000};
  const uint32_t blocks[] = {0, 7199, 7200, 19999, 20000, 100000};
  const uint32_t psramFrees[] = {0, 34999, 35000, 3000000};
  const uint32_t psramBlocks[] = {0, 19999, 20000, 2000000};
  for (const uint32_t free : frees)
    for (const uint32_t block : blocks)
      for (const uint32_t psramFree : psramFrees)
        for (const uint32_t psramBlock : psramBlocks)
          for (const bool preferred : {false, true}) {
            const trust::TlsHeap now{free, block, psramFree, psramBlock};
            EXPECT_EQ(trust::heapAllowsTls(now, kFloor, preferred, 0), checkBeforePinning(now, preferred))
                << free << " " << block << " " << psramFree << " " << psramBlock << " " << preferred;
          }
}

