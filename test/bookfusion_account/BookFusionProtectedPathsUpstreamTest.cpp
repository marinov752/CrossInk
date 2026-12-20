// CrossInk fork: targets without BookFusion (every device but the X4 Pro) keep upstream's protected paths.
// Built without the X4 Pro device macro, so CROSSINK_BOOKFUSION is 0: the fork's wider BookFusion prefix
// must not apply here.
#include <gtest/gtest.h>

#include "network/ProtectedPaths.h"

using protectedpaths::isPluginPath;
using protectedpaths::isSensitivePath;

static_assert(CROSSINK_BOOKFUSION == 0, "this suite tests a build without BookFusion");

TEST(BookFusionProtectedPathsUpstream, OnlyTheStoreFileIsSensitive) {
  // As before the fork widened the entry: the one store file and its temp/backup siblings.
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion.json.bak"));
  EXPECT_FALSE(isPluginPath("/.crosspoint/bookfusion.json"));
  // Names that only share the prefix are ordinary files on these targets.
  EXPECT_FALSE(isSensitivePath("/.crosspoint/bookfusion"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/bookfusion/sync.log"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/bookfusion/book_10000001.json"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/bookfusion-hl/b10000001.map"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/bookfusion-recovery/removed-clippings.jsonl"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/bookfusion-notes.txt"));
  EXPECT_TRUE(isPluginPath("/.crosspoint/bookfusion-hl/b10000001.map"));
}

TEST(BookFusionProtectedPathsUpstream, TheOtherStoresAreUnchanged) {
  EXPECT_TRUE(isSensitivePath("/.crosspoint/wifi.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/crossink-settings.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint", true));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/recent.json"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/bookfusion.json", false, true));
}
