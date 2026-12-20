#include <BookFusionCfi.h>
#include <BookFusionChapterWalker.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

using namespace bookfusion;

namespace {

std::string doc(const std::string& body, const std::string& head = "<head><title>T</title></head>") {
  return "<html xmlns=\"http://www.w3.org/1999/xhtml\">" + head + "<body>" + body + "</body></html>";
}

void feedChunked(ChapterWalker& walker, const std::string& xhtml, const size_t chunk) {
  for (size_t at = 0; at < xhtml.size(); at += chunk) {
    const size_t n = std::min(chunk, xhtml.size() - at);
    if (walker.feed(xhtml.data() + at, n) != n) break;  // early stop
  }
}

struct Encoded {
  Status status = Status::Ok;
  std::string cfi;
  ChapterWalker::EncodeHit hit;
  uint32_t utf16Total = 0;
  bool truncated = false;
};

Encoded encodeAt(const std::string& xhtml, const uint32_t sourceOffset, const size_t chunk = 4096,
                 const bool chapterStart = false) {
  auto walker = std::make_unique<ChapterWalker>();
  ChapterWalker::EncodeTarget target;
  target.sourceOffset = sourceOffset;
  target.chapterStart = chapterStart;
  EXPECT_TRUE(walker->beginEncode(target));
  feedChunked(*walker, xhtml, chunk);
  Encoded out;
  out.status = walker->finish();
  if (out.status != Status::Ok) return out;
  out.hit = walker->encodeHit();
  out.utf16Total = walker->utf16Total();
  out.truncated = walker->truncated();
  char cfi[kMaxCfiLen + 1];
  EXPECT_GT(formatPointCfi(cfi, sizeof(cfi), 6, 2, out.hit.point.out()), 0u);
  out.cfi = cfi;
  return out;
}

struct Decoded {
  Status status = Status::Ok;
  ChapterWalker::DecodeResult result;
  uint32_t utf16Total = 0;
  bool done = false;
  bool truncated = false;
};

Decoded decodeAt(const std::string& xhtml, const std::string& cfi, const size_t chunk = 4096,
                 const bool stopAtHit = false) {
  auto parsed = std::make_unique<ParsedCfi>();
  Decoded out;
  if (parseCfi(cfi.c_str(), *parsed) != CfiError::None) {
    out.status = Status::BadCfi;
    return out;
  }
  auto walker = std::make_unique<ChapterWalker>();
  EXPECT_TRUE(walker->beginDecode(cfiStartPoint(*parsed), stopAtHit));
  feedChunked(*walker, xhtml, chunk);
  out.done = walker->done();
  out.status = walker->finish();
  out.result = walker->decodeResult();
  out.utf16Total = walker->utf16Total();
  out.truncated = walker->truncated();
  return out;
}

uint32_t decodedSource(const std::string& xhtml, const std::string& cfi) {
  const Decoded d = decodeAt(xhtml, cfi);
  EXPECT_EQ(d.status, Status::Ok) << cfi << " -> " << statusName(d.status);
  return d.result.resolved.srcCp;
}

std::string cfiAt(const std::string& xhtml, const uint32_t sourceOffset) {
  const Encoded e = encodeAt(xhtml, sourceOffset);
  EXPECT_EQ(e.status, Status::Ok) << sourceOffset << " -> " << statusName(e.status);
  return e.cfi;
}

struct ScanCodepoint {
  uint32_t cp;
  ChapterWalker::Counters before;
  bool inBody;
  bool counted;
  bool layout;
  bool operator==(const ScanCodepoint& o) const {
    return cp == o.cp && before.srcCp == o.before.srcCp && before.layoutCp == o.before.layoutCp &&
           before.utf16 == o.before.utf16 && before.paragraphIndex == o.before.paragraphIndex && inBody == o.inBody &&
           counted == o.counted && layout == o.layout;
  }
};

void collect(void* context, const ChapterWalker::CodepointInfo& info) {
  static_cast<std::vector<ScanCodepoint>*>(context)->push_back(
      {info.cp, info.before, info.inBody, info.sourceCounted, info.layoutCounted});
}

std::vector<ScanCodepoint> scan(const std::string& xhtml, const size_t chunk = 4096, Status* status = nullptr,
                                bool* truncated = nullptr) {
  std::vector<ScanCodepoint> out;
  auto walker = std::make_unique<ChapterWalker>();
  walker->beginScan();
  walker->setObserver(collect, &out);
  feedChunked(*walker, xhtml, chunk);
  const Status s = walker->finish();
  if (status) *status = s;
  if (truncated) *truncated = walker->truncated();
  return out;
}

// Body text the walker counts as source text, as ASCII (non-ASCII codepoints become '?').
std::string bodySource(const std::vector<ScanCodepoint>& cps) {
  std::string out;
  for (const auto& c : cps) {
    if (c.inBody && c.counted) out += c.cp < 0x80 ? static_cast<char>(c.cp) : '?';
  }
  return out;
}

// Source offsets of eligible codepoints (in body, counted, visible, not ASCII whitespace).
std::vector<uint32_t> eligibleOffsets(const std::string& xhtml) {
  std::vector<uint32_t> out;
  for (const auto& c : scan(xhtml)) {
    const bool space = c.cp == ' ' || c.cp == '\t' || c.cp == '\n' || c.cp == '\r';
    if (c.inBody && c.counted && c.layout && !space) out.push_back(c.before.srcCp);
  }
  return out;
}

TEST(BookFusionWalker, CommentsCdataAndPisDoNotSplitTextSlots) {
  const std::string xhtml = doc("<p>ab<!--x-->cd<![CDATA[ef]]><?pi x?>gh<em>x</em>ij</p>");
  EXPECT_EQ(cfiAt(xhtml, 7), "epubcfi(/6/2!/4/2/1:7)");
  EXPECT_EQ(cfiAt(xhtml, 8), "epubcfi(/6/2!/4/2/2/1:0)");
  EXPECT_EQ(cfiAt(xhtml, 9), "epubcfi(/6/2!/4/2/3:0)");
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/1:6)"), 6u);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/3:1)"), 10u);
}

