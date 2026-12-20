// Chapter HTML cache integrity (content/<n>.html): an extracted copy is checked against the zip
// entry before it is promoted, a cached copy is reused only at the entry's size, and a cached copy
// whose markup breaks off is extracted again once instead of ending in the "Chapter incomplete" page.
// Synthetic chapter bytes only; the EPUB and parser are the stubs in SectionPersistenceLinkStubs.cpp.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <GfxRenderer.h>

#include "Epub/Section.h"
#include "SectionTestItem.h"

namespace {

std::vector<uint8_t> syntheticChapter() {
  std::string text = "<?xml version=\"1.0\"?><html><body>";
  for (int i = 0; text.size() < 6000; ++i) text += "<p>Synthetic paragraph " + std::to_string(i) + ".</p>";
  text += "</body></html>";
  return {text.begin(), text.end()};
}

ReaderRenderSpec spec() {
  ReaderRenderSpec s;
  s.fontId = 3;
  s.viewportWidth = 480;
  s.viewportHeight = 800;
  s.embeddedStyle = false;
  return s;
}

class SectionHtmlCache : public testing::Test {
 protected:
  void SetUp() override {
    Storage.reset();
    testItem = SectionTestItem{};
    testItem.enabled = true;
    testItem.bytes = syntheticChapter();
    // A fresh cache directory per test: the self-heal guard is per open book.
    cacheDir = std::string("/cache-") + testing::UnitTest::GetInstance()->current_test_info()->name();
    htmlPath = cacheDir + "/content/0/0.html";
  }
  void TearDown() override { testItem = SectionTestItem{}; }

  // The cached copy as the card returned it: one 512-byte block holds other data.
  void putCachedCopyWithStaleBlock() {
    auto bytes = testItem.bytes;
    std::fill(bytes.begin() + 1024, bytes.begin() + 1536, static_cast<uint8_t>(0x00));
    Storage.put(htmlPath, std::move(bytes));
  }

  bool fullBuild() {
    Epub epub("/books/synthetic.epub", cacheDir);
    GfxRenderer renderer;
    Section section(epub, 0, renderer);
    return section.createSectionFile(spec());
  }

  bool incrementalBuild() {
    Epub epub("/books/synthetic.epub", cacheDir);
    GfxRenderer renderer;
    Section section(epub, 0, renderer);
    if (!section.startBuild(spec())) return false;
    for (int i = 0; i < 8 && section.isBuilding(); ++i) {
      if (!section.buildSomeMore(1)) return false;
    }
    return section.isBuildComplete();
  }

  std::string cacheDir;
  std::string htmlPath;
};

}  // namespace

TEST_F(SectionHtmlCache, CachedCopyWithStaleBlockIsExtractedAgainAndRebuilt) {
  putCachedCopyWithStaleBlock();
  ASSERT_TRUE(fullBuild());
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.parses, 2);
  EXPECT_EQ(testItem.warningPages, 0);
  ASSERT_TRUE(Storage.exists(htmlPath.c_str()));
  EXPECT_EQ(Storage.bytes(htmlPath), testItem.bytes);
}

TEST_F(SectionHtmlCache, IncrementalBuildHealsAStaleCachedCopyToo) {
  putCachedCopyWithStaleBlock();
  ASSERT_TRUE(incrementalBuild());
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.parses, 2);
  EXPECT_EQ(testItem.warningPages, 0);
  EXPECT_EQ(Storage.bytes(htmlPath), testItem.bytes);
}

TEST_F(SectionHtmlCache, CachedCopyOfTheWrongSizeIsNotReused) {
  auto truncated = testItem.bytes;
  truncated.resize(truncated.size() - 700);
  Storage.put(htmlPath, std::move(truncated));
  ASSERT_TRUE(fullBuild());
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.parses, 1);
  EXPECT_EQ(Storage.bytes(htmlPath), testItem.bytes);
}

TEST_F(SectionHtmlCache, IntactCachedCopyIsReusedWithoutExtraction) {
  Storage.put(htmlPath, testItem.bytes);
  ASSERT_TRUE(fullBuild());
  EXPECT_EQ(testItem.extractions, 0);
  EXPECT_EQ(testItem.parses, 1);
}

TEST_F(SectionHtmlCache, ExtractionThatReadsBackWrongIsRetriedOnce) {
  testItem.corruptWrites = 1;
  ASSERT_TRUE(fullBuild());
  EXPECT_EQ(testItem.extractions, 2);
  EXPECT_EQ(testItem.warningPages, 0);
  EXPECT_EQ(Storage.bytes(htmlPath), testItem.bytes);
}

TEST_F(SectionHtmlCache, ExtractionThatKeepsReadingBackWrongFailsCleanly) {
  testItem.corruptWrites = 10;
  EXPECT_FALSE(fullBuild());
  EXPECT_EQ(testItem.extractions, 2);
  EXPECT_EQ(testItem.parses, 0);
  EXPECT_FALSE(Storage.exists(htmlPath.c_str()));
  EXPECT_FALSE(Storage.exists((cacheDir + "/content/0/.tmp_0.html").c_str()));
}

TEST_F(SectionHtmlCache, GenuinelyMalformedChapterKeepsTheWarningAndNeverLoops) {
  testItem.malformed = true;
  Storage.put(htmlPath, testItem.bytes);
  ASSERT_TRUE(fullBuild());
  // One verified extraction, then the book's own markup still breaks off: warning page as before.
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.parses, 2);
  EXPECT_EQ(testItem.warningPages, 1);

  // Laying the chapter out again in the same session does not extract it again.
  ASSERT_TRUE(fullBuild());
  ASSERT_TRUE(incrementalBuild());
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.warningPages, 3);
}

TEST_F(SectionHtmlCache, FreshExtractionWithBrokenMarkupIsNotExtractedTwice) {
  testItem.malformed = true;
  ASSERT_TRUE(fullBuild());
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.parses, 1);
  EXPECT_EQ(testItem.warningPages, 1);
}
