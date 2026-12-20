#include <gtest/gtest.h>

#include <cstring>

#include "BfhlMap.h"
#include "BfhlText.h"

using namespace bookfusion::hl;

namespace {
uint64_t h(const char* s) { return digestText(s, strlen(s)).hash; }
}  // namespace

TEST(BfhlText, NormalizationDropsWhitespaceAndMapsQuotes) {
  EXPECT_EQ(h("bold  tail"), h("bold tail"));
  EXPECT_EQ(h("bold tail"), h("boldtail"));
  EXPECT_EQ(h("a\xC2\xA0"
              "b"),
            h("ab"));  // NBSP
  EXPECT_EQ(h("hy\xC2\xAD"
              "phen"),
            h("hyphen"));                 // soft hyphen
  EXPECT_EQ(h("\xEF\xBB\xBFx"), h("x"));  // BOM
  EXPECT_EQ(h("\xE2\x80\x9Cquoted\xE2\x80\x9D"), h("\"quoted\""));
  EXPECT_EQ(h("it\xE2\x80\x99s"), h("it's"));
  EXPECT_NE(h("abc"), h("abd"));
}

TEST(BfhlText, ComposesLatinAndCyrillic) {
  EXPECT_EQ(h("e\xCC\x81"), h("\xC3\xA9"));               // e + U+0301 == é
  EXPECT_EQ(h("\xD0\x95\xCC\x88жик"), h("\xD0\x81жик"));  // Е + U+0308 == Ё
  EXPECT_EQ(h("\xD0\xB5\xCC\x88"), h("\xD1\x91"));        // е + U+0308 == ё
  EXPECT_EQ(h("\xD0\x98\xCC\x86"), h("\xD0\x99"));        // И + U+0306 == Й
  EXPECT_EQ(h("\xD1\x96\xCC\x88"), h("\xD1\x97"));        // і + U+0308 == ї
  EXPECT_EQ(h("\xD1\x83\xCC\x86"), h("\xD1\x9E"));        // у + U+0306 == ў
  const Digest d = digestText("Ёжик в тумане", strlen("Ёжик в тумане"));
  EXPECT_EQ(d.cps, 11u);  // spaces dropped
}

TEST(BfhlText, HeadAndContextDigests) {
  std::string longText(100, 'x');
  const Digest d = digestText(longText);
  EXPECT_EQ(d.cps, 100u);
  EXPECT_EQ(d.head, digestText(std::string(kHeadCps, 'x')).hash);
  const ContextDigest p = prefixDigest(longText.data(), longText.size());
  EXPECT_EQ(p.cps, kContextCps);
  EXPECT_EQ(p.hash, digestText(std::string(kContextCps, 'x')).hash);
  const ContextDigest s = suffixDigest("a b", 3);
  EXPECT_EQ(s.cps, 2u);
  EXPECT_EQ(s.hash, h("ab"));
}

TEST(BfhlText, IsoTimestamps) {
  uint32_t t = 0;
  ASSERT_TRUE(parseIsoUtc("2024-03-01T12:34:56Z", 20, t));
  char out[21];
  formatIsoUtc(t, out);
  EXPECT_STREQ(out, "2024-03-01T12:34:56Z");
  EXPECT_TRUE(parseIsoUtc("2024-03-01T12:34:56.123+00:00", 29, t));
  formatIsoUtc(t, out);
  EXPECT_STREQ(out, "2024-03-01T12:34:56Z");
  EXPECT_FALSE(parseIsoUtc("2024-03-01T12:34:56+02:00", 25, t));
  EXPECT_FALSE(parseIsoUtc("yesterday", 9, t));
  formatIsoUtc(0x7FFFFFFF, out);
  EXPECT_STREQ(out, "2038-01-19T03:14:07Z");
}

TEST(BfhlText, Colours) {
  EXPECT_EQ(parseColour("#ffff33", 7), 0xFFFF33u);
  EXPECT_EQ(parseColour("#FF8800", 7), 0xFF8800u);
  EXPECT_EQ(parseColour("", 0), kColourNone);
  EXPECT_EQ(parseColour("yellow", 6) & 0xFF000000u, kColourCustom);
  char out[8];
  ASSERT_TRUE(formatColour(0x00AA66, out));
  EXPECT_STREQ(out, "#00aa66");
  EXPECT_FALSE(formatColour(kColourNone, out));
}

TEST(BfhlText, ImportKeysNeedTheExactShape) {  // m3
  char scope[17];
  EXPECT_EQ(importIdFromKey("0123456789abcdefbf42", 20, scope), 42u);
  EXPECT_STREQ(scope, "0123456789abcdef");
  EXPECT_EQ(importIdFromKey("0123456789abcdefbf4294967295", 28), 4294967295u);
  EXPECT_EQ(importIdFromKey("0123456789abcdefbf4294967296", 28), 0u);   // > uint32
  EXPECT_EQ(importIdFromKey("0123456789abcdefbf12345678901", 29), 0u);  // 11 digits
  EXPECT_EQ(importIdFromKey("0123456789abcdefbf", 18), 0u);
  EXPECT_EQ(importIdFromKey("0123456789abcdefbf4x", 20), 0u);
  EXPECT_EQ(importIdFromKey("0123456789ABCDEFbf42", 20), 0u);  // clippingSyncIdentity is lowercase hex
  EXPECT_EQ(importIdFromKey("0123456789abcdefkr42", 20), 0u);
  EXPECT_EQ(importIdFromKey("0123456789abcdefbf0", 19), 0u);
  EXPECT_EQ(importKey("0123456789abcdef", 7), "0123456789abcdefbf7");
}