TEST(BookFusionWalker, NestedSameNameElementsUseAbsoluteSiblingSteps) {
  const std::string xhtml = doc("<div><div>a</div><div><div>b</div>c</div></div><p>d</p>");
  EXPECT_EQ(cfiAt(xhtml, 0), "epubcfi(/6/2!/4/2/2/1:0)");
  EXPECT_EQ(cfiAt(xhtml, 1), "epubcfi(/6/2!/4/2/4/2/1:0)");
  EXPECT_EQ(cfiAt(xhtml, 2), "epubcfi(/6/2!/4/2/4/3:0)");
  EXPECT_EQ(cfiAt(xhtml, 3), "epubcfi(/6/2!/4/4/1:0)");
  for (uint32_t offset = 0; offset < 4; ++offset) EXPECT_EQ(decodedSource(xhtml, cfiAt(xhtml, offset)), offset);
}

TEST(BookFusionWalker, TextAfterAnInlineChildIsTheNextOddSlot) {
  const std::string xhtml = doc("<p>x<em>y</em>z<b>w</b></p>");
  EXPECT_EQ(cfiAt(xhtml, 2), "epubcfi(/6/2!/4/2/3:0)");
  EXPECT_EQ(cfiAt(xhtml, 3), "epubcfi(/6/2!/4/2/4/1:0)");
  // Empty last slot: the <p> itself (crosspoint-sync parity), i.e. its first text.
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/5:0)"), 0u);
}

