// High-level encode/decode tests.
//
// The fixture book and the expected CFIs, chapter indices and page_position_in_book values are ported from
// crosspoint-sync test/bookfusion-position.test.ts (commit d535274), MIT License,
// Copyright (c) 2026 Justin Mitchell. crosspoint-sync addresses text by KOReader XPath; the XPath -> source
// offset translations are noted next to each vector. Its "Visible chapter text" coordinates are exactly
// CrossInk source offsets for these books: "Title" 0-4, "Pre😀" 5-8, "bold" 9-12, " tail&end" 13-21.

#include <BookFusionChapterWalker.h>
#include <BookFusionEpubSource.h>
#include <BookFusionPosition.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "TestBook.h"

using namespace bookfusion;

namespace {

struct Book {
  explicit Book(Epub e, const size_t chunk = 1024) : epub(std::move(e)), source(epub, chunk) {
    status = buildSpineCfiMap(source, map);
  }
  Epub epub;
  EpubChapterSource source;
  SpineCfiMap map;
  Status status = Status::Ok;
};

std::unique_ptr<Book> openBook(Epub epub, const size_t chunk = 1024) {
  auto book = std::make_unique<Book>(std::move(epub), chunk);
  EXPECT_EQ(book->status, Status::Ok);
  return book;
}

std::unique_ptr<Book> fixture(const std::string& body = bfpos_test::kDefaultBody) {
  return openBook(bfpos_test::fixtureBook(body));
}

struct Enc {
  Status status;
  std::unique_ptr<EncodedPosition> pos;
};

Enc enc(Book& book, const int spine, const uint32_t offset, const bool chapterStart = false) {
  Enc out{Status::Ok, std::make_unique<EncodedPosition>()};
  out.status = encode(book.source, book.map, spine, chapterStart, offset, *out.pos);
  return out;
}

struct Dec {
  Status status;
  std::unique_ptr<DecodedPosition> pos;
};

Dec dec(Book& book, const std::string& cfi) {
  Dec out{Status::Ok, std::make_unique<DecodedPosition>()};
  out.status = decode(book.source, book.map, cfi.c_str(), *out.pos);
  return out;
}

// --- crosspoint-sync "BookFusion XPath conversion" ---------------------------------------------------------

TEST(BookFusionPosition, ResolvesPackageBodyElementIndicesAndExactTextPosition) {
  auto book = fixture();
  // XPATH /body/DocFragment[2]/body/p[1]/text()[2].5 == chapter 2, source offset 18 ('&').
  const Enc e = enc(*book, 1, 18);
  ASSERT_EQ(e.status, Status::Ok);
  EXPECT_STREQ(e.pos->cfi, "epubcfi(/8/4!/6/4/3:5)");
  EXPECT_EQ(e.pos->chapterIndex, 1);
  EXPECT_NEAR(e.pos->pagePositionInBook, (1 + 19.0 / 23) / 2, 1e-12);
  EXPECT_EQ(e.pos->sourceOffset, 18u);
  EXPECT_FALSE(e.pos->clamped);
}

TEST(BookFusionPosition, ConvertsCodepointOffsetsToUtf16WithoutSplittingASurrogatePair) {
  auto book = fixture();
  // p/text().4 is the end of "Pre😀" (source 9). crosspoint-sync emits the end of that text node,
  // /6/4/1:5; CrossInk encodes source offset 9 at the codepoint itself, the start of "bold". Same position.
  const Enc e = enc(*book, 1, 9);
  ASSERT_EQ(e.status, Status::Ok);
  EXPECT_STREQ(e.pos->cfi, "epubcfi(/8/4!/6/4/2/1:0)");
  EXPECT_NEAR(e.pos->pagePositionInBook, (1 + 10.0 / 23) / 2, 1e-12);
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/4/1:5)").pos->sourceOffset, 9u);
  EXPECT_EQ(dec(*book, e.pos->cfi).pos->sourceOffset, 9u);
}