TEST(BfhlText, NoteHashAndFingerprint) {
  EXPECT_EQ(noteHash("", 0), 0u);
  EXPECT_NE(noteHash("a", 1), 0u);
  EXPECT_NE(noteHash("a", 1), kUnknown);
  EXPECT_NE(localFingerprint(1, 2, "x", 1), 0u);
  EXPECT_NE(localFingerprint(1, 2, "x", 1), localFingerprint(1, 3, "x", 1));
  EXPECT_NE(localFingerprint(1, 2, "x", 1), localFingerprint(2, 2, "x", 1));
}

TEST(BfhlMap, RoundTrip) {
  Map map;
  map.header.accountId = 77;
  map.header.bookId = 1234567890123ULL;
  map.header.listGen = 5;
  map.header.generation = 9;
  MapEntry a;
  a.localFp = 0x1122334455667788ULL;
  a.remoteId = 42;
  a.state = PairState::Paired;
  a.baseNote = 7;
  a.localColour = 0xFFFF33;
  map.entries.push_back(a);
  map.setNote(map.entries.back(), "заметка");
  MapEntry b;
  b.localFp = 3;
  b.state = PairState::Creating;
  b.chapter = 4;
  b.bfStart = 10;
  b.bfEnd = 20;
  map.entries.push_back(b);
  EntryText& t = map.textOf(map.entries.back());
  t.quote = "quote";
  t.prefix = "pre";
  t.suffix = "suf";
  t.title = "Chapter";
  std::string bytes;
  ASSERT_TRUE(map.encode(bytes));
  Map back;
  ASSERT_TRUE(back.decode(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
  EXPECT_EQ(back.header.accountId, 77);
  EXPECT_EQ(back.header.bookId, 1234567890123ULL);
  EXPECT_EQ(back.header.generation, 9u);
  ASSERT_EQ(back.entries.size(), 2u);
  EXPECT_EQ(back.entries[0].remoteId, 42u);
  EXPECT_EQ(back.noteOf(back.entries[0]), "заметка");
  EXPECT_EQ(back.textPtr(back.entries[1])->quote, "quote");
  EXPECT_EQ(back.textPtr(back.entries[1])->title, "Chapter");
  // Truncated or corrupt bytes are rejected as a whole.
  EXPECT_FALSE(back.decode(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size() - 1));
  EXPECT_TRUE(back.entries.empty());
}

TEST(BfhlMap, Evidence) {
  uint8_t raw[16];
  encodeEvidence(Evidence{0xABCDEFULL, 1700000000}, raw);
  Evidence e;
  ASSERT_TRUE(decodeEvidence(raw, e));
  EXPECT_EQ(e.fp, 0xABCDEFULL);
  raw[3] ^= 1;
  EXPECT_FALSE(decodeEvidence(raw, e));
  const uint8_t consumed[16] = {};  // S10: consumed records are zeroed in place
  EXPECT_FALSE(decodeEvidence(consumed, e));
}

TEST(BfhlMap, PushFailuresAndEditionFlagsRoundTrip) {  // CONC-10, S3
  Map map;
  map.header.bookId = 9;
  map.header.flags = kMapFlagEditionChecked;
  map.header.pushFailures = 3;
  std::string bytes;
  ASSERT_TRUE(map.encode(bytes));
  Map back;
  ASSERT_TRUE(back.decode(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
  EXPECT_EQ(back.header.pushFailures, 3u);
  EXPECT_EQ(back.header.flags, kMapFlagEditionChecked);
}

TEST(BfhlText, LayoutMarkersAreStripped) {  // OFF-3
  std::string out;
  EXPECT_TRUE(stripLayoutMarkers("\xE2\x80\xA2 First\n\xE2\x80\xA2 Second", out));
  EXPECT_EQ(out, "First\nSecond");
  EXPECT_TRUE(stripLayoutMarkers("1. One\n12. Twelve\nplain", out));
  EXPECT_EQ(out, "One\nTwelve\nplain");
  EXPECT_TRUE(stripLayoutMarkers("Tab Row 2, Cell 3: value", out));
  EXPECT_EQ(out, "value");
  EXPECT_FALSE(stripLayoutMarkers("No markers. 3.5 stays", out));
  EXPECT_TRUE(out.empty());
  EXPECT_FALSE(stripLayoutMarkers("1.5 is a number", out));  // a marker needs a blank after the dot
  LocalRec plain;
  describeLocalText(plain, "quick brown");
  EXPECT_EQ(plain.quoteHash, h("quick brown"));
  EXPECT_EQ(plain.altCps, 0u);
  LocalRec listed;
  describeLocalText(listed, "1. quick brown");
  EXPECT_EQ(listed.quoteHash, h("1. quick brown"));
  EXPECT_EQ(listed.altHash, h("quick brown"));
  EXPECT_NE(listed.altCps, 0u);
}
