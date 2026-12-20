// Review 2026-12-20, task 11 (housekeeping): small standalone helpers of src/bookfusion.
#include <gtest/gtest.h>

#include <cstdint>

#include "../../src/bookfusion/BookFusionFileRequestStatus.h"
#include "../../src/bookfusion/BookFusionShortcutIds.h"

namespace ids = bookfusion::shortcutids;

// The two BookFusion shortcut actions were saved as 41/42, the numbers upstream CrossInk gives its next two
// shortcut actions. They moved to reserved high values; a settings file from before the move keeps working.
TEST(BookFusionShortcutIds, ReservedValuesAreOutsideEveryUpstreamRange) {
  EXPECT_EQ(ids::kSync, 240);
  EXPECT_EQ(ids::kSyncSleep, 241);
  // Upstream appends power-button actions from 41 up and keeps its reader-only side-button actions at 64-70.
  EXPECT_GT(ids::kSync, 127);
  EXPECT_NE(ids::kSync, ids::kSyncSleep);
}

TEST(BookFusionShortcutIds, FileWithoutTheMarkerMovesTheOldValues) {
  EXPECT_EQ(ids::migrate(41, ids::kLegacySchema), ids::kSync);
  EXPECT_EQ(ids::migrate(42, ids::kLegacySchema), ids::kSyncSleep);
  EXPECT_EQ(ids::migrate(41, 0), ids::kSync);  // a damaged marker counts as absent
}

TEST(BookFusionShortcutIds, EveryOtherValueIsKept) {
  for (unsigned value = 0; value <= 255; ++value) {
    if (value == 41 || value == 42) continue;
    EXPECT_EQ(ids::migrate(static_cast<uint8_t>(value), ids::kLegacySchema), value);
  }
}

// After upstream takes 41/42 for its own actions, a file this firmware wrote (it carries the marker) must keep
// them: moving them again would turn the user's upstream shortcut into a BookFusion sync on every boot.
TEST(BookFusionShortcutIds, FileWithTheMarkerIsLeftAlone) {
  for (unsigned value = 0; value <= 255; ++value) {
    EXPECT_EQ(ids::migrate(static_cast<uint8_t>(value), ids::kSchema), value);
    EXPECT_EQ(ids::migrate(static_cast<uint8_t>(value), ids::kSchema + 1), value);
  }
}

TEST(BookFusionShortcutIds, MovingTwiceChangesNothing) {
  EXPECT_EQ(ids::migrate(ids::migrate(41, ids::kLegacySchema), ids::kLegacySchema), ids::kSync);
  EXPECT_EQ(ids::migrate(ids::migrate(42, ids::kLegacySchema), ids::kLegacySchema), ids::kSyncSleep);
}

// Review A-H10: a highlight list request that failed was logged as -1 whatever went wrong. Each cause now has
// its own negative value (shown as the status of the hl: line in sync.log).
namespace fs = bookfusion::filestatus;

namespace {
fs::Outcome goodResponse() {
  fs::Outcome outcome;
  outcome.connected = true;
  outcome.fileOpened = true;
  outcome.status = 200;
  outcome.complete = true;
  return outcome;
}
}  // namespace

TEST(BookFusionFileRequestStatus, CompleteResponseKeepsItsHttpStatus) {
  EXPECT_EQ(fs::classify(goodResponse()), 200);
  for (const int status : {204, 401, 404, 429, 500}) {
    fs::Outcome outcome = goodResponse();
    outcome.status = status;
    EXPECT_EQ(fs::classify(outcome), status);
  }
}

TEST(BookFusionFileRequestStatus, EachCauseHasItsOwnValue) {
  fs::Outcome noConnection;
  EXPECT_EQ(fs::classify(noConnection), fs::kConnect);

  fs::Outcome noFile = goodResponse();
  noFile.fileOpened = false;
  noFile.status = -1;
  noFile.complete = false;
  EXPECT_EQ(fs::classify(noFile), fs::kSdWrite);

  fs::Outcome sdFull = goodResponse();
  sdFull.sdWriteFailed = true;
  sdFull.status = -1;  // the client reports the write callback's refusal as a failure
  sdFull.complete = false;
  EXPECT_EQ(fs::classify(sdFull), fs::kSdWrite);

  fs::Outcome tooLarge = goodResponse();
  tooLarge.oversize = true;
  tooLarge.status = -1;
  tooLarge.complete = false;
  EXPECT_EQ(fs::classify(tooLarge), fs::kOversize);

  fs::Outcome cutOff = goodResponse();
  cutOff.complete = false;
  EXPECT_EQ(fs::classify(cutOff), fs::kIncomplete);

  fs::Outcome lost = goodResponse();
  lost.status = -1;
  lost.complete = false;
  EXPECT_EQ(fs::classify(lost), fs::kTransport);

  fs::Outcome stopped = lost;
  stopped.aborted = true;
  EXPECT_EQ(fs::classify(stopped), fs::kAborted);

  fs::Outcome stoppedWhileConnecting;
  stoppedWhileConnecting.aborted = true;
  EXPECT_EQ(fs::classify(stoppedWhileConnecting), fs::kAborted);
}

// A close that fails after the last byte still loses the file: not a success.
TEST(BookFusionFileRequestStatus, WriteFailureWinsOverACompleteResponse) {
  fs::Outcome outcome = goodResponse();
  outcome.sdWriteFailed = true;
  EXPECT_EQ(fs::classify(outcome), fs::kSdWrite);
}

// The caller asked to stop right after the last byte: the list is whole and is used, as before.
TEST(BookFusionFileRequestStatus, LateStopKeepsACompleteResponse) {
  fs::Outcome outcome = goodResponse();
  outcome.aborted = true;
  EXPECT_EQ(fs::classify(outcome), 200);
}

TEST(BookFusionFileRequestStatus, FailuresAreNegativeDistinctAndClearOfTheSyncCodes) {
  const int codes[] = {fs::kTransport, fs::kConnect, fs::kSdWrite, fs::kOversize, fs::kIncomplete, fs::kAborted};
  for (const int code : codes) {
    EXPECT_LT(code, 0);
    EXPECT_GE(code, -32768);  // hl::Op::http is an int16
    EXPECT_NE(code, -2);      // bookfusion::net::kLowMemory
    EXPECT_NE(code, -3);      // bookfusion::net::kNotSent
    int same = 0;
    for (const int other : codes) same += other == code;
    EXPECT_EQ(same, 1);
    EXPECT_STRNE(fs::name(code), "failed");
    EXPECT_STRNE(fs::name(code), "http");
  }
  EXPECT_STREQ(fs::name(200), "http");
  EXPECT_STREQ(fs::name(-7), "failed");
}