TEST(BookFusionPosition, UsesAbsoluteSiblingIndicesRatherThanSameTagXPathIndices) {
  auto book = fixture("<p>One</p><aside>Two</aside><p>Three</p>");
  // p[2] == source 6. crosspoint-sync points at the element (/6/6); CrossInk at its first text.
  const Enc e = enc(*book, 1, 6);
  ASSERT_EQ(e.status, Status::Ok);
  EXPECT_STREQ(e.pos->cfi, "epubcfi(/8/4!/6/6/1:0)");
  EXPECT_NEAR(e.pos->pagePositionInBook, (1 + 6.0 / 11) / 2, 1e-12);
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/6)").pos->sourceOffset, 6u);
}

TEST(BookFusionPosition, CoalescesCommentCdataPiSeparatedTextIntoTheCorrectSlot) {
  auto book = fixture("<p>ab<!--split-->cd<![CDATA[ef]]><?pi split?>gh<em>x</em>ij</p>");
  // p/text()[4].1 == 'h' == source 7.
  const Enc e = enc(*book, 1, 7);
  ASSERT_EQ(e.status, Status::Ok);
  EXPECT_STREQ(e.pos->cfi, "epubcfi(/8/4!/6/2/1:7)");
  EXPECT_NEAR(e.pos->pagePositionInBook, (1 + 7.0 / 11) / 2, 1e-12);
}

TEST(BookFusionPosition, ChapterStartOfTheFirstChapter) {
  auto book = fixture();
  // crosspoint-sync: /body/DocFragment/body -> {cfi: epubcfi(/8/2!/4), chapter_index: 0, ppib: 0}.
  // CrossInk's chapter start is the first text of the chapter, which BookFusion resolves identically.
  const Enc e = enc(*book, 0, 0, true);
  ASSERT_EQ(e.status, Status::Ok);
  EXPECT_STREQ(e.pos->cfi, "epubcfi(/8/2!/4/2/1:0)");
  EXPECT_EQ(e.pos->chapterIndex, 0);
  EXPECT_EQ(e.pos->pagePositionInBook, 0.0);
  const Dec bodyOnly = dec(*book, "epubcfi(/8/2!/4)");
  ASSERT_EQ(bodyOnly.status, Status::Ok);
  EXPECT_EQ(bodyOnly.pos->spineIndex, 0);
  EXPECT_EQ(bodyOnly.pos->sourceOffset, 0u);
}

// --- crosspoint-sync "BookFusion CFI conversion" -----------------------------------------------------------

struct DecodeVector {
  const char* cfi;
  int spine;
  uint32_t sourceOffset;  // the vector's XPath, as a CrossInk source offset
};

class BookFusionDecodeVectors : public ::testing::TestWithParam<DecodeVector> {};

TEST_P(BookFusionDecodeVectors, ResolvesAndRoundTrips) {
  auto book = fixture();
  const Dec d = dec(*book, GetParam().cfi);
  ASSERT_EQ(d.status, Status::Ok) << statusName(d.status);
  EXPECT_EQ(d.pos->spineIndex, GetParam().spine);
  EXPECT_EQ(d.pos->sourceOffset, GetParam().sourceOffset);
  const Enc e = enc(*book, d.pos->spineIndex, d.pos->sourceOffset);
  ASSERT_EQ(e.status, Status::Ok);
  EXPECT_EQ(dec(*book, e.pos->cfi).pos->sourceOffset, GetParam().sourceOffset);
}

INSTANTIATE_TEST_SUITE_P(CrosspointSync, BookFusionDecodeVectors,
                         ::testing::Values(DecodeVector{"epubcfi(/8/4!/6/4/3:5)", 1, 18},       // p[1]/text()[2].5
                                           DecodeVector{"epubcfi(/8/4!/6/4/1:5)", 1, 9},        // p[1]/text()[1].4
                                           DecodeVector{"epubcfi(/8/4[b]!/6/4/1)", 1, 5},       // p[1]/text()[1].0
                                           DecodeVector{"epubcfi(/8/4!/6/4/1)", 1, 5},          // p[1]/text()[1].0
                                           DecodeVector{"epubcfi(/8/4!/6/4)", 1, 5},            // p[1]
                                           DecodeVector{"epubcfi(/8/2!/4)", 0, 0},              // DocFragment[1]/body
                                           DecodeVector{"epubcfi(/8/4!/6/4,/1:5,/1:6)", 1, 9},  // range -> its start
                                           DecodeVector{"epubcfi(/8/4!/6,/4/1:0,/4/1:2)", 1, 5}));