TEST(BookFusionWalker, HtmlEntitiesFollowTheLayoutParser) {
  // With an external DTD subset, expat hands undeclared entities to the default handler (as on device).
  const std::string xhtml =
      "<?xml version=\"1.0\"?>\n<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.1//EN\" "
      "\"http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd\">\n" +
      doc("<p>a&nbsp;b&mdash;c&unknownent;d&amp;e&#x1F600;f</p>");
  const auto cps = scan(xhtml);
  std::vector<uint32_t> body;
  for (const auto& c : cps) {
    if (c.inBody) body.push_back(c.cp);
  }
  const std::vector<uint32_t> expected = {'a', 0xA0, 'b', 0x2014, 'c', '&', 'u', 'n', 'k', 'n',     'o',
                                          'w', 'n',  'e', 'n',    't', ';', 'd', '&', 'e', 0x1F600, 'f'};
  EXPECT_EQ(body, expected);
  // "&unknownent;" is kept literally (12 codepoints): 'd' is source offset 17, UTF-16 slot offset 17.
  EXPECT_EQ(cfiAt(xhtml, 17), "epubcfi(/6/2!/4/2/1:17)");
  // The emoji is one codepoint and two UTF-16 units.
  EXPECT_EQ(cfiAt(xhtml, 21), "epubcfi(/6/2!/4/2/1:22)");

  // Without a DTD an undeclared entity is a fatal XML error, for the walker as for the layout parser: both
  // end the chapter there (the layout parser shows "a" and its malformed-markup warning page).
  Status status = Status::ParseError;
  bool truncated = false;
  const auto cut = scan(doc("<p>a&nbsp;b</p>"), 4096, &status, &truncated);
  EXPECT_EQ(status, Status::Ok);
  EXPECT_TRUE(truncated);
  EXPECT_EQ(bodySource(cut), "a");
}

TEST(BookFusionWalker, WhitespaceSnapsForwardAndPastEndClampsToLastText) {
  const std::string xhtml = doc("<p>a</p>\n  <p>b c</p>\n");
  const Encoded snapped = encodeAt(xhtml, 1);  // the "\n" between the paragraphs
  ASSERT_EQ(snapped.status, Status::Ok);
  EXPECT_EQ(snapped.cfi, "epubcfi(/6/2!/4/4/1:0)");
  EXPECT_EQ(snapped.hit.sourceOffset, 4u);
  const Encoded inner = encodeAt(xhtml, 5);  // the space inside "b c"
  EXPECT_EQ(inner.cfi, "epubcfi(/6/2!/4/4/1:2)");
  const Encoded past = encodeAt(xhtml, 1000);
  ASSERT_EQ(past.status, Status::Ok);
  EXPECT_TRUE(past.hit.clamped);
  EXPECT_EQ(past.cfi, "epubcfi(/6/2!/4/4/1:2)");
  EXPECT_EQ(past.hit.sourceOffset, 6u);

  const Encoded start = encodeAt(xhtml, 0, 4096, true);
  EXPECT_EQ(start.cfi, "epubcfi(/6/2!/4/2/1:0)");
  const Encoded empty = encodeAt(doc("<div><img src=\"x.png\"/></div>\n"), 0, 4096, true);
  ASSERT_EQ(empty.status, Status::Ok);
  EXPECT_EQ(empty.cfi, "epubcfi(/6/2!/4)");
  const Encoded emptyPast = encodeAt(doc("<div/>"), 5);
  ASSERT_EQ(emptyPast.status, Status::Ok);
  EXPECT_EQ(emptyPast.cfi, "epubcfi(/6/2!/4)");
  EXPECT_TRUE(emptyPast.hit.clamped);
}

