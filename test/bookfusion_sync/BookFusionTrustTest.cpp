// Which URLs get the pinned certificate check, and the clock rule in front of it (lib/BookFusionSync/BookFusionTrust).
#include <gtest/gtest.h>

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