TEST(BookFusionPosition, CountsActualTextNodesIncludingAdjacentTextAndMissingSlots) {
  auto book = fixture(
      "<h1>Title</h1><p><em>x</em>ab<!--split-->cd<![CDATA[\xF0\x9F\x98\x80"
      "f]]><b>x</b>end</p>");
  // p[1]/text()[3].1 == 'f' == source 11.
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/4/3:6)").pos->sourceOffset, 11u);
  EXPECT_STREQ(enc(*book, 1, 11).pos->cfi, "epubcfi(/8/4!/6/4/3:6)");
}

TEST(BookFusionPosition, ResolvesAnEmptyTextSlotToTheAdjacentElement) {
  auto book = fixture("<div><p>a</p><p>b</p></div>");
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/2/1)").pos->sourceOffset, 0u);    // div[1]/p[1]
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/2/3)").pos->sourceOffset, 1u);    // div[1]/p[2]
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/2/5:0)").pos->sourceOffset, 0u);  // div[1]
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/2/1:1)").status, Status::OutOfRange);
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/2/7)").status, Status::OutOfRange);
}

TEST(BookFusionPosition, ValidatesEscapedIdsAndAcceptsTextAssertionsAndSideBias) {
  auto book = fixture("<p id=\"a]!/;b\">hello</p>");
  const Dec d = dec(*book, "epubcfi(/8/4!/6/2[a^]!/^;b]/1:2[he,llo;s=b])");
  ASSERT_EQ(d.status, Status::Ok);
  EXPECT_EQ(d.pos->sourceOffset, 2u);  // p[1]/text()[1].2
  EXPECT_STREQ(d.pos->anchorId, "a]!/;b");
}

struct RejectVector {
  const char* cfi;
  Status status;
};

class BookFusionRejectVectors : public ::testing::TestWithParam<RejectVector> {};

TEST_P(BookFusionRejectVectors, WithoutGuessing) {
  auto book = fixture();
  const Dec d = dec(*book, GetParam().cfi);
  EXPECT_EQ(d.status, GetParam().status) << statusName(d.status);
}

// crosspoint-sync's rejection table, with the status CrossInk reports for each.
INSTANTIATE_TEST_SUITE_P(
    CrosspointSync, BookFusionRejectVectors,
    ::testing::Values(
        RejectVector{"epubcfi(/8/4!/6/4/1:4)", Status::SurrogateSplit},  // inside the emoji
        RejectVector{"epubcfi(/8/4!/6/4/1:99)", Status::OutOfRange},
        RejectVector{"epubcfi(/8/4!/6/4/5:0)", Status::OutOfRange},
        RejectVector{"epubcfi(/8/4!/6/4[wrong])", Status::AssertionMismatch},
        RejectVector{"epubcfi(/6/4!/6/4)", Status::EditionMismatch},
        RejectVector{"epubcfi(/8/6!/6/4)", Status::EditionMismatch}, RejectVector{"epubcfi(/8/4!/2)", Status::NotFound},
        RejectVector{"epubcfi(/8/4!/6/4/1:0/2)", Status::BadCfi},
        // crosspoint-sync rejects this shape outright; CrossInk accepts "offset after an even step"
        // (BookFusion writes it) and rejects it because offset 4 splits the emoji.
        RejectVector{"epubcfi(/8/4!/6/4:4)", Status::SurrogateSplit},
        RejectVector{"epubcfi(/8/4!/6/4,/1:0)", Status::BadCfi},
        RejectVector{"epubcfi(/8/4!/6/4,,/1:2)", Status::BadCfi},
        RejectVector{"epubcfi(/8/4!/6/4,/1:0,/1:1,/1:2)", Status::BadCfi},
        RejectVector{"epubcfi(/8,/4!/6/4/1:0,/1:2)", Status::BadCfi},
        RejectVector{"epubcfi(/8/4!/6/4@1:2)", Status::BadCfi},
        RejectVector{"epubcfi(/8/4!/6/4[unterminated)", Status::BadCfi}, RejectVector{"not a cfi", Status::BadCfi},
        // More: wrong itemref assertion, missing elements, slots past the end.
        RejectVector{"epubcfi(/8/4[a]!/6/4)", Status::EditionMismatch},
        RejectVector{"epubcfi(/8[spine]/4!/6/4)", Status::EditionMismatch},
        RejectVector{"epubcfi(/8/4!/6/98)", Status::NotFound}, RejectVector{"epubcfi(/8/4!/6/99)", Status::OutOfRange},
        RejectVector{"epubcfi(/8/4!/99)", Status::OutOfRange}));