TEST(BookFusionWalker, SurrogatePairsCountTwoUtf16UnitsAndCannotBeSplit) {
  const std::string xhtml = doc("<p>x\xF0\x9F\x98\x80y</p>");
  EXPECT_EQ(cfiAt(xhtml, 1), "epubcfi(/6/2!/4/2/1:1)");
  EXPECT_EQ(cfiAt(xhtml, 2), "epubcfi(/6/2!/4/2/1:3)");
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/1:3)"), 2u);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/2/1:2)").status, Status::SurrogateSplit);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/2:2)").status, Status::SurrogateSplit);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2:3)"), 2u);
  const Encoded e = encodeAt(xhtml, 2);
  EXPECT_EQ(e.hit.utf16Before, 3u);
  EXPECT_EQ(e.utf16Total, 4u);
}

TEST(BookFusionWalker, EmptySlotsResolveToTheAdjacentElement) {
  // crosspoint-sync: "resolves an empty text slot to the adjacent element" / "rejects offsets past an empty slot".
  const std::string xhtml = doc("<div><p>a</p><p>b</p></div>");
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/1)"), 0u);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/3)"), 1u);
  const Decoded last = decodeAt(xhtml, "epubcfi(/6/2!/4/2/5:0)");
  ASSERT_EQ(last.status, Status::Ok);
  EXPECT_EQ(last.result.raw.srcCp, 0u);  // the <div> itself
  EXPECT_EQ(last.result.resolved.srcCp, 0u);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/2/1:1)").status, Status::OutOfRange);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/2/7)").status, Status::OutOfRange);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/2/6)").status, Status::NotFound);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/2/2/1:2)").status, Status::OutOfRange);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/2/1:1)"), 1u);  // end of "a" == start of "b"
}

TEST(BookFusionWalker, OffsetAfterAnEvenStepCountsTheElementsTextContent) {
  const std::string xhtml = doc("<p>ab<em>cd</em>ef</p><p>gh</p>");
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2:3)"), 3u);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2:0)"), 0u);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2:6)"), 6u);  // end of <p> -> next text
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/2:7)").status, Status::OutOfRange);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/2)"), 2u);  // element start
}

TEST(BookFusionWalker, HtmlLevelSlotsAreChapterStartAndEnd) {
  const std::string xhtml = doc("<p>one</p><p>two</p>");
  const Decoded end = decodeAt(xhtml, "epubcfi(/6/2!/5:0)");
  ASSERT_EQ(end.status, Status::Ok);
  EXPECT_TRUE(end.result.chapterEnd);
  EXPECT_EQ(end.result.resolved.srcCp, 5u);  // the last codepoint of the chapter
  const Decoded start = decodeAt(xhtml, "epubcfi(/6/2!/1:0)");
  ASSERT_EQ(start.status, Status::Ok);
  EXPECT_FALSE(start.result.chapterEnd);
  EXPECT_EQ(start.result.resolved.srcCp, 0u);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/99)").status, Status::OutOfRange);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/2)").status, Status::NotFound);  // <head>, not <body>
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/6)").status, Status::NotFound);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!)"), 0u);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4)"), 0u);
}

TEST(BookFusionWalker, IdAssertionsAreChecked) {
  const std::string xhtml = "<html><head/><body id=\"b\"><p id=\"x\">hi</p><p xml:id=\"y\">yo</p></body></html>";
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4[b]/2[x]/1:1)"), 1u);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/4[y]/1:0)"), 2u);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4[c]/2/1:0)").status, Status::AssertionMismatch);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/2[y]/1:0)").status, Status::AssertionMismatch);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/1[ignored]:1)"), 1u);
}

TEST(BookFusionWalker, PercentEncodedCyrillicIdDecodes) {
  const std::string xhtml =
      "<html><head/><body><section id=\"\xD0\xB3\xD0\xBB\xD0\xB0\xD0\xB2\xD0\xB0-1\"><p>text</p></section>"
      "</body></html>";
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2[%D0%B3%D0%BB%D0%B0%D0%B2%D0%B0-1]/2/1:2)"), 2u);
  EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/2[%D0%B3%D0%BB%D0%B0%D0%B2%D0%B0-2]/2/1:2)").status,
            Status::AssertionMismatch);
}

