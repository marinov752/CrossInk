// Chapter HTML cache integrity (content/<n>.html): an extracted copy is checked against the zip
// entry before it is promoted, a cached copy is reused only at the entry's size, and a cached copy
// whose markup breaks off is CRC-checked: only a copy that differs from the zip entry is extracted
// again; a chapter malformed in the book keeps its "Chapter incomplete" page with no extraction.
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

  bool fullBuild(uint16_t* pages = nullptr) {
    Epub epub("/books/synthetic.epub", cacheDir);
    GfxRenderer renderer;
    Section section(epub, 0, renderer);
    const bool built = section.createSectionFile(spec());
    if (pages) *pages = section.pageCount;
    return built;
  }

  bool incrementalBuild(uint16_t* pages = nullptr) {
    Epub epub("/books/synthetic.epub", cacheDir);
    GfxRenderer renderer;
    Section section(epub, 0, renderer);
    if (!section.startBuild(spec())) return false;
    for (int i = 0; i < 16 && section.isBuilding(); ++i) {
      if (!section.buildSomeMore(1)) return false;
    }
    if (pages) *pages = section.pageCount;
    return section.isBuildComplete();
  }

  std::string cacheDir;
  std::string htmlPath;
};

}  // namespace

TEST_F(SectionHtmlCache, CachedCopyWithStaleBlockIsExtractedAgainAndRebuilt) {
  putCachedCopyWithStaleBlock();
  uint16_t pages = 0;
  ASSERT_TRUE(fullBuild(&pages));
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.parses, 2);
  // The first pass still finishes (its layout is the fallback); the kept layout is the second.
  EXPECT_EQ(testItem.warningPages, 1);
  EXPECT_EQ(pages, 1);
  ASSERT_TRUE(Storage.exists(htmlPath.c_str()));
  EXPECT_EQ(Storage.bytes(htmlPath), testItem.bytes);
}

TEST_F(SectionHtmlCache, FullBuildKeepsTheFirstLayoutWhenTheFreshExtractionFails) {
  putCachedCopyWithStaleBlock();
  testItem.failExtractions = 3;
  uint16_t pages = 0;
  ASSERT_TRUE(fullBuild(&pages));
  EXPECT_EQ(testItem.extractions, 3);
  EXPECT_EQ(testItem.parses, 1);
  EXPECT_EQ(testItem.warningPages, 1);
  EXPECT_EQ(pages, 2);  // the page laid out and the warning page
  // The damaged copy is gone, so the next layout extracts afresh.
  EXPECT_FALSE(Storage.exists(htmlPath.c_str()));
}

TEST_F(SectionHtmlCache, IncrementalBuildHealsAStaleCachedCopyToo) {
  putCachedCopyWithStaleBlock();
  uint16_t pages = 0;
  ASSERT_TRUE(incrementalBuild(&pages));
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.parses, 2);
  EXPECT_EQ(testItem.warningPages, 0);
  EXPECT_EQ(pages, 1);
  EXPECT_EQ(Storage.bytes(htmlPath), testItem.bytes);
}

TEST_F(SectionHtmlCache, IncrementalHealKeepsPacingAndTheReadablePages) {
  putCachedCopyWithStaleBlock();
  testItem.pages = 4;
  Epub epub("/books/synthetic.epub", cacheDir);
  GfxRenderer renderer;
  Section section(epub, 0, renderer);
  ASSERT_TRUE(section.startBuild(spec()));
  // Three steps lay out three pages; the fourth reaches the broken markup and restarts.
  for (int i = 0; i < 4; ++i) ASSERT_TRUE(section.buildSomeMore(1));
  EXPECT_EQ(testItem.parses, 2);
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(renderer.loans, 1u);
  // The restart laid out nothing more in that call and the four pages stay readable.
  EXPECT_TRUE(section.isBuilding());
  EXPECT_TRUE(section.isPartial());
  EXPECT_EQ(section.pageCount, 4);
  int steps = 0;
  while (section.isBuilding()) {
    ASSERT_TRUE(section.buildSomeMore(1));
    EXPECT_GE(section.pageCount, 4);
    ASSERT_LT(++steps, 16);
  }
  EXPECT_EQ(steps, 4);
  EXPECT_TRUE(section.isBuildComplete());
  EXPECT_EQ(section.pageCount, 4);
  EXPECT_EQ(testItem.warningPages, 0);
  EXPECT_EQ(Storage.bytes(htmlPath), testItem.bytes);
}

