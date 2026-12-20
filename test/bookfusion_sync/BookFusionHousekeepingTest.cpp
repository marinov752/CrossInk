// Review 2026-12-20, task 11 (housekeeping): small standalone helpers of src/bookfusion.
#include <gtest/gtest.h>

#include <cstdint>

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