TEST(BookFusionWalker, ElementNamesAreLiteralForSourceOffsets) {
  // ChapterHtmlSlimParser compares names literally: "h:title" is not excluded, "h:body" does not reset.
  // The CFI body is still found by local name, like crosspoint-sync's child(html, 'body').
  const std::string xhtml =
      "<html xmlns:h=\"http://www.w3.org/1999/xhtml\"><h:head><h:title>T</h:title></h:head><h:body><h:p>xy</h:p>"
      "</h:body></html>";
  EXPECT_EQ(cfiAt(xhtml, 1), "epubcfi(/6/2!/4/2/1:0)");
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/1:1)"), 2u);
}

TEST(BookFusionWalker, ScriptStyleAndHeadAreNotSourceTextButAreUtf16Text) {
  const std::string xhtml =
      "<html>\n <head><title>Ti</title><style>p{}</style></head>\n <body><p>ab<script>xyz</script>cd</p></body></html>";
  EXPECT_EQ(cfiAt(xhtml, 2), "epubcfi(/6/2!/4/2/3:0)");
  const Encoded e = encodeAt(xhtml, 3);
  EXPECT_EQ(e.hit.utf16Before, 6u);  // a b x y z c (BookFusion counts script text)
  EXPECT_EQ(e.utf16Total, 7u);
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/2/2/1:1)"), 2u);  // inside <script>: next visible text
}

TEST(BookFusionWalker, HiddenTextIsSourceTextButDecodeSnapsPastIt) {
  const std::string xhtml =
      doc("<p id=\"p1\">a</p><p hidden=\"\">zz</p><p style=\"color:red; DISPLAY : none !important\">yy</p>"
          "<p id=\"p4\">b</p>");
  EXPECT_EQ(cfiAt(xhtml, 1), "epubcfi(/6/2!/4/4/1:0)");  // encode points at exactly the hidden codepoint
  const Decoded d = decodeAt(xhtml, "epubcfi(/6/2!/4/4/1:0)");
  ASSERT_EQ(d.status, Status::Ok);
  EXPECT_EQ(d.result.raw.srcCp, 1u);
  EXPECT_EQ(d.result.resolved.srcCp, 5u);
  EXPECT_EQ(d.result.resolved.layoutCp, 1u);
  EXPECT_EQ(d.result.resolved.paragraphIndex, 4u);
  EXPECT_STREQ(d.result.anchorId, "p4");
}

TEST(BookFusionWalker, RubyTextAndNestedTablesAreNotLayoutText) {
  const auto cps =
      scan(doc("<p><ruby>A<rt>kan</rt></ruby>B</p><table><tr><td>c<table><tr><td>d</td></tr></table>"
               "</td></tr></table>"));
  std::string layout;
  std::string source;
  for (const auto& c : cps) {
    if (!c.inBody) continue;
    if (c.layout) layout += static_cast<char>(c.cp);
    if (c.counted) source += static_cast<char>(c.cp);
  }
  EXPECT_EQ(layout, "ABc");
  EXPECT_EQ(source, "AkanBcd");
}

TEST(BookFusionWalker, DeepNestingIsCappedButTrackedPastTheCap) {
  std::string deep;
  for (int i = 0; i < 60; ++i) deep += "<div>";
  deep += "deep";
  for (int i = 0; i < 60; ++i) deep += "</div>";
  const std::string xhtml = doc(deep + "<p>shallow</p>");
  EXPECT_EQ(encodeAt(xhtml, 0).status, Status::TooDeep);
  EXPECT_EQ(cfiAt(xhtml, 4), "epubcfi(/6/2!/4/4/1:0)");
  EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/4/1:3)"), 7u);
  std::string longCfi = "epubcfi(/6/2!/4";
  for (int i = 0; i < 50; ++i) longCfi += "/2";
  EXPECT_EQ(decodeAt(xhtml, longCfi + ")").status, Status::TooDeep);
  std::string okCfi = "epubcfi(/6/2!/4";
  for (int i = 0; i < 40; ++i) okCfi += "/2";
  EXPECT_EQ(decodedSource(xhtml, okCfi + ")"), 0u);  // the 40th <div> starts before "deep"
}

