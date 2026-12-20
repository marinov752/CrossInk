// Offset vectors A-E of DESIGN-highlights.md 3.7. A, B and D are ported from crosspoint-sync
// (test/bookfusion-highlights.test.ts): the same bodies and expected offsets.
// crosspoint-sync: MIT License, Copyright (c) 2026 Justin Mitchell.

#include <gtest/gtest.h>

#include <cstring>

#include "BfhlMapper.h"
#include "BfhlTestSupport.h"

using namespace bookfusion;
using namespace bookfusion::hl;
using bfhltest::StringSource;
using bfhltest::xhtml;

namespace {

const char* kVectorA = "<h1>Title</h1><p>Pre\xF0\x9F\x98\x80<em>bold</em> tail&amp;end</p>";
const char* kVectorB = "<style>p{}</style><p>abc</p><script>x</script><p>def</p>";
// Cyrillic, style and script inside <body>, a decomposed Ё (Е + U+0308 as a character reference).
const char* kVectorC =
    "<style>.x{}</style><p>Привет, <em>мир</em>!</p><script>var a=1;</script><p>Е&#x308;жик в тумане</p>";

void needle(Query& q, const char* quote) {
  const Digest d = digestText(quote, strlen(quote));
  q.quoteHash = d.hash;
  q.headHash = d.head;
  q.quoteCps = d.cps16();
  q.search = true;
}

struct Fixture {
  explicit Fixture(const std::string& body) : source({xhtml(body)}) { EXPECT_TRUE(mapper.begin()); }
  Query& fw(uint32_t from, uint32_t to, const char* quote = nullptr) {
    Query* q = mapper.add();
    q->kind = QueryKind::FwToU16;
    q->from = from;
    q->to = to;
    if (quote) needle(*q, quote);
    return *q;
  }
  Query& u16(uint32_t from, uint32_t to, const char* quote = nullptr) {
    Query* q = mapper.add();
    q->kind = QueryKind::U16ToFw;
    q->from = from;
    q->to = to;
    if (quote) needle(*q, quote);
    return *q;
  }
  Status run() { return mapper.run(source, 0); }
  StringSource source;
  Mapper mapper;
};

}  // namespace

TEST(BfhlMapper, VectorA_EmojiAndEntity) {
  Fixture f(kVectorA);
  Query& create = f.fw(9, 18, "bold tail");
  Query& remote = f.u16(10, 19, "bold  tail");  // a double space still verifies
  ASSERT_EQ(f.run(), Status::Ok);
  ASSERT_TRUE(create.valid());
  EXPECT_EQ(create.range.u16Start, 10u);
  EXPECT_EQ(create.range.u16End, 19u);
  EXPECT_EQ(std::string(create.prefix, create.prefixLen), "TitlePre\xF0\x9F\x98\x80");
  EXPECT_EQ(std::string(create.suffix, create.suffixLen), "&end");
  EXPECT_TRUE(create.verified());
  ASSERT_TRUE(remote.verified());
  EXPECT_EQ(remote.range.fwStart, 9u);
  EXPECT_EQ(remote.range.fwEnd, 18u);
  EXPECT_EQ(f.mapper.u16Total(), 23u);
  EXPECT_EQ(f.mapper.fwTotal(), 22u);
}

TEST(BfhlMapper, VectorB_StyleAndScriptInBody) {
  Fixture f(kVectorB);
  Query& abc = f.fw(0, 3);
  Query& def = f.fw(3, 6);
  Query& back = f.u16(7, 10, "def");
  Query& snapped = f.u16(1, 6, "abc");  // starts inside p{}: snaps forward to 3
  ASSERT_EQ(f.run(), Status::Ok);
  EXPECT_EQ(abc.range.u16Start, 3u);
  EXPECT_EQ(abc.range.u16End, 6u);
  EXPECT_EQ(def.range.u16Start, 7u);
  EXPECT_EQ(def.range.u16End, 10u);
  ASSERT_TRUE(back.verified());
  EXPECT_EQ(back.range.fwStart, 3u);
  EXPECT_EQ(back.range.fwEnd, 6u);
  ASSERT_TRUE(snapped.verified());
  EXPECT_EQ(snapped.range.fwStart, 0u);
  EXPECT_EQ(snapped.range.fwEnd, 3u);
  EXPECT_EQ(std::string(def.prefix, def.prefixLen), "abc");  // hidden text is never context
}