// --- crosspoint-sync "epubRangeCfi" / "epubRangeOffsets" ---------------------------------------------------

TEST(BookFusionPosition, BuildsRangeCfisLikeEpubRangeCfi) {
  auto book = fixture();
  char cfi[kMaxCfiLen + 1];
  ASSERT_EQ(encodeRange(book->source, book->map, 1, 9, 18, cfi, sizeof(cfi)), Status::Ok);
  EXPECT_STREQ(cfi, "epubcfi(/8/4!/6/4,/2/1:0,/3:5)");  // "bold tail"
  ASSERT_EQ(encodeRange(book->source, book->map, 1, 5, 9, cfi, sizeof(cfi)), Status::Ok);
  EXPECT_STREQ(cfi, "epubcfi(/8/4!/6/4,/1:0,/1:5)");  // "Pre😀"

  auto scripted = fixture("<p>ab<script>xyz</script>cd</p>");
  ASSERT_EQ(encodeRange(scripted->source, scripted->map, 1, 1, 3, cfi, sizeof(cfi)), Status::Ok);
  EXPECT_STREQ(cfi, "epubcfi(/8/4!/6/2,/1:1,/3:1)");  // "bc"
  EXPECT_EQ(encodeRange(scripted->source, scripted->map, 1, 2, 9, cfi, sizeof(cfi)), Status::OutOfRange);
  EXPECT_EQ(encodeRange(scripted->source, scripted->map, 1, 3, 3, cfi, sizeof(cfi)), Status::OutOfRange);
}

TEST(BookFusionPosition, MapsARangeCfiBackToSourceOffsets) {
  auto book = fixture();
  int spine = -1;
  uint32_t start = 0;
  uint32_t end = 0;
  ASSERT_EQ(decodeRange(book->source, book->map, "epubcfi(/8/4!/6/4,/2/1:0,/3:5)", spine, start, end), Status::Ok);
  EXPECT_EQ(spine, 1);
  EXPECT_EQ(start, 9u);
  EXPECT_EQ(end, 18u);
  // Another reader's split of the same range, with an itemref assertion.
  ASSERT_EQ(decodeRange(book->source, book->map, "epubcfi(/8/4[b]!/6,/4/2/1:0,/4/3:5)", spine, start, end), Status::Ok);
  EXPECT_EQ(start, 9u);
  EXPECT_EQ(end, 18u);
  // UTF-16 offsets around an astral character become codepoints.
  ASSERT_EQ(decodeRange(book->source, book->map, "epubcfi(/8/4!/6/4,/1:3,/1:5)", spine, start, end), Status::Ok);
  EXPECT_EQ(start, 8u);
  EXPECT_EQ(end, 9u);
  EXPECT_EQ(decodeRange(book->source, book->map, "epubcfi(/8/4!/6/4/1:3)", spine, start, end), Status::BadCfi);
}

// --- crosspoint-sync "BookFusion stored position maps": round trips -----------------------------------------

std::vector<uint32_t> eligibleOffsets(Book& book, const int spine, const bool wordStartsOnly) {
  struct Ctx {
    std::vector<uint32_t> out;
    bool previousEligible = false;
    bool wordStartsOnly;
  } ctx{{}, false, wordStartsOnly};
  auto walker = std::make_unique<ChapterWalker>();
  walker->beginScan();
  walker->setObserver(
      [](void* c, const ChapterWalker::CodepointInfo& info) {
        auto* x = static_cast<Ctx*>(c);
        const bool space = info.cp == ' ' || info.cp == '\t' || info.cp == '\n' || info.cp == '\r';
        const bool eligible = info.inBody && info.sourceCounted && info.layoutCounted && !space;
        if (eligible && (!x->wordStartsOnly || !x->previousEligible)) x->out.push_back(info.before.srcCp);
        if (info.inBody && info.sourceCounted) x->previousEligible = eligible;
      },
      &ctx);
  EXPECT_TRUE(book.source.streamSpineItem(spine, *walker));
  EXPECT_EQ(walker->finish(), Status::Ok);
  return ctx.out;
}