TEST(BookFusionWalker, ChunkSizeDoesNotChangeAnything) {
  const std::string xhtml =
      "<?xml version=\"1.0\"?>\n<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.1//EN\" "
      "\"http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd\">\n" +
      doc("<h1 id=\"t\">Ti&nbsp;tle</h1>\n<p>Pre\xF0\x9F\x98\x80<em>bo<!--c-->ld</em> tail&amp;end "
          "\xD0\xBA\xD0\xB8\xD1\x80\xD0\xB8\xD0\xBB\xD0\xBB\xD0\xB8\xD1\x86\xD0\xB0 <![CDATA[cd<ata>]]></p>"
          "<p hidden=\"\">h</p><script>s()</script><div><p>x</p><p>y z</p></div>",
          "<head><title>T</title><style>p{}</style></head>");
  const auto reference = scan(xhtml, 4096);
  ASSERT_GT(reference.size(), 40u);
  std::vector<std::string> referenceCfis;
  const auto offsets = eligibleOffsets(xhtml);
  for (const uint32_t offset : offsets) referenceCfis.push_back(encodeAt(xhtml, offset, 4096).cfi);
  for (const size_t chunk : {size_t{1}, size_t{7}}) {
    SCOPED_TRACE(chunk);
    EXPECT_EQ(scan(xhtml, chunk), reference);
    for (size_t i = 0; i < offsets.size(); ++i) {
      const Encoded e = encodeAt(xhtml, offsets[i], chunk);
      EXPECT_EQ(e.cfi, referenceCfis[i]);
      const Decoded d = decodeAt(xhtml, e.cfi, chunk);
      EXPECT_EQ(d.status, Status::Ok);
      EXPECT_EQ(d.result.resolved.srcCp, offsets[i]);
    }
  }
}

TEST(BookFusionWalker, EveryEligibleCodepointRoundTrips) {
  const std::string xhtml =
      doc("<h1>Title</h1><p>Pre\xF0\x9F\x98\x80<em>bold</em> tail&amp;end</p><p>ab<!--split-->cd<![CDATA[ef]]>"
          "<?pi split?>gh<em>x</em>ij</p><div><p>a</p><p>b</p></div><p id=\"a]!/;b\" class=\"c\">hello</p>");
  const auto offsets = eligibleOffsets(xhtml);
  ASSERT_GT(offsets.size(), 30u);
  for (const uint32_t offset : offsets) {
    const std::string cfi = cfiAt(xhtml, offset);
    EXPECT_EQ(decodedSource(xhtml, cfi), offset) << cfi;
  }
}

TEST(BookFusionWalker, DecodeCanStopEarly) {
  std::string body = "<p>target</p>";
  for (int i = 0; i < 2000; ++i) body += "<p>filler text</p>";
  const std::string xhtml = doc(body);
  const Decoded early = decodeAt(xhtml, "epubcfi(/6/2!/4/2/1:2)", 64, true);
  ASSERT_EQ(early.status, Status::Ok);
  EXPECT_TRUE(early.done);
  EXPECT_EQ(early.result.resolved.srcCp, 2u);
  const Decoded full = decodeAt(xhtml, "epubcfi(/6/2!/4/2/1:2)", 64, false);
  ASSERT_EQ(full.status, Status::Ok);
  EXPECT_EQ(full.result.resolved.srcCp, 2u);
  EXPECT_EQ(full.utf16Total, 6u + 2000u * 11u);
}

