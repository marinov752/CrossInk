// CrossInk fork: the X4 Pro background layout floor (BackgroundBuildMemoryGuard, CROSSINK_BOOKFUSION).
// Built with FREEINK_DEVICE_X4PRO=1, so the guard compiles its fork branch.
#include <InflateStream.h>
#include <gtest/gtest.h>

#include "src/activities/reader/BackgroundBuildMemoryGuard.h"

static_assert(CROSSINK_BOOKFUSION, "this test needs the X4 Pro branch of the guard");
// The floor is lowered only when PSRAM takes this window; it must stay the window InflateStream allocates.
static_assert(BackgroundBuildMemoryGuard::kInflateWindowBytes == InflateStream::STREAMING_WINDOW_SIZE,
              "the guard's inflate window size must match InflateStream");

namespace {
constexpr auto FREE = MemoryBudget::EPUB_TEXT_LAYOUT_MIN_FREE;
constexpr auto UPSTREAM_BLOCK = MemoryBudget::EPUB_TEXT_LAYOUT_MIN_MAX_ALLOC;
constexpr auto PSRAM_BLOCK = BackgroundBuildMemoryGuard::kPsramLayoutMinMaxAlloc;
}  // namespace

// The device after a BookFusion Wi-Fi session: ~124 KB free, largest internal block 31732 (sync.log).
TEST(BookFusionLayoutGuardTest, SplitHeapAfterWifiKeepsTheBackgroundLayoutWithPsram) {
  fakeheap::reset(true);
  EXPECT_EQ(BackgroundBuildMemoryGuard::minLargestBlock(), PSRAM_BLOCK);
  EXPECT_TRUE(BackgroundBuildMemoryGuard::hasHeap({124172, 31732}));
  EXPECT_TRUE(BackgroundBuildMemoryGuard::hasHeap({124172, 21492}));
  EXPECT_TRUE(BackgroundBuildMemoryGuard::hasHeap({FREE, PSRAM_BLOCK}));
  EXPECT_FALSE(BackgroundBuildMemoryGuard::hasHeap({FREE, PSRAM_BLOCK - 1}));
  EXPECT_FALSE(BackgroundBuildMemoryGuard::hasHeap({FREE - 1, UPSTREAM_BLOCK}));
}

// Without room for the 32 KB inflate window in PSRAM the window is internal: upstream's floor.
TEST(BookFusionLayoutGuardTest, NoPsramRoomKeepsUpstreamFloor) {
  fakeheap::reset(false);
  EXPECT_EQ(BackgroundBuildMemoryGuard::minLargestBlock(), UPSTREAM_BLOCK);
  EXPECT_FALSE(BackgroundBuildMemoryGuard::hasHeap({124172, 31732}));
  EXPECT_TRUE(BackgroundBuildMemoryGuard::hasHeap({FREE, UPSTREAM_BLOCK}));

  fakeheap::reset(true);
  fakeheap::external.free = MemoryBudget::EPUB_PSRAM_RESERVE;  // PSRAM present but at its reserve
  fakeheap::external.largest = MemoryBudget::EPUB_PSRAM_RESERVE;
  EXPECT_EQ(BackgroundBuildMemoryGuard::minLargestBlock(), UPSTREAM_BLOCK);
  fakeheap::reset(true);
}

TEST(BookFusionLayoutGuardTest, ReclaimFollowsTheSameFloor) {
  fakeheap::reset(true);
  BackgroundBuildMemoryGuard guard;
  EXPECT_FALSE(guard.shouldReclaim({124172, 31732}));
  EXPECT_TRUE(guard.shouldReclaim({124172, PSRAM_BLOCK - 1}));
  EXPECT_FALSE(guard.shouldReclaim({124172, PSRAM_BLOCK - 1}));
}
