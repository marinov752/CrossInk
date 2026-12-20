// CrossInk fork: what a network client (web file manager, WebDAV, GET /plugin) and a plugin manifest may not
// reach of BookFusion's files. Built with the X4 Pro simulator's device macro, so CROSSINK_BOOKFUSION is 1.
#include <gtest/gtest.h>

#include "network/ProtectedPaths.h"

using protectedpaths::isPluginPath;
using protectedpaths::isPluginTokenFile;
using protectedpaths::isSensitivePath;

static_assert(CROSSINK_BOOKFUSION == 1, "this suite tests the BookFusion build");

TEST(BookFusionProtectedPaths, EveryBookFusionFolderIsSensitive) {
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion.json.bak"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion/book_10000001.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion/pending.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion-hl"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion-hl/b10000001.map"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion-hl/pending.bin"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion-recovery/removed-clippings.jsonl"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion-recovery/removed-clippings.1.jsonl"));
  // Spellings that open the same files.
  EXPECT_TRUE(isSensitivePath("/.CrossPoint/BookFusion-HL/B10000001.MAP"));
  EXPECT_TRUE(isSensitivePath("//.crosspoint/./bookfusion-hl//b10000001.map"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/plugins/../bookfusion-recovery/removed-clippings.jsonl"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/BOOKFU~1/b10000001.map"));
  // Deleting, moving or renaming a parent would take the folders with it.
  EXPECT_TRUE(isSensitivePath("/.crosspoint", true));
  // A plugin manifest may not name them either.
  EXPECT_FALSE(isPluginPath("/.crosspoint/bookfusion-hl/b10000001.map"));
  EXPECT_FALSE(isPluginPath("/.crosspoint/bookfusion-recovery/removed-clippings.jsonl"));
  EXPECT_FALSE(isPluginPath("/.crosspoint/bookfusion/book_10000001.json"));
}

TEST(BookFusionProtectedPaths, OnlyTheSyncLogStaysReadable) {
  EXPECT_FALSE(isSensitivePath("/.crosspoint/bookfusion/sync.log"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/BookFusion/SYNC.LOG"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion/sync.log.bak"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion/sync.log/x"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/bookfusion-hl/sync.log"));
}

TEST(BookFusionProtectedPaths, OtherFilesStayReachable) {
  EXPECT_FALSE(isSensitivePath("/.crosspoint/recent.json"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/plugins/bookfusion/device.json"));
  EXPECT_FALSE(isSensitivePath("/Books/bookfusion/a.epub"));
  EXPECT_FALSE(isSensitivePath("/bookfusion-hl/b1.map"));
  // The USB transfer check keeps its two entries only.
  EXPECT_FALSE(isSensitivePath("/.crosspoint/bookfusion-hl/b1.map", false, true));
}

TEST(BookFusionProtectedPaths, PluginTokenFileIsNeverServed) {
  EXPECT_TRUE(isPluginTokenFile("/.crosspoint/plugins/bookfusion/token.json"));
  EXPECT_TRUE(isPluginTokenFile("/plugins/bookfusion/token.json"));
  EXPECT_TRUE(isPluginTokenFile("/.plugins/bookfusion/TOKEN.JSON"));
  // Moving the folder does not expose it.
  EXPECT_TRUE(isPluginTokenFile("/Books/moved/token.json"));
  EXPECT_TRUE(isPluginTokenFile("token.json"));
  // Names SdFat opens as the same file.
  EXPECT_TRUE(isPluginTokenFile("/plugins/bookfusion/token.json."));
  EXPECT_TRUE(isPluginTokenFile("/plugins/bookfusion/ token.json"));
  EXPECT_TRUE(isPluginTokenFile("/plugins/bookfusion/token.json/"));
  EXPECT_TRUE(isPluginTokenFile("/plugins/bookfusion//token.json/."));
  EXPECT_TRUE(isPluginTokenFile("/plugins/bookfusion/TOKEN~1.JSO"));
  EXPECT_TRUE(isPluginTokenFile("/plugins/bookfusion/token~2.jso"));
  // Not judged: refused.
  EXPECT_TRUE(isPluginTokenFile(nullptr));
  EXPECT_TRUE(isPluginTokenFile("/plugins/bookfusion/x/../token.json"));
  EXPECT_TRUE(isPluginTokenFile("/plugins/bookfusion/token.json/x/.."));
}

TEST(BookFusionProtectedPaths, OtherPluginFilesAreServed) {
  EXPECT_FALSE(isPluginTokenFile("/.crosspoint/plugins/bookfusion/plugin.js"));
  EXPECT_FALSE(isPluginTokenFile("/.crosspoint/plugins/bookfusion/device.json"));
  EXPECT_FALSE(isPluginTokenFile("/.crosspoint/plugins/bookfusion/manifest.json"));
  EXPECT_FALSE(isPluginTokenFile("/.crosspoint/plugins/bookfusion/token.json.txt"));
  EXPECT_FALSE(isPluginTokenFile("/.crosspoint/plugins/bookfusion/mytoken.json"));
  EXPECT_FALSE(isPluginTokenFile("/.crosspoint/plugins/bookfusion/tokens.json"));
  EXPECT_FALSE(isPluginTokenFile("/.crosspoint/plugins/token.json/plugin.js"));
  EXPECT_FALSE(isPluginTokenFile("/Books/token~notes.epub"));
  EXPECT_FALSE(isPluginTokenFile("/"));
  EXPECT_FALSE(isPluginTokenFile(""));
}

// The firmware itself still reads and writes the plugin's token (pluginhttp::loadTokenFromFile checks
// isPluginPath), so the plugin keeps working.
TEST(BookFusionProtectedPaths, FirmwareStillReachesThePluginToken) {
  EXPECT_TRUE(isPluginPath("/.crosspoint/plugins/bookfusion/token.json"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/plugins/bookfusion/token.json"));
}