size_t expectRoundTrips(Book& book, const bool wordStartsOnly, const size_t maxPerChapter) {
  size_t checked = 0;
  for (int spine = 0; spine < book.epub.getSpineItemsCount(); ++spine) {
    SCOPED_TRACE(book.epub.spine[static_cast<size_t>(spine)]);
    std::vector<uint32_t> offsets = eligibleOffsets(book, spine, wordStartsOnly);
    if (offsets.size() > maxPerChapter) {
      std::vector<uint32_t> sample;
      for (size_t i = 0; i < maxPerChapter; ++i) sample.push_back(offsets[i * offsets.size() / maxPerChapter]);
      sample.push_back(offsets.back());
      offsets.swap(sample);
    }
    for (const uint32_t offset : offsets) {
      const Enc e = enc(book, spine, offset);
      EXPECT_EQ(e.status, Status::Ok) << offset;
      if (e.status != Status::Ok) continue;
      EXPECT_EQ(e.pos->sourceOffset, offset);
      EXPECT_GE(e.pos->pagePositionInBook, static_cast<double>(e.pos->chapterIndex) / book.map.itemrefCount());
      EXPECT_LT(e.pos->pagePositionInBook, static_cast<double>(e.pos->chapterIndex + 1) / book.map.itemrefCount());
      EXPECT_TRUE(remoteEditionPlausible(book.map, e.pos->chapterIndex, e.pos->pagePositionInBook));
      const Dec d = dec(book, e.pos->cfi);
      EXPECT_EQ(d.status, Status::Ok) << e.pos->cfi;
      if (d.status != Status::Ok) continue;
      EXPECT_EQ(d.pos->spineIndex, spine);
      EXPECT_EQ(d.pos->sourceOffset, offset) << e.pos->cfi;
      EXPECT_EQ(d.pos->rawSourceOffset, offset) << e.pos->cfi;
      ++checked;
    }
  }
  return checked;
}

TEST(BookFusionPosition, EveryCodepointOfTheStoredMapBooksRoundTrips) {
  const char* bodies[] = {
      bfpos_test::kDefaultBody,
      "<p>ab<!--split-->cd<![CDATA[ef]]><?pi split?>gh<em>x</em>ij</p>",
      "<h1>Title</h1><p><em>x</em>ab<!--split-->cd<![CDATA[\xF0\x9F\x98\x80"
      "f]]><b>x</b>end</p>",
      "<p id=\"a]!/;b\" class=\"c\">hello</p><div><p>a</p><p>b</p></div>",
  };
  size_t checked = 0;
  for (const char* body : bodies) {
    auto book = fixture(body);
    checked += expectRoundTrips(*book, false, 10000);
  }
  EXPECT_GT(checked, 40u);
}

TEST(BookFusionPosition, WordStartsOfTheRepositoryTestEpubsRoundTrip) {
  size_t checked = 0;
  for (const auto& path : bfpos_test::repoTestEpubs()) {
    SCOPED_TRACE(path);
    Epub epub;
    std::string error;
    ASSERT_TRUE(bfpos_test::loadEpubFile(path, epub, &error)) << error;
    auto book = openBook(std::move(epub));
    checked += expectRoundTrips(*book, true, 40);
  }
  EXPECT_GT(checked, 1000u);
}

TEST(BookFusionPosition, ResultsDoNotDependOnTheReadChunkSize) {
  for (const size_t chunk : {size_t{1}, size_t{7}, size_t{4096}}) {
    SCOPED_TRACE(chunk);
    auto book = openBook(bfpos_test::fixtureBook(), chunk);
    const Enc e = enc(*book, 1, 18);
    ASSERT_EQ(e.status, Status::Ok);
    EXPECT_STREQ(e.pos->cfi, "epubcfi(/8/4!/6/4/3:5)");
    EXPECT_NEAR(e.pos->pagePositionInBook, (1 + 19.0 / 23) / 2, 1e-12);
    EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/4/1:5)").pos->sourceOffset, 9u);
  }
}

// --- edition checks ---------------------------------------------------------------------------------------