TEST(BookFusionWalker, ErrorsAreReported) {
  Status status = Status::Ok;
  bool truncated = false;
  // A mismatched end tag inside the body truncates the chapter there (see MalformedMarkup... below).
  const auto unclosed = scan("<html><body><p>unclosed</body></html>", 4096, &status, &truncated);
  EXPECT_EQ(status, Status::Ok);
  EXPECT_TRUE(truncated);
  EXPECT_EQ(bodySource(unclosed), "unclosed");
  scan("<html><head/></html>", 4096, &status, &truncated);
  EXPECT_EQ(status, Status::ParseError);  // no <body>
  EXPECT_FALSE(truncated);
  EXPECT_EQ(decodeAt("<html><head/></html>", "epubcfi(/6/2!/4/1:0)").status, Status::NotFound);
  // A markup error before <body>: nothing of the chapter is known.
  const std::string brokenHead = "<html><head><title>x</titel></head><body><p>a</p></body></html>";
  scan(brokenHead, 4096, &status);
  EXPECT_EQ(status, Status::ParseError);
  EXPECT_EQ(encodeAt(brokenHead, 0).status, Status::ParseError);
  EXPECT_EQ(encodeAt(brokenHead, 0, 4096, true).status, Status::ParseError);
  EXPECT_EQ(decodeAt(brokenHead, "epubcfi(/6/2!/4/2/1:0)").status, Status::ParseError);
  // A document that ends inside the body is laid out up to its end, and so is it here.
  const Encoded cutShort = encodeAt("<html><body><p>a</p>", 0);
  ASSERT_EQ(cutShort.status, Status::Ok);
  EXPECT_TRUE(cutShort.truncated);
  EXPECT_EQ(cutShort.cfi, "epubcfi(/6/2!/2/2/1:0)");
}

// Review F3. ChapterHtmlSlimParser::parseStep keeps what it laid out before the first XML error and ends the
// chapter there (malformedMarkupTruncated + warning page). The walker must do the same instead of failing
// the whole chapter: positions before the error convert, positions after it cannot exist in CrossInk.
TEST(BookFusionWalker, MalformedMarkupTruncatesTheChapterLikeTheLayoutParser) {
  // Source offsets: "Hello world" 0-10, "bad " 11-14, "tag" 15-17; the error is "</i>".
  const std::string xhtml = doc("<p>Hello world</p><p>bad <b>tag</i> after</p><p>never</p>");
  for (const size_t chunk : {size_t{1}, size_t{7}, size_t{4096}}) {
    SCOPED_TRACE(chunk);
    Status status = Status::ParseError;
    bool truncated = false;
    EXPECT_EQ(bodySource(scan(xhtml, chunk, &status, &truncated)), "Hello worldbad tag");
    EXPECT_EQ(status, Status::Ok);
    EXPECT_TRUE(truncated);

    // Encode before the error: exact, with totals up to the error.
    const Encoded world = encodeAt(xhtml, 6, chunk);
    ASSERT_EQ(world.status, Status::Ok);
    EXPECT_EQ(world.cfi, "epubcfi(/6/2!/4/2/1:6)");
    EXPECT_FALSE(world.hit.clamped);
    EXPECT_TRUE(world.truncated);
    EXPECT_EQ(world.utf16Total, 18u);
    EXPECT_EQ(encodeAt(xhtml, 16, chunk).cfi, "epubcfi(/6/2!/4/4/2/1:1)");
    EXPECT_EQ(encodeAt(xhtml, 0, chunk, true).cfi, "epubcfi(/6/2!/4/2/1:0)");
    // Past the error: the last text before it.
    const Encoded past = encodeAt(xhtml, 40, chunk);
    ASSERT_EQ(past.status, Status::Ok);
    EXPECT_TRUE(past.hit.clamped);
    EXPECT_EQ(past.hit.sourceOffset, 17u);
    EXPECT_EQ(past.cfi, "epubcfi(/6/2!/4/4/2/1:2)");

    // Decode before the error: Ok, with and without the early stop.
    for (const bool stopAtHit : {false, true}) {
      const Decoded d = decodeAt(xhtml, "epubcfi(/6/2!/4/4/2/1:1)", chunk, stopAtHit);
      ASSERT_EQ(d.status, Status::Ok);
      EXPECT_EQ(d.result.resolved.srcCp, 16u);
      EXPECT_FALSE(d.result.resolvedBackward);
      EXPECT_EQ(d.truncated, !stopAtHit);  // the early stop never reaches the error
    }
    // The end of the text before the error: no visible text follows, so the last one before it.
    const Decoded end = decodeAt(xhtml, "epubcfi(/6/2!/4/4/2/1:3)", chunk);
    ASSERT_EQ(end.status, Status::Ok);
    EXPECT_EQ(end.result.raw.srcCp, 18u);
    EXPECT_EQ(end.result.resolved.srcCp, 17u);
    EXPECT_TRUE(end.result.resolvedBackward);
    // "/5:0" (after <body>) is the end of the truncated chapter.
    const Decoded chapterEnd = decodeAt(xhtml, "epubcfi(/6/2!/5:0)", chunk);
    ASSERT_EQ(chapterEnd.status, Status::Ok);
    EXPECT_TRUE(chapterEnd.result.chapterEnd);
    EXPECT_EQ(chapterEnd.result.raw.srcCp, 18u);
    EXPECT_EQ(chapterEnd.result.resolved.srcCp, 17u);

    // Points the error hides: ParseError (the reader must not move), not NotFound / OutOfRange.
    EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/6/1:0)", chunk).status, Status::ParseError);    // "never"
    EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/4/3:1)", chunk).status, Status::ParseError);    // " after"
    EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/4/2/1:9)", chunk).status, Status::ParseError);  // past "tag"
    EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/4/4:9)", chunk).status, Status::ParseError);
    EXPECT_EQ(decodeAt(xhtml, "epubcfi(/6/2!/7:0)", chunk).status, Status::ParseError);
  }
  // Errors after </body> are never read: the chapter is complete.
  const Encoded trailing = encodeAt("<html><body><p>ok</p></body><junk></html>", 1);
  ASSERT_EQ(trailing.status, Status::Ok);
  EXPECT_FALSE(trailing.truncated);
}