TEST(BfhlMapper, VectorC_CyrillicDecomposedAndHiddenText) {
  Fixture f(kVectorC);
  Query& mir = f.u16(12, 15, "мир");
  Query& across = f.u16(15, 28, "!Ёжи");      // covers the script: visible text "!Ёжи"
  Query& fromScript = f.u16(18, 30, "Ёжик");  // starts inside the script, ends after a space
  Query& create = f.fw(8, 11, "мир");
  ASSERT_EQ(f.run(), Status::Ok);
  ASSERT_TRUE(mir.verified());
  EXPECT_EQ(mir.range.fwStart, 8u);
  EXPECT_EQ(mir.range.fwEnd, 11u);
  ASSERT_TRUE(across.verified());
  EXPECT_EQ(across.range.fwStart, 11u);
  EXPECT_EQ(across.range.fwEnd, 16u);
  ASSERT_TRUE(fromScript.verified());
  EXPECT_EQ(fromScript.range.fwStart, 12u);
  EXPECT_EQ(fromScript.range.fwEnd, 18u);
  ASSERT_TRUE(create.verified());
  EXPECT_EQ(create.range.u16Start, 12u);
  EXPECT_EQ(create.range.u16End, 15u);
  EXPECT_EQ(std::string(create.prefix, create.prefixLen), "Привет, ");
  // Suffix: visible text only, the decomposed Ё as in the source, 15 units in all.
  EXPECT_EQ(std::string(create.suffix, create.suffixLen), "!Е\xCC\x88жик в тумане");
  EXPECT_EQ(create.suffixUnits, 15u);
  EXPECT_EQ(f.mapper.u16Total(), 38u);
}

TEST(BfhlMapper, VectorD_ContextIsCutOnWholeCodepoints) {
  const std::string x40(40, 'x');
  Fixture f("<p>\xF0\x9F\x98\x80" + x40 + "MID" + x40 + "\xF0\x9F\x98\x80</p>");
  Query& mid = f.fw(41, 44, "MID");
  ASSERT_EQ(f.run(), Status::Ok);
  EXPECT_EQ(std::string(mid.prefix, mid.prefixLen), std::string(32, 'x'));
  EXPECT_EQ(std::string(mid.suffix, mid.suffixLen), std::string(32, 'x'));

  Fixture edge("<p>\xF0\x9F\x98\x80" + std::string(31, 'x') + "MID</p>");
  Query& q = edge.fw(32, 35, "MID");
  ASSERT_EQ(edge.run(), Status::Ok);
  EXPECT_EQ(std::string(q.prefix, q.prefixLen), std::string(31, 'x'));  // the emoji would make 33 units
}

TEST(BfhlMapper, VectorE_InvalidOffsetsRelocateByQuote) {
  Fixture f(kVectorA);
  Query& split = f.u16(9, 19, "bold tail");  // starts between the surrogates of the emoji
  Query& past = f.u16(10, 99, "bold tail");  // past the end of the chapter
  ASSERT_EQ(f.run(), Status::Ok);
  EXPECT_FALSE(split.valid());
  EXPECT_FALSE(past.valid());
  Placement p;
  ASSERT_TRUE(split.searchPlacement(p));
  EXPECT_EQ(p.fwStart, 9u);
  EXPECT_EQ(p.fwEnd, 18u);
  EXPECT_EQ(p.u16Start, 10u);
  EXPECT_EQ(p.u16End, 19u);
  ASSERT_TRUE(past.searchPlacement(p));
  EXPECT_EQ(p.fwStart, 9u);
}

TEST(BfhlMapper, RepeatedQuoteIsAmbiguousUnlessContextDecides) {
  Fixture f("<p>one cat here</p><p>two cat there</p>");
  Query& plain = f.u16(100, 103, "cat");
  Query& withContext = f.u16(100, 103, "cat");
  const ContextDigest pre = prefixDigest("two", 3);
  withContext.prefixHash = pre.hash;
  withContext.prefixCps = pre.cps;
  ASSERT_EQ(f.run(), Status::Ok);
  EXPECT_EQ(plain.matches, 2u);
  Placement p;
  EXPECT_FALSE(plain.searchPlacement(p));
  ASSERT_TRUE(withContext.searchPlacement(p));
  EXPECT_GT(p.fwStart, 12u);  // the second occurrence
}

TEST(BfhlMapper, LongQuoteFoundPastTheHeadWindow) {
  std::string body = "<p>";
  std::string quote;
  for (int i = 0; i < 30; ++i) quote += "word" + std::to_string(i) + " ";
  body += "intro " + quote + " outro</p>";
  Fixture f(body);
  Query* q = f.mapper.add();
  q->kind = QueryKind::SearchOnly;
  needle(*q, quote.c_str());
  ASSERT_EQ(f.run(), Status::Ok);
  EXPECT_EQ(q->matches, 1u);
  Placement p;
  ASSERT_TRUE(q->searchPlacement(p));
  EXPECT_EQ(p.fwStart, 6u);
}

TEST(BfhlMapper, StopsEarlyWhenEveryRangeIsResolved) {
  std::string body = "<p>start</p>";
  for (int i = 0; i < 200; ++i) body += "<p>filler paragraph text</p>";
  Fixture f(body);
  Query& q = f.fw(0, 5);
  ASSERT_EQ(f.run(), Status::Ok);
  EXPECT_TRUE(q.valid());
  EXPECT_FALSE(f.mapper.totalsKnown());
}