TEST_F(SectionHtmlCache, HealDuringAResumedPartialBuild) {
  putCachedCopyWithStaleBlock();
  testItem.pages = 4;
  Epub epub("/books/synthetic.epub", cacheDir);
  GfxRenderer renderer;
  Section section(epub, 0, renderer);
  ASSERT_TRUE(section.startBuild(spec()));
  ASSERT_TRUE(section.buildSomeMore(1));
  ASSERT_TRUE(section.buildSomeMore(1));
  section.suspendBuild();
  ASSERT_TRUE(section.isPartial());
  ASSERT_EQ(section.pageCount, 2);

  // The extension build resumes over the partial, reading the same damaged cached copy.
  ASSERT_TRUE(section.startBuild(spec()));
  EXPECT_EQ(section.pageCount, 2);
  int steps = 0;
  while (section.isBuilding()) {
    ASSERT_TRUE(section.buildSomeMore(1));
    EXPECT_GE(section.pageCount, 2);
    ASSERT_LT(++steps, 16);
  }
  EXPECT_TRUE(section.isBuildComplete());
  EXPECT_FALSE(section.isPartial());
  EXPECT_EQ(section.pageCount, 4);
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.parses, 3);
  EXPECT_EQ(testItem.warningPages, 0);
  EXPECT_EQ(Storage.bytes(htmlPath), testItem.bytes);
}

TEST_F(SectionHtmlCache, IncrementalHealThatCannotExtractKeepsThePagesAsAPartial) {
  putCachedCopyWithStaleBlock();
  testItem.pages = 3;
  testItem.failExtractions = 3;
  Epub epub("/books/synthetic.epub", cacheDir);
  GfxRenderer renderer;
  Section section(epub, 0, renderer);
  ASSERT_TRUE(section.startBuild(spec()));
  for (int i = 0; i < 3; ++i) ASSERT_TRUE(section.buildSomeMore(1));
  EXPECT_EQ(testItem.extractions, 3);
  EXPECT_FALSE(section.isBuilding());
  EXPECT_TRUE(section.isPartial());
  EXPECT_EQ(section.pageCount, 3);
  EXPECT_FALSE(Storage.exists(htmlPath.c_str()));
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

TEST_F(SectionHtmlCache, GenuinelyMalformedChapterKeepsTheWarningWithoutExtracting) {
  testItem.malformed = true;
  Storage.put(htmlPath, testItem.bytes);
  // The intact copy matches the zip entry, so the book's own markup is at fault: no extraction,
  // no second layout, the warning page as before.
  ASSERT_TRUE(fullBuild());
  EXPECT_EQ(testItem.extractions, 0);
  EXPECT_EQ(testItem.parses, 1);
  EXPECT_EQ(testItem.warningPages, 1);

  ASSERT_TRUE(fullBuild());
  ASSERT_TRUE(incrementalBuild());
  EXPECT_EQ(testItem.extractions, 0);
  EXPECT_EQ(testItem.parses, 3);
  EXPECT_EQ(testItem.warningPages, 3);
  EXPECT_EQ(Storage.bytes(htmlPath), testItem.bytes);
}

TEST_F(SectionHtmlCache, IncrementalBuildOfAGenuinelyMalformedChapterFinishesInPlace) {
  testItem.malformed = true;
  Storage.put(htmlPath, testItem.bytes);
  uint16_t pages = 0;
  ASSERT_TRUE(incrementalBuild(&pages));
  EXPECT_EQ(testItem.extractions, 0);
  EXPECT_EQ(testItem.parses, 1);
  EXPECT_EQ(testItem.warningPages, 1);
  EXPECT_EQ(pages, 2);
}

TEST_F(SectionHtmlCache, FreshExtractionWithBrokenMarkupIsNotExtractedTwice) {
  testItem.malformed = true;
  ASSERT_TRUE(fullBuild());
  EXPECT_EQ(testItem.extractions, 1);
  EXPECT_EQ(testItem.parses, 1);
  EXPECT_EQ(testItem.warningPages, 1);
}