// Review F1. Element depths were 16-bit: at 65536 open elements they wrapped to 0, the TooDeep guard passed
// and snapshotPath wrote 65535 steps into a 48-step Point (heap out-of-bounds write from EPUB bytes); deeper
// subtrees aliased the frames of <html> and <body> and corrupted every later CFI.
TEST(BookFusionWalker, NestingPast65535LevelsNeitherWrapsNorCorruptsLaterPaths) {
  for (const int levels : {65534, 65540}) {  // 'x' at depth exactly 65536 / past it
    SCOPED_TRACE(levels);
    std::string body = "<p>a</p>";
    body.reserve(static_cast<size_t>(levels) * 7 + 32);
    for (int i = 0; i < levels; ++i) body += "<b>";
    body += "x";
    for (int i = 0; i < levels; ++i) body += "</b>";
    body += "<p>z</p>";
    const std::string xhtml = doc(body);
    EXPECT_EQ(encodeAt(xhtml, 1).status, Status::TooDeep);  // 'x' has no representable CFI
    EXPECT_EQ(cfiAt(xhtml, 2), "epubcfi(/6/2!/4/6/1:0)");   // body children: p, b, p
    const Encoded past = encodeAt(xhtml, 100);              // clamping skips the deep 'x'
    ASSERT_EQ(past.status, Status::Ok);
    EXPECT_EQ(past.cfi, "epubcfi(/6/2!/4/6/1:0)");
    EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/6/1:0)"), 2u);
    EXPECT_EQ(decodedSource(xhtml, "epubcfi(/6/2!/4/4/1:0)"), 1u);  // before the deep <b>s: resolves to x
  }
}

}  // namespace