TEST(BookFusionPosition, ChapterIndexIsTheItemrefOrdinalAndDroppedItemrefsAreEditionMismatches) {
  Epub epub = bfpos_test::simpleBook({bfpos_test::chapter("<p>one</p>"), bfpos_test::chapter("<p>two</p>")});
  // Insert an itemref CrossInk drops (no such manifest item) between the two chapters.
  std::string& opf = epub.files["OEBPS/content.opf"];
  opf.replace(opf.find("<itemref idref=\"c1\"/>"), 0, "<itemref idref=\"gone\"/>");
  bfpos_test::computeCrossInkSpine(epub);
  ASSERT_EQ(epub.getSpineItemsCount(), 2);
  auto book = openBook(std::move(epub));
  ASSERT_EQ(book->map.itemrefCount(), 3);
  const Enc e = enc(*book, 1, 0);
  ASSERT_EQ(e.status, Status::Ok);
  EXPECT_EQ(e.pos->chapterIndex, 2);
  EXPECT_STREQ(e.pos->cfi, "epubcfi(/6/6!/4/2/1:0)");
  EXPECT_NEAR(e.pos->pagePositionInBook, 2.0 / 3.0, 1e-12);
  EXPECT_EQ(dec(*book, "epubcfi(/6/6!/4/2/1:2)").pos->spineIndex, 1);
  EXPECT_EQ(dec(*book, "epubcfi(/6/4!/4/2/1:0)").status, Status::EditionMismatch);
}

TEST(BookFusionPosition, SplitBooksAndStaleMapsAreRefused) {
  auto book = fixture();
  book->epub.sourceSpineMap = true;
  EXPECT_EQ(enc(*book, 1, 0).status, Status::Unsupported);
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/4/3:5)").status, Status::Unsupported);
  book->epub.sourceSpineMap = false;
  book->epub.spine.push_back("Text/extra.xhtml");  // the book changed under a cached map
  EXPECT_EQ(enc(*book, 1, 0).status, Status::EditionMismatch);
  EXPECT_EQ(dec(*book, "epubcfi(/8/4!/6/4/3:5)").status, Status::EditionMismatch);
  book->epub.spine.pop_back();
  EXPECT_EQ(enc(*book, 2, 0).status, Status::NotFound);
  EXPECT_EQ(enc(*book, -1, 0).status, Status::NotFound);
  book->epub.files.erase("Text/ch 2.xhtml");
  EXPECT_EQ(enc(*book, 1, 0).status, Status::ReadFailed);
}

TEST(BookFusionPosition, ACachedMapBlobGivesTheSameResults) {
  auto book = fixture();
  std::vector<uint8_t> blob(book->map.serializedSize());
  ASSERT_EQ(book->map.serialize(blob.data(), blob.size()), blob.size());
  SpineCfiMap cached;
  ASSERT_EQ(cached.deserialize(blob.data(), blob.size()), Status::Ok);
  auto pos = std::make_unique<EncodedPosition>();
  ASSERT_EQ(encode(book->source, cached, 1, false, 18, *pos), Status::Ok);
  EXPECT_STREQ(pos->cfi, "epubcfi(/8/4!/6/4/3:5)");
}

