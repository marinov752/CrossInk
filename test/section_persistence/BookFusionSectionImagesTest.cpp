// CrossInk fork: a finished chapter layout that left its images out for low memory is marked on the card, so
// the reader can lay the chapter out again later (Section::cachedLayoutLacksImages(), CROSSINK_BOOKFUSION).
#include <gtest/gtest.h>

// Include standard headers before the class/private macros below: libstdc++
// templates declared with `class` do not compile if first parsed under them.
#include <algorithm>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#define class struct
#define private public
#include "Epub/Section.h"
#include "Epub/parsers/ChapterHtmlSlimParser.h"
#undef private
#undef class

#include <GfxRenderer.h>

static_assert(CROSSINK_BOOKFUSION, "this test needs the X4 Pro branch of Section");

extern uint32_t testHyphenationIdentity;
extern std::vector<BookMetadataCache::TocEntry> testTocEntries;

namespace {
constexpr uint8_t kPartialVersion = 0xE7;  // SECTION_FILE_PARTIAL_VERSION (upstream value; the fork has its own magic)
const char* const kMarker = "/cache/layout/0/0.bin.noimg";

struct Harness {
  Epub epub{"/books/test.epub", "/cache"};
  GfxRenderer renderer;
  ReaderRenderSpec spec;

  Harness() {
    spec.fontId = 3;
    spec.viewportWidth = 480;
    spec.viewportHeight = 800;
    spec.hyphenationEnabled = true;
    spec.wordSpacing = 2;
  }

  // An incremental build of `pages` pages, as startBuild() + buildSomeMore() leave it before finalizeBuild().
  void build(Section& section, const size_t pages, const bool imagesLeftOut) {
    auto context = makeUniqueNoThrow<Section::BuildContext>();
    ASSERT_NE(context, nullptr);
    context->tmpSectionPath = section.binTmpPath();
    context->parsePath = "/cache/test.html";
    context->parser = makeUniqueNoThrow<ChapterHtmlSlimParser>(
        epub, context->parsePath, renderer, spec.fontId, spec.lineCompression, spec.extraParagraphSpacing,
        spec.forceParagraphIndents, spec.paragraphAlignment, spec.viewportWidth, spec.viewportHeight,
        spec.hyphenationEnabled, spec.focusReadingEnabled, spec.guideReadingEnabled, spec.wordSpacing,
        [](std::unique_ptr<Page>, uint16_t, uint16_t, uint32_t, uint32_t) {}, spec.embeddedStyle, "", "",
        spec.imageRendering, std::vector<std::string>{}, nullptr, nullptr, spec.renderMode);
    ASSERT_NE(context->parser, nullptr);
    context->parser->lowMemoryImageFallback = imagesLeftOut;
    section.build_ = std::move(context);
    section.builtPageCount_ = 0;
    section.lastImagesWereSuppressed_ = false;
    ASSERT_TRUE(Storage.openFileForWrite("TEST", section.build_->tmpSectionPath, section.file));
    ASSERT_TRUE(section.writeSectionFileHeader(spec));
    for (size_t i = 0; i < pages; ++i) {
      ASSERT_EQ(section.build_->pageIndex.prepareAppend(), SectionPageIndex::PrepareResult::Ready);
      const uint32_t offset = section.onPageComplete(std::make_unique<Page>());
      ASSERT_NE(offset, 0U);
      section.build_->pageIndex.appendPrepared(
          {offset, static_cast<uint16_t>(i), 0, static_cast<uint32_t>(i * 17U), static_cast<uint32_t>(i * 13U)});
    }
  }
};

class BookFusionSectionImagesTest : public testing::Test {
 protected:
  void SetUp() override {
    Storage.reset();
    testTocEntries.clear();
    testHyphenationIdentity = 1;
  }
};
}  // namespace

// The parser left images out: the finished layout is marked, and a later open sees it.
TEST_F(BookFusionSectionImagesTest, FinishedLayoutWithoutItsImagesIsMarked) {
  Harness harness;
  {
    Section section(harness.epub, 0, harness.renderer);
    harness.build(section, 3, true);
    ASSERT_TRUE(section.finalizeBuild());
    EXPECT_TRUE(section.lastBuildImagesWereSuppressed());
  }
  EXPECT_TRUE(Storage.exists(kMarker));

  Section reopened(harness.epub, 0, harness.renderer);
  ASSERT_TRUE(reopened.loadSectionFile(harness.spec));
  EXPECT_FALSE(reopened.isPartial());
  EXPECT_EQ(reopened.pageCount, 3);
  EXPECT_TRUE(reopened.cachedLayoutLacksImages());
}

