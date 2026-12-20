#include <BookFusionCfi.h>
#include <BookFusionEpubSource.h>
#include <BookFusionPosition.h>
#include <BookFusionSpineMap.h>
#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "TestBook.h"

using namespace bookfusion;

namespace {

uint32_t hashOf(const char* text) { return fnv1a32(text, strlen(text)); }

Epub bookWithOpf(const std::string& opf) {
  Epub epub;
  epub.files["META-INF/container.xml"] =
      "<container><rootfiles><rootfile full-path=\"OPS/book.opf\" media-type=\"application/oebps-package+xml\"/>"
      "</rootfiles></container>";
  epub.files["OPS/book.opf"] = opf;
  bfpos_test::computeCrossInkSpine(epub);
  return epub;
}

Status buildFrom(const Epub& epub, SpineCfiMap& map, size_t chunk = 1024) {
  EpubChapterSource source(epub, chunk);
  return buildSpineCfiMap(source, map);
}

TEST(BookFusionSpineMap, CrosspointSyncFixtureHasPackageStepEightAndTwoItemrefs) {
  const Epub epub = bfpos_test::fixtureBook();
  SpineCfiMap map;
  ASSERT_EQ(buildFrom(epub, map), Status::Ok);
  EXPECT_EQ(map.packageStep(), 8u);  // metadata, manifest, guide, spine
  ASSERT_EQ(map.itemrefCount(), 2);
  EXPECT_EQ(map.crossInkSpineCount(), 2);
  EXPECT_EQ(map.item(0).itemStep, 2u);
  EXPECT_EQ(map.item(1).itemStep, 4u);
  EXPECT_EQ(map.item(1).idrefHash, hashOf("b"));
  EXPECT_EQ(map.item(1).idHash, fnv1a32Empty());
  EXPECT_EQ(map.itemrefForSpine(1), 1);
  EXPECT_EQ(map.itemrefForStep(4), 1);
  EXPECT_EQ(map.itemrefForStep(6), -1);
  EXPECT_EQ(map.spineIdHash(), fnv1a32Empty());
}

TEST(BookFusionSpineMap, KeepsEveryItemrefButReplaysCrossInksDroppedItemrefs) {
  const Epub epub = bookWithOpf(
      "<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\">"
      "<metadata><title>x</title></metadata><manifest><item id=\"c1\" href=\"c1.xhtml\"/>"
      "<item id=\"c2\" href=\"c2.xhtml\"/><item id=\"nav\" href=\"nav.xhtml\"/></manifest>"
      "<spine toc=\"ncx\" id=\"sp\"><itemref idref=\"c1\"/><itemref idref=\"missing\"/>"
      "<itemref idref=\"nav\" linear=\"no\"/><itemref/><itemref idref=\"c2\" id=\"ir5\"/></spine></package>");
  ASSERT_EQ(epub.getSpineItemsCount(), 3);  // CrossInk: c1, nav, c2
  SpineCfiMap map;
  ASSERT_EQ(buildFrom(epub, map), Status::Ok);
  EXPECT_EQ(map.packageStep(), 6u);
  EXPECT_EQ(map.spineIdHash(), hashOf("sp"));
  ASSERT_EQ(map.itemrefCount(), 5);
  EXPECT_EQ(map.crossInkSpineCount(), 3);
  const int16_t spines[] = {0, -1, 1, -1, 2};
  for (uint16_t i = 0; i < 5; ++i) {
    EXPECT_EQ(map.item(i).itemStep, 2u * (i + 1u));
    EXPECT_EQ(map.item(i).crossInkSpine, spines[i]);
  }
  EXPECT_EQ(map.item(4).idHash, hashOf("ir5"));
  EXPECT_EQ(map.itemrefForSpine(2), 4);  // chapter_index is the itemref ordinal, not the CrossInk index
}

TEST(BookFusionSpineMap, PrefixedNamespacesAndForeignSpineChildren) {
  const Epub epub = bookWithOpf(
      "<opf:package xmlns:opf=\"http://www.idpf.org/2007/opf\" xmlns:x=\"urn:x\"><opf:metadata/><opf:manifest>"
      "<opf:item id=\"a\" href=\"a.xhtml\"/><opf:item id=\"b\" href=\"b.xhtml\"/></opf:manifest>"
      "<x:extension/><opf:spine><x:note/><opf:itemref idref=\"a\"/><opf:itemref idref=\"b\"/></opf:spine>"
      "</opf:package>");
  SpineCfiMap map;
  ASSERT_EQ(buildFrom(epub, map), Status::Ok);
  EXPECT_EQ(map.packageStep(), 8u);  // metadata, manifest, x:extension, spine
  ASSERT_EQ(map.itemrefCount(), 2);
  EXPECT_EQ(map.item(0).itemStep, 4u);  // x:note is element child 1 of <spine>
  EXPECT_EQ(map.item(1).itemStep, 6u);
  EXPECT_EQ(map.crossInkSpineCount(), 2);
}

TEST(BookFusionSpineMap, ItemsDeclaredAfterTheSpineAreDroppedLikeContentOpfParser) {
  const Epub epub = bookWithOpf(
      "<package><metadata/><spine><itemref idref=\"a\"/></spine><manifest><item id=\"a\" href=\"a.xhtml\"/>"
      "</manifest></package>");
  EXPECT_EQ(epub.getSpineItemsCount(), 0);
  SpineCfiMap map;
  ASSERT_EQ(buildFrom(epub, map), Status::Ok);
  EXPECT_EQ(map.itemrefCount(), 1);
  EXPECT_EQ(map.crossInkSpineCount(), 0);
  EXPECT_EQ(map.item(0).crossInkSpine, -1);
}

TEST(BookFusionSpineMap, ChunkSizeDoesNotMatter) {
  const Epub epub = bfpos_test::fixtureBook();
  SpineCfiMap reference;
  ASSERT_EQ(buildFrom(epub, reference), Status::Ok);
  for (const size_t chunk : {size_t{1}, size_t{7}, size_t{4096}}) {
    SpineCfiMap map;
    ASSERT_EQ(buildFrom(epub, map, chunk), Status::Ok);
    EXPECT_EQ(map.editionFingerprint(), reference.editionFingerprint());
    EXPECT_EQ(map.packageStep(), reference.packageStep());
  }
}

TEST(BookFusionSpineMap, RejectsBrokenPackages) {
  SpineCfiMap map;
  EXPECT_EQ(buildFrom(bookWithOpf("<package><metadata/><manifest/></package>"), map), Status::ParseError);
  EXPECT_FALSE(map.valid());
  EXPECT_EQ(buildFrom(bookWithOpf("<package><spine>"), map), Status::ParseError);
  EXPECT_EQ(buildFrom(bookWithOpf("<container><spine/></container>"), map), Status::ParseError);
  Epub noContainer = bfpos_test::fixtureBook();
  noContainer.files.erase("META-INF/container.xml");
  EXPECT_EQ(buildFrom(noContainer, map), Status::ReadFailed);
}

// Review F1 (builder half): a 16-bit depth wrapped at 65536 open elements, so an element deep inside
// <metadata> looked like a new root and the package was rejected (or miscounted).
TEST(BookFusionSpineMap, DeepNestingDoesNotWrapTheDepth) {
  std::string deep;
  deep.reserve(65540 * 7);
  for (int i = 0; i < 65540; ++i) deep += "<x>";
  for (int i = 0; i < 65540; ++i) deep += "</x>";
  const Epub epub = bookWithOpf(
      "<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\"><metadata>" + deep +
      "</metadata><manifest><item id=\"c1\" href=\"c1.xhtml\"/></manifest><spine><itemref idref=\"c1\"/>"
      "</spine></package>");
  SpineCfiMap map;
  ASSERT_EQ(buildFrom(epub, map), Status::Ok);
  EXPECT_EQ(map.packageStep(), 6u);
  EXPECT_EQ(map.itemrefCount(), 1);
  EXPECT_EQ(map.crossInkSpineCount(), 1);
}

TEST(BookFusionSpineMap, SplitBooksAreUnsupported) {
  Epub epub = bfpos_test::fixtureBook();
  epub.sourceSpineMap = true;
  SpineCfiMap map;
  EXPECT_EQ(buildFrom(epub, map), Status::Unsupported);
  epub.sourceSpineMap = false;
  epub.sourceSpineMapRequired = true;
  EXPECT_EQ(buildFrom(epub, map), Status::Unsupported);
}

TEST(BookFusionSpineMap, EditionFingerprintFollowsTheIdrefs) {
  SpineCfiMap a;
  SpineCfiMap b;
  SpineCfiMap c;
  ASSERT_EQ(buildFrom(bfpos_test::simpleBook({"<html><body/></html>", "<html><body/></html>"}), a), Status::Ok);
  ASSERT_EQ(buildFrom(bfpos_test::simpleBook({"<html><body/></html>", "<html><body/></html>"}), b), Status::Ok);
  ASSERT_EQ(buildFrom(bfpos_test::simpleBook({"<html><body/></html>"}), c), Status::Ok);
  EXPECT_EQ(a.editionFingerprint(), b.editionFingerprint());
  EXPECT_NE(a.editionFingerprint(), c.editionFingerprint());
  EXPECT_NE(a.editionHash(), c.editionHash());
}

TEST(BookFusionSpineMap, SerializesToASmallBlobAndBack) {
  const Epub epub = bookWithOpf(
      "<package><metadata/><manifest><item id=\"c1\" href=\"c1.xhtml\"/><item id=\"c2\" href=\"c2.xhtml\"/>"
      "</manifest><spine id=\"s\"><itemref idref=\"c1\"/><itemref idref=\"gone\"/><itemref idref=\"c2\" id=\"r\"/>"
      "</spine></package>");
  SpineCfiMap map;
  ASSERT_EQ(buildFrom(epub, map), Status::Ok);
  const size_t size = map.serializedSize();
  EXPECT_EQ(size, 22u + 3u * 14u + 4u);
  std::vector<uint8_t> blob(size);
  ASSERT_EQ(map.serialize(blob.data(), blob.size()), size);
  EXPECT_EQ(map.serialize(blob.data(), size - 1), 0u);

  SpineCfiMap copy;
  ASSERT_EQ(copy.deserialize(blob.data(), blob.size()), Status::Ok);
  EXPECT_EQ(copy.packageStep(), map.packageStep());
  EXPECT_EQ(copy.spineIdHash(), map.spineIdHash());
  EXPECT_EQ(copy.editionFingerprint(), map.editionFingerprint());
  EXPECT_EQ(copy.crossInkSpineCount(), map.crossInkSpineCount());
  ASSERT_EQ(copy.itemrefCount(), map.itemrefCount());
  for (uint16_t i = 0; i < map.itemrefCount(); ++i) {
    EXPECT_EQ(copy.item(i).itemStep, map.item(i).itemStep);
    EXPECT_EQ(copy.item(i).idrefHash, map.item(i).idrefHash);
    EXPECT_EQ(copy.item(i).idHash, map.item(i).idHash);
    EXPECT_EQ(copy.item(i).crossInkSpine, map.item(i).crossInkSpine);
  }

  auto corrupt = blob;
  corrupt[24] ^= 1;
  EXPECT_EQ(copy.deserialize(corrupt.data(), corrupt.size()), Status::ParseError);
  EXPECT_FALSE(copy.valid());
  EXPECT_EQ(copy.deserialize(blob.data(), blob.size() - 1), Status::ParseError);
  corrupt = blob;
  corrupt[4] = 2;  // version
  EXPECT_EQ(copy.deserialize(corrupt.data(), corrupt.size()), Status::ParseError);
  EXPECT_EQ(copy.deserialize(nullptr, 0), Status::ParseError);
}

TEST(BookFusionSpineMap, AgreesWithTheSpineOfEveryRepositoryTestEpub) {
  size_t books = 0;
  for (const auto& path : bfpos_test::repoTestEpubs()) {
    SCOPED_TRACE(path);
    auto epub = std::make_unique<Epub>();
    std::string error;
    ASSERT_TRUE(bfpos_test::loadEpubFile(path, *epub, &error)) << error;
    SpineCfiMap map;
    ASSERT_EQ(buildFrom(*epub, map), Status::Ok);
    EXPECT_EQ(map.crossInkSpineCount(), epub->getSpineItemsCount());
    EXPECT_GE(map.itemrefCount(), map.crossInkSpineCount());
    EpubChapterSource source(*epub);
    EXPECT_EQ(checkSpineCfiMap(source, map), Status::Ok);
    ++books;
  }
  EXPECT_GE(books, 10u);
}

}  // namespace