TEST(BookFusionPosition, RemoteEditionPlausibilityIsAWeakCheck) {
  std::vector<std::string> chapters(121, "<html><body><p>x</p></body></html>");
  auto book = openBook(bfpos_test::simpleBook(chapters));
  ASSERT_EQ(book->map.itemrefCount(), 121);
  EXPECT_TRUE(remoteEditionPlausible(book->map, 14, 14.5 / 121));
  EXPECT_TRUE(remoteEditionPlausible(book->map, 0, 0.0));
  EXPECT_TRUE(remoteEditionPlausible(book->map, 120, 120.999 / 121));
  // critique K4: a 114-itemref edition's position (14, 14/114) still looks plausible against 121 itemrefs.
  EXPECT_TRUE(remoteEditionPlausible(book->map, 14, 14.0 / 114));
  EXPECT_FALSE(remoteEditionPlausible(book->map, 14, 0.5));
  EXPECT_FALSE(remoteEditionPlausible(book->map, 14, 3.0 / 121));
  EXPECT_FALSE(remoteEditionPlausible(book->map, 121, 0.99));
  EXPECT_FALSE(remoteEditionPlausible(book->map, -1, 0.0));
  EXPECT_FALSE(remoteEditionPlausible(book->map, 3, NAN));
  EXPECT_FALSE(remoteEditionPlausible(book->map, 3, -0.5));

  auto remote = std::make_unique<RemotePosition>();
  remote->chapterIndex = 14;
  remote->pagePositionInBook = 14.5 / 121;
  EXPECT_TRUE(remoteEditionPlausible(book->map, *remote));
  remote->hasCfi = true;
  std::snprintf(remote->cfi, sizeof(remote->cfi), "epubcfi(/6/30!/4/2/1:0)");
  EXPECT_TRUE(remoteEditionPlausible(book->map, *remote));
  std::snprintf(remote->cfi, sizeof(remote->cfi), "epubcfi(/6/32!/4/2/1:0)");  // itemref 15, not 14
  EXPECT_FALSE(remoteEditionPlausible(book->map, *remote));
  std::snprintf(remote->cfi, sizeof(remote->cfi), "epubcfi(/8/30!/4/2/1:0)");
  EXPECT_FALSE(remoteEditionPlausible(book->map, *remote));
  std::snprintf(remote->cfi, sizeof(remote->cfi), "garbage");
  EXPECT_FALSE(remoteEditionPlausible(book->map, *remote));
}

TEST(BookFusionPosition, DecodeReportsLayoutHintsAndChapterEnd) {
  auto book = openBook(bfpos_test::simpleBook(
      {bfpos_test::chapter("<p id=\"a\">one two</p><p hidden=\"\">secret</p><p id=\"c\">three four</p>")}));
  const Dec d = dec(*book, "epubcfi(/6/2!/4/4/1:0)");  // inside the hidden paragraph
  ASSERT_EQ(d.status, Status::Ok);
  EXPECT_EQ(d.pos->rawSourceOffset, 7u);
  EXPECT_EQ(d.pos->sourceOffset, 13u);  // "three"
  EXPECT_EQ(d.pos->paragraphIndex, 3);
  EXPECT_STREQ(d.pos->anchorId, "c");
  EXPECT_TRUE(d.pos->textFound);
  EXPECT_NEAR(d.pos->chapterFraction, 13.0 / 23.0, 1e-6);
  EXPECT_GT(d.pos->layoutFraction, 0.0f);
  EXPECT_LT(d.pos->layoutFraction, d.pos->chapterFraction);
  const Dec end = dec(*book, "epubcfi(/6/2!/5:0)");
  ASSERT_EQ(end.status, Status::Ok);
  EXPECT_TRUE(end.pos->chapterEnd);
  EXPECT_EQ(end.pos->chapterFraction, 1.0f);
  EXPECT_EQ(end.pos->sourceOffset, 22u);  // last 'r' of "four"
  EXPECT_TRUE(end.pos->resolvedBackward);
  EXPECT_LT(end.pos->sourceOffset, end.pos->rawSourceOffset);
  EXPECT_FALSE(d.pos->resolvedBackward);
  EXPECT_FALSE(d.pos->truncated);
}

// Review F5: a point in hidden text that no visible text follows (an EPUB 3 nav page-list) resolves BACKWARD
// to the last visible codepoint before it, and says so.
TEST(BookFusionPosition, TrailingHiddenTextResolvesBackwardAndSaysSo) {
  auto book = openBook(bfpos_test::simpleBook(
      {bfpos_test::chapter("<p>one two</p><nav hidden=\"\"><ol><li>page 1</li><li>page 2</li></ol></nav>")}));
  const Dec d = dec(*book, "epubcfi(/6/2!/4/4/2/4/1:5)");  // "2" of "page 2"
  ASSERT_EQ(d.status, Status::Ok);
  EXPECT_EQ(d.pos->rawSourceOffset, 18u);  // "one two" 0-6, "page 1" 7-12, "page 2" 13-18
  EXPECT_EQ(d.pos->sourceOffset, 6u);      // the last 'o' of "two"
  EXPECT_TRUE(d.pos->resolvedBackward);
  EXPECT_TRUE(d.pos->textFound);
  EXPECT_FALSE(d.pos->chapterEnd);
  const Dec forward = dec(*book, "epubcfi(/6/2!/4/2/1:3)");  // the space: snaps forward to "two"
  ASSERT_EQ(forward.status, Status::Ok);
  EXPECT_EQ(forward.pos->sourceOffset, 4u);
  EXPECT_FALSE(forward.pos->resolvedBackward);
}