// The usual chapter: no marker, no extra file on the card.
TEST_F(BookFusionSectionImagesTest, FinishedLayoutWithItsImagesIsNotMarked) {
  Harness harness;
  {
    Section section(harness.epub, 0, harness.renderer);
    harness.build(section, 3, false);
    ASSERT_TRUE(section.finalizeBuild());
  }
  EXPECT_FALSE(Storage.exists(kMarker));
  Section reopened(harness.epub, 0, harness.renderer);
  ASSERT_TRUE(reopened.loadSectionFile(harness.spec));
  EXPECT_FALSE(reopened.cachedLayoutLacksImages());
}

// Laid out again with memory for the images: the mark goes, so the chapter is not laid out a third time.
TEST_F(BookFusionSectionImagesTest, LayingOutAgainWithImagesClearsTheMark) {
  Harness harness;
  {
    Section section(harness.epub, 0, harness.renderer);
    harness.build(section, 3, true);
    ASSERT_TRUE(section.finalizeBuild());
  }
  ASSERT_TRUE(Storage.exists(kMarker));
  {
    Section again(harness.epub, 0, harness.renderer);
    harness.build(again, 4, false);
    ASSERT_TRUE(again.finalizeBuild());
  }
  EXPECT_FALSE(Storage.exists(kMarker));
  Section reopened(harness.epub, 0, harness.renderer);
  ASSERT_TRUE(reopened.loadSectionFile(harness.spec));
  EXPECT_EQ(reopened.pageCount, 4);
  EXPECT_FALSE(reopened.cachedLayoutLacksImages());
}

// Laid out again and the images were left out again: still marked, and the layout is readable.
TEST_F(BookFusionSectionImagesTest, LayingOutAgainWithoutImagesKeepsTheMarkAndTheLayout) {
  Harness harness;
  for (int round = 0; round < 2; ++round) {
    Section section(harness.epub, 0, harness.renderer);
    harness.build(section, 3, true);
    ASSERT_TRUE(section.finalizeBuild());
  }
  Section reopened(harness.epub, 0, harness.renderer);
  ASSERT_TRUE(reopened.loadSectionFile(harness.spec));
  EXPECT_EQ(reopened.pageCount, 3);
  EXPECT_TRUE(reopened.cachedLayoutLacksImages());
}

// A layout cut short while the chapter is laid out again (the book closed) replaces the finished one with a
// suspended one: it is resumed on the next open by itself, so it does not count as "lacks images", and the
// reader shows its pages. The mark is settled when that build finishes.
TEST_F(BookFusionSectionImagesTest, SuspendedLayoutIsResumedNotRestarted) {
  Harness harness;
  {
    Section section(harness.epub, 0, harness.renderer);
    harness.build(section, 3, true);
    ASSERT_TRUE(section.finalizeBuild());
  }
  {
    Section again(harness.epub, 0, harness.renderer);
    harness.build(again, 2, false);
    ASSERT_TRUE(again.commitBuildFile(kPartialVersion, 10, 100));
    again.build_.reset();
  }
  Section reopened(harness.epub, 0, harness.renderer);
  ASSERT_TRUE(reopened.loadSectionFile(harness.spec));
  EXPECT_TRUE(reopened.isPartial());
  EXPECT_EQ(reopened.pageCount, 2);
  EXPECT_FALSE(reopened.cachedLayoutLacksImages());

  harness.build(reopened, 5, false);
  ASSERT_TRUE(reopened.finalizeBuild());
  EXPECT_FALSE(Storage.exists(kMarker));
}

// A failed commit keeps the previous layout; with its mark it is laid out again later (never images lost for
// good without a mark).
TEST_F(BookFusionSectionImagesTest, FailedCommitLeavesAReadableLayout) {
  Harness harness;
  {
    Section section(harness.epub, 0, harness.renderer);
    harness.build(section, 3, false);
    ASSERT_TRUE(section.finalizeBuild());
  }
  {
    Section again(harness.epub, 0, harness.renderer);
    harness.build(again, 4, true);
    Storage.failRenameFrom = again.binTmpPath();
    EXPECT_FALSE(again.finalizeBuild());
  }
  Section reopened(harness.epub, 0, harness.renderer);
  ASSERT_TRUE(reopened.loadSectionFile(harness.spec));
  EXPECT_EQ(reopened.pageCount, 3);
  // The mark is written before the layout is moved into place: this costs one extra layout later.
  EXPECT_TRUE(reopened.cachedLayoutLacksImages());
}

// Clearing the chapter cache removes the mark with it.
TEST_F(BookFusionSectionImagesTest, ClearCacheRemovesTheMark) {
  Harness harness;
  Section section(harness.epub, 0, harness.renderer);
  harness.build(section, 3, true);
  ASSERT_TRUE(section.finalizeBuild());
  ASSERT_TRUE(Storage.exists(kMarker));
  EXPECT_TRUE(section.clearCache());
  EXPECT_FALSE(Storage.exists(kMarker));
  EXPECT_FALSE(Storage.exists(section.filePath.c_str()));
}
