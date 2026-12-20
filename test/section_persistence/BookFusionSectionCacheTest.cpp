// CrossInk BookFusion fork (review 2026-12-20, B-H7): Section.cpp built as the X4 Pro builds it
// (CROSSINK_BOOKFUSION=1). The fork's section caches carry their own magic, so a cache written by upstream
// CrossInk (or by a fork firmware from before the magic) is never accepted, whatever version number it has,
// and the version numbers stay upstream's.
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

extern uint32_t testHyphenationIdentity;
extern std::vector<BookMetadataCache::TocEntry> testTocEntries;

namespace {
// Upstream's numbers at this revision (lib/Epub/Epub/Section.cpp). The fork must not use its own.
constexpr uint8_t kUpstreamFullVersion = 118;
constexpr uint8_t kUpstreamPartialVersion = 0xE7;
// What the fork wrote before it had its own magic.
constexpr uint8_t kOldForkFullVersion = 119;
constexpr uint8_t kOldForkPartialVersion = 0xB9;
const std::vector<uint8_t> kUpstreamMagic = {0xFF, 'C', 'X', 'S'};
const std::vector<uint8_t> kForkMagic = {0xFF, 'B', 'F', 1};

ReaderRenderSpec renderSpec() {
  ReaderRenderSpec spec;
  spec.fontId = 3;
  spec.viewportWidth = 480;
  spec.viewportHeight = 800;
  spec.hyphenationEnabled = true;
  spec.wordSpacing = 2;
  return spec;
}

struct SectionHarness {
  Epub epub{"/books/test.epub", "/cache"};
  GfxRenderer renderer;
  Section section;
  SectionHarness() : section(epub, 0, renderer, sectionCacheSuffixForRenderMode(EpubRenderMode::CrossInkDefault)) {}
  ReaderRenderSpec spec = renderSpec();

  void begin() {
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
    section.build_ = std::move(context);
    ASSERT_TRUE(Storage.openFileForWrite("TEST", section.build_->tmpSectionPath, section.file));
    ASSERT_TRUE(section.writeSectionFileHeader(spec));
  }

  void appendPages(const size_t count) {
    for (size_t i = 0; i < count; ++i) {
      ASSERT_EQ(section.build_->pageIndex.prepareAppend(), SectionPageIndex::PrepareResult::Ready);
      const uint32_t offset = section.onPageComplete(std::make_unique<Page>());
      ASSERT_NE(offset, 0U);
      section.build_->pageIndex.appendPrepared({offset, static_cast<uint16_t>(i * 3U), static_cast<uint16_t>(i * 5U),
                                                static_cast<uint32_t>(i * 17U), static_cast<uint32_t>(i * 13U)});
    }
  }

  // A committed cache of `pages` pages; `partial` writes a suspended build.
  void writeCache(const size_t pages, const bool partial) {
    begin();
    appendPages(pages);
    ASSERT_TRUE(section.commitBuildFile(partial ? kUpstreamPartialVersion : kUpstreamFullVersion, partial ? 100 : 0,
                                        partial ? 200 : 0));
    section.build_.reset();
    section.buildComplete_ = true;
  }

  std::vector<uint8_t> cacheBytes() const { return Storage.bytes(section.filePath); }
  bool reopens() {
    Section reopened(epub, 0, renderer);
    return reopened.loadSectionFile(spec);
  }
};

class BookFusionSectionCacheTest : public testing::Test {
 protected:
  void SetUp() override {
    Storage.reset();
    testTocEntries.clear();
    testHyphenationIdentity = 1;
  }
};

TEST_F(BookFusionSectionCacheTest, ForkCachesCarryTheForkMagicAndUpstreamsVersionNumbers) {
  for (const bool partial : {false, true}) {
    SectionHarness harness;
    harness.writeCache(3, partial);
    const std::vector<uint8_t> bytes = harness.cacheBytes();
    ASSERT_GT(bytes.size(), 5U);
    EXPECT_EQ(std::vector<uint8_t>(bytes.begin(), bytes.begin() + 4), kForkMagic);
    EXPECT_EQ(bytes[4], partial ? kUpstreamPartialVersion : kUpstreamFullVersion);
  }
}

TEST_F(BookFusionSectionCacheTest, ForkCacheReopensWithItsPages) {
  for (const bool partial : {false, true}) {
    SectionHarness harness;
    harness.writeCache(5, partial);
    Section reopened(harness.epub, 0, harness.renderer);
    ASSERT_TRUE(reopened.loadSectionFile(harness.spec));
    EXPECT_EQ(reopened.isPartial(), partial);
    EXPECT_EQ(reopened.pageCount, 5);
    EXPECT_NE(reopened.loadPage(4), nullptr);
  }
}

// The same bytes under upstream's magic: what an upstream firmware with the same version number would have
// written (its layout differs: image alt text advances the word source offsets there).
TEST_F(BookFusionSectionCacheTest, UpstreamCacheWithTheSameVersionNumberIsRebuilt) {
  for (const bool partial : {false, true}) {
    SectionHarness harness;
    harness.writeCache(3, partial);
    std::vector<uint8_t> bytes = harness.cacheBytes();
    std::copy(kUpstreamMagic.begin(), kUpstreamMagic.end(), bytes.begin());
    Storage.put(harness.section.filePath, bytes);
    EXPECT_FALSE(harness.reopens());
    // Rejected caches are removed so the chapter is laid out again.
    EXPECT_FALSE(Storage.exists(harness.section.filePath.c_str()));
  }
}

// Caches of the fork's earlier firmware (upstream's magic with 119 / 0xB9), and those numbers under the fork's
// magic: upstream reaches 119 on its own, so the number must mean nothing here.
TEST_F(BookFusionSectionCacheTest, OldForkVersionNumbersAreNotAccepted) {
  for (const uint8_t version : {kOldForkFullVersion, kOldForkPartialVersion}) {
    for (const bool forkMagic : {false, true}) {
      SectionHarness harness;
      harness.writeCache(3, version == kOldForkPartialVersion);
      std::vector<uint8_t> bytes = harness.cacheBytes();
      if (!forkMagic) std::copy(kUpstreamMagic.begin(), kUpstreamMagic.end(), bytes.begin());
      bytes[4] = version;
      Storage.put(harness.section.filePath, bytes);
      EXPECT_FALSE(harness.reopens()) << "version " << static_cast<unsigned>(version) << " forkMagic " << forkMagic;
    }
  }
}
}  // namespace