// Review F3: CrossInk lays out a chapter with malformed markup up to the first XML error (plus a warning
// page). Sync must keep working for that part instead of failing the whole chapter with ParseError.
TEST(BookFusionPosition, MalformedChaptersSyncUpToTheMarkupError) {
  auto book =
      openBook(bfpos_test::simpleBook({bfpos_test::chapter("<p>Hello world</p><p>bad <b>tag</i> after</p><p>never</p>"),
                                       bfpos_test::chapter("<p>ok</p>")}));
  const Enc e = enc(*book, 0, 6);
  ASSERT_EQ(e.status, Status::Ok);
  EXPECT_STREQ(e.pos->cfi, "epubcfi(/6/2!/4/2/1:6)");
  EXPECT_TRUE(e.pos->truncated);
  EXPECT_FALSE(e.pos->clamped);
  EXPECT_EQ(e.pos->utf16Total, 18u);  // "Hello world" + "bad " + "tag": the text before the error
  EXPECT_DOUBLE_EQ(e.pos->pagePositionInBook, (6.0 / 18.0) / 2.0);
  const Enc past = enc(*book, 0, 1000);
  ASSERT_EQ(past.status, Status::Ok);
  EXPECT_TRUE(past.pos->clamped);
  EXPECT_STREQ(past.pos->cfi, "epubcfi(/6/2!/4/4/2/1:2)");

  const Dec d = dec(*book, e.pos->cfi);
  ASSERT_EQ(d.status, Status::Ok);
  EXPECT_EQ(d.pos->sourceOffset, 6u);
  EXPECT_TRUE(d.pos->truncated);
  EXPECT_NEAR(d.pos->chapterFraction, 6.0 / 18.0, 1e-6);
  EXPECT_EQ(dec(*book, "epubcfi(/6/2!/4/6/1:0)").status, Status::ParseError);  // after the error

  char cfi[kMaxCfiLen + 1];
  ASSERT_EQ(encodeRange(book->source, book->map, 0, 0, 5, cfi, sizeof(cfi)), Status::Ok);
  EXPECT_STREQ(cfi, "epubcfi(/6/2!/4/2,/1:0,/1:5)");
  EXPECT_EQ(encodeRange(book->source, book->map, 0, 12, 20, cfi, sizeof(cfi)), Status::ParseError);

  const Enc next = enc(*book, 1, 0);
  ASSERT_EQ(next.status, Status::Ok);
  EXPECT_FALSE(next.pos->truncated);
}

// Review F4: encodeRange output must always parse back. A range whose shared parent is the body and whose
// end lies 35..46 elements deeper had an end local longer than the old 32-step parse limit.
TEST(BookFusionPosition, DeepRangeEndsRoundTripThroughDecodeRange) {
  for (const int levels : {35, 46, 47}) {
    SCOPED_TRACE(levels);
    std::string body = "<p>a</p>";
    for (int i = 0; i < levels; ++i) body += "<div>";
    body += "x";
    for (int i = 0; i < levels; ++i) body += "</div>";
    auto book = openBook(bfpos_test::simpleBook({bfpos_test::chapter(body)}));
    char cfi[kMaxCfiLen + 1];
    const Status status = encodeRange(book->source, book->map, 0, 0, 2, cfi, sizeof(cfi));
    if (levels == 47) {
      EXPECT_EQ(status, Status::TooDeep);  // 'x' is below ChapterWalker::kMaxDepth
      continue;
    }
    ASSERT_EQ(status, Status::Ok);
    int spine = -1;
    uint32_t start = 99;
    uint32_t end = 99;
    ASSERT_EQ(decodeRange(book->source, book->map, cfi, spine, start, end), Status::Ok) << cfi;
    EXPECT_EQ(spine, 0);
    EXPECT_EQ(start, 0u);
    EXPECT_EQ(end, 2u);
    const Dec d = dec(*book, cfi);  // a range decodes to its start
    ASSERT_EQ(d.status, Status::Ok);
    EXPECT_EQ(d.pos->sourceOffset, 0u);
  }
}

}  // namespace
