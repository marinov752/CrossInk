// Source-offset parity between bookfusion::ChapterWalker and the real ChapterHtmlSlimParser.
//
// For every word the layout parser emits, its SourceRange.start must be a codepoint the walker counts at
// exactly that source offset (in <body>, source-counted, not ASCII whitespace), every codepoint of the
// word must be source-counted, and encode(start) -> CFI -> decode must give start back.

#include <Epub/Page.h>
#include <Epub/converters/ImageDimsProbe.h>
#include <GfxRenderer.h>
#include <UniqueCodepointSet.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#define class struct
#define private public
#include "Epub/parsers/ChapterHtmlSlimParser.h"
#undef private
#undef class

#include <BookFusionChapterWalker.h>
#include <Epub.h>
#include <HalStorage.h>
#include <MemoryBudget.h>

#include "ZipArchive.h"

using bookfusion::CfiError;
using bookfusion::ChapterWalker;
using bookfusion::ParsedCfi;
using bookfusion::Status;

namespace {

struct ParserResult {
  bool ok = false;
  bool malformed = false;  // malformedMarkupTruncated: laid out up to the first XML error
  std::vector<TextBlock::SourceRange> words;
  size_t emptyWords = 0;
  uint32_t finalSourceOffset = 0;
  uint32_t finalVisibleOffset = 0;
};

ParserResult runParser(const std::string& xhtml) {
  const std::string path = "parity.xhtml";
  Storage.files.clear();
  Storage.files[path] = xhtml;
  GfxRenderer::loanActive = false;
  MemoryBudget::imageAllowed = true;
  Epub epub;
  GfxRenderer renderer;
  renderer.textAdvancePerChar = 4;
  CssParser css{"/tmp"};
  ParserResult result;
  const std::function<void(std::unique_ptr<Page>, uint16_t, uint16_t, uint32_t, uint32_t)> collect =
      [&](std::unique_ptr<Page> page, uint16_t, uint16_t, uint32_t, uint32_t) {
        for (const auto& element : page->elements) {
          if (element->getTag() != TAG_PageLine) continue;
          const auto& block = static_cast<const PageLine&>(*element).getBlock();
          for (uint16_t i = 0; i < block->wordCount(); ++i) {
            // Empty ranges are synthetic words (ordered-list markers such as "1."): no source text.
            const auto range = block->wordSourceRange(i);
            if (range.valid()) {
              result.words.push_back(range);
            } else if (range.known()) {
              ++result.emptyWords;
            }
          }
        }
      };
  auto parser = std::make_unique<ChapterHtmlSlimParser>(epub, path, renderer, 0, 1.0f, false, false, 0, 480, 800, false,
                                                        false, false, 0, collect, true, "", "", 0,
                                                        std::vector<std::string>{}, nullptr, &css);
  result.ok = parser->parseAndBuildPages();
  result.malformed = parser->malformedMarkupTruncated;
  // The shared GfxRenderer stub's wrappedText() returns no lines, so the malformed-markup warning page (and with
  // it finishParse) fails here; on device it succeeds. Every page before the warning page has been delivered.
  if (result.malformed) result.ok = true;
  result.finalSourceOffset = parser->sourceTextOffset;
  result.finalVisibleOffset = parser->visibleTextOffset;
  return result;
}

struct WalkerCodepoint {
  uint32_t cp;
  bool inBody;
  bool counted;
  bool layout;
};

struct WalkerScan {
  Status status = Status::Ok;
  std::map<uint32_t, WalkerCodepoint> bySource;  // in-body source-counted codepoints by srcCp
  uint32_t bodySourceTotal = 0;
  bool truncated = false;  // malformed markup ended the chapter (as it ends the layout parser's)
};

void observe(void* context, const ChapterWalker::CodepointInfo& info) {
  // Source offsets restart at <body>, so body codepoints overwrite earlier ones with the same offset.
  auto* scan = static_cast<WalkerScan*>(context);
  if (info.sourceCounted) {
    scan->bySource[info.before.srcCp] = {info.cp, info.inBody, info.sourceCounted, info.layoutCounted};
  }
}

WalkerScan runWalker(const std::string& xhtml) {
  WalkerScan scan;
  auto walker = std::make_unique<ChapterWalker>();
  walker->beginScan();
  walker->setObserver(observe, &scan);
  walker->feed(xhtml.data(), xhtml.size());
  scan.status = walker->finish();
  scan.bodySourceTotal = walker->totals().srcCp;
  scan.truncated = walker->truncated();
  return scan;
}

bool isAsciiSpace(const uint32_t cp) { return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r'; }

// encode(sourceOffset) -> CFI text -> decode; returns the decoded resolved source offset or UINT32_MAX.
uint32_t roundTrip(const std::string& xhtml, const uint32_t sourceOffset, std::string* cfiOut) {
  auto walker = std::make_unique<ChapterWalker>();
  ChapterWalker::EncodeTarget target;
  target.sourceOffset = sourceOffset;
  walker->beginEncode(target);
  walker->feed(xhtml.data(), xhtml.size());
  if (walker->finish() != Status::Ok) return UINT32_MAX;
  const auto& hit = walker->encodeHit();
  if (hit.sourceOffset != sourceOffset) return UINT32_MAX - 1;
  char cfi[bookfusion::kMaxCfiLen + 1];
  if (bookfusion::formatPointCfi(cfi, sizeof(cfi), 6, 2, hit.point.out()) == 0) return UINT32_MAX;
  if (cfiOut) *cfiOut = cfi;
  auto parsed = std::make_unique<ParsedCfi>();
  if (bookfusion::parseCfi(cfi, *parsed) != CfiError::None) return UINT32_MAX;
  walker->beginDecode(bookfusion::cfiStartPoint(*parsed), true);
  walker->feed(xhtml.data(), xhtml.size());
  if (walker->finish() != Status::Ok) return UINT32_MAX;
  return walker->decodeResult().resolved.srcCp;
}

struct ParityCount {
  size_t words = 0;
  size_t outsideBody = 0;  // words the layout parser takes from text outside the CFI <body>
  bool truncated = false;
};

ParityCount expectParity(const std::string& label, const std::string& xhtml) {
  SCOPED_TRACE(label);
  const ParserResult parser = runParser(xhtml);
  const WalkerScan walker = runWalker(xhtml);
  EXPECT_EQ(walker.status, Status::Ok);
  ParityCount count;
  count.truncated = walker.truncated;
  if (!parser.ok) {
    ADD_FAILURE() << "layout parser failed";
    return count;
  }
  // Both stop at the same XML error (malformedMarkupTruncated), with the same count.
  EXPECT_EQ(walker.truncated, parser.malformed);
  if (walker.truncated) {
    EXPECT_EQ(parser.finalSourceOffset, walker.bodySourceTotal);
  }
  if (std::getenv("BFPOS_PARITY_DUMP")) {
    for (const auto& word : parser.words) {
      std::string text;
      for (uint32_t k = word.start; k < word.end && walker.bySource.count(k); ++k) {
        const uint32_t cp = walker.bySource.at(k).cp;
        text += cp < 0x80 ? static_cast<char>(cp) : '?';
      }
      std::printf("  [%u,%u) '%s'\n", word.start, word.end, text.c_str());
    }
  }
  for (const auto& word : parser.words) {
    const auto first = walker.bySource.find(word.start);
    if (first == walker.bySource.end()) {
      ADD_FAILURE() << "word start " << word.start << " is not a counted codepoint for the walker";
      continue;
    }
    if (!first->second.inBody) {
      ++count.outsideBody;
      continue;
    }
    ++count.words;
    EXPECT_FALSE(isAsciiSpace(first->second.cp)) << "word start " << word.start << " is whitespace";
    for (uint32_t k = word.start; k < word.end; ++k) {
      EXPECT_TRUE(walker.bySource.count(k)) << "word [" << word.start << "," << word.end << ") codepoint " << k;
    }
    EXPECT_LE(word.end, walker.bodySourceTotal);
    std::string cfi;
    const uint32_t back = roundTrip(xhtml, word.start, &cfi);
    if (first->second.layout) {
      EXPECT_EQ(back, word.start) << "round trip through " << cfi;
    }
  }
  return count;
}

const std::vector<std::pair<std::string, std::string>>& syntheticChapters() {
  static const std::vector<std::pair<std::string, std::string>> chapters = {
      {"plain", "<html><head><title>Title</title></head><body><p>Hello brave new world.</p></body></html>"},
      {"xhtml ns + whitespace",
       "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<html xmlns=\"http://www.w3.org/1999/xhtml\">\n  <head>\n"
       "    <title>T</title>\n    <style>p { margin: 0 }</style>\n  </head>\n  <body>\n    <h1>Chapter  One</h1>\n"
       "    <p>  First   paragraph\n with\tbreaks.  </p>\n  </body>\n</html>\n"},
      {"comments cdata pis",
       "<html><body><p>ab<!--split-->cd<![CDATA[ef]]><?pi split?>gh<em>x</em>ij and more</p></body></html>"},
      {"entities with external DTD",
       "<?xml version=\"1.0\"?>\n<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.1//EN\" "
       "\"http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd\">\n<html><body><p>a&nbsp;b &mdash; c&hellip; "
       "&unknownthing; d &amp; e &#x1F600; f &lt;g&gt;</p></body></html>"},
      {"script and style in body",
       "<html><body><p>ab<script>var x = 1;</script>cd <style>p{}</style>ef</p><p>gh</p></body></html>"},
      {"hidden and display none",
       "<html><body><p>be<span hidden=\"\">xxxxx</span>fore after</p><p style=\"display: none\">ghost</p>"
       "<div hidden=\"hidden\"><p>gone</p></div><p>visible text</p></body></html>"},
      {"ruby",
       "<html><body><p>The <ruby>漢<rp>(</rp><rt>kan</rt><rp>)</rp>字<rt>ji</rt></ruby> word</p></body></html>"},
      {"nested tables",
       "<html><body><table><tr><td>cell one</td><td>two<table><tr><td>inner cell</td></tr></table></td></tr>"
       "</table><p>after table</p></body></html>"},
      {"emoji and astral", "<html><body><p>Pre😀 bold 𝒜𝒷𝒸 tail&amp;end 中文字符 עברית</p></body></html>"},
      {"nested same-name",
       "<html><body><div><div>a b</div><div><div>c</div>d</div></div><p>e <em>f <em>g</em> h</em> i</p></body></html>"},
      {"prefixed html elements",
       "<html xmlns:h=\"http://www.w3.org/1999/xhtml\"><h:head><h:title>T</h:title></h:head><h:body><h:p>x y</h:p>"
       "</h:body></html>"},
      {"svg title in body",
       "<html><body><p>before</p><svg><title>Figure</title><text>label</text></svg><p>after</p></body></html>"},
      {"byte order mark and soft hyphen",
       "<html><body><p>be\xEF\xBB\xBF"
       "fore hy\xC2\xAD"
       "phen\xC2\xAD"
       "ated</p></body></html>"},
      {"page break markers",
       "<html xmlns:epub=\"http://www.idpf.org/2007/ops\"><body><p>one</p><span epub:type=\"pagebreak\" "
       "title=\"12\">12</span><span role=\"doc-pagebreak\">13</span><p>two</p></body></html>"},
      // Malformed markup (review F3): the layout parser keeps what it laid out before the first XML error and
      // appends a warning page; the walker ends the chapter at the same error.
      {"mismatched end tag",
       "<html><body><p>Hello brave world</p><p>bad <b>tag</i> after</p><p>never shown</p></body></html>"},
      {"undeclared entity without DTD", "<html><body><p>first para</p><p>second a&nbsp;b</p></body></html>"},
      // Whitespace (only) around <head> and <body>: counted, then reset at <body>. Non-whitespace text outside
      // <body> is laid out by CrossInk but has no CFI; see open issues.
      {"text around body", "<html>\n <head><title>x</title></head>\n <body><p>inside</p></body>\n </html>"},
  };
  return chapters;
}

TEST(BookFusionParity, SyntheticChapters) {
  size_t words = 0;
  for (const auto& [label, xhtml] : syntheticChapters()) {
    const ParityCount count = expectParity(label, xhtml);
    words += count.words;
    // Only the namespace-prefixed document has (literal-name) layout text outside its CFI <body>: "T" in
    // <h:title>, which ChapterHtmlSlimParser lays out because it compares names literally.
    EXPECT_EQ(count.outsideBody, label == "prefixed html elements" ? 1u : 0u) << label;
    EXPECT_EQ(count.truncated, label == "mismatched end tag" || label == "undeclared entity without DTD") << label;
  }
  EXPECT_GT(words, 60u);
}

TEST(BookFusionParity, RepositoryTestEpubs) {
  const std::string dir = std::string(BFPOS_REPO_ROOT) + "/test/epubs/";
  const char* books[] = {"test_block_font_sizes.epub",
                         "test_br_section_break.epub",
                         "test_display_none.epub",
                         "test_emoji_ranges.epub",
                         "test_force_paragraph_indents.epub",
                         "test_kerning_ligature.epub",
                         "test_reader_rendering_matrix.epub",
                         "test_supsub.epub",
                         "test_synthetic_unicode_glyphs.epub",
                         "test_tables.epub",
                         "test_upstream_rendering_3891.epub",
                         "test_mixed_images.epub"};
  size_t chapters = 0;
  size_t words = 0;
  for (const char* book : books) {
    bfpos_test::ZipArchive zip;
    std::string error;
    ASSERT_TRUE(zip.open(dir + book, &error)) << error;
    for (const auto& name : zip.names()) {
      const bool html = name.size() > 6 && (name.ends_with(".xhtml") || name.ends_with(".html"));
      if (!html) continue;
      std::string xhtml;
      ASSERT_TRUE(zip.read(name, xhtml, &error)) << error;
      ++chapters;
      const ParityCount count = expectParity(std::string(book) + ":" + name, xhtml);
      words += count.words;
      EXPECT_EQ(count.outsideBody, 0u) << book << ":" << name;
    }
  }
  EXPECT_GT(chapters, 40u);
  EXPECT_GT(words, 2000u);
  std::printf("[parity] %zu chapters, %zu words checked\n", chapters, words);
}

// Source offset of the first codepoint of `text` in the walker's body text, or UINT32_MAX.
uint32_t walkerOffsetOf(const WalkerScan& walker, const char* text) {
  const size_t length = strlen(text);
  for (const auto& entry : walker.bySource) {
    if (!entry.second.inBody) continue;
    size_t matched = 0;
    while (matched < length) {
      const auto at = walker.bySource.find(entry.first + static_cast<uint32_t>(matched));
      if (at == walker.bySource.end() || at->second.cp != static_cast<unsigned char>(text[matched])) break;
      ++matched;
    }
    if (matched == length) return entry.first;
  }
  return UINT32_MAX;
}

// Review F2 (fixed in ChapterHtmlSlimParser for CROSSINK_BOOKFUSION builds): the layout parser injects
// "[Image: alt]" when an image does not decode (always, with these stubs), and a table cell's image alt text.
// That text is synthetic: it has no source range and does not advance sourceTextOffset, so the source range
// of every later word equals the walker's (and BookFusion's) source offset.
TEST(BookFusionParity, ImageAltTextDoesNotShiftSourceOffsets) {
  const std::string xhtml = "<html><body><p>before</p><img src=\"cat.png\" alt=\"Cat\"/><p>after</p></body></html>";
  const ParserResult parser = runParser(xhtml);
  ASSERT_TRUE(parser.ok);
  const WalkerScan walker = runWalker(xhtml);
  ASSERT_EQ(walker.status, Status::Ok);
  ASSERT_FALSE(parser.words.empty());
  const uint32_t walkerAfter = walkerOffsetOf(walker, "after");
  ASSERT_EQ(walkerAfter, 6u);  // "before" = 0..5
  EXPECT_EQ(parser.words.back().start, walkerAfter);
  EXPECT_EQ(parser.words.back().end, walkerAfter + 5);
  EXPECT_EQ(parser.finalSourceOffset, walker.bodySourceTotal);
  // Review UP-1: the visible-text coordinate (upstream saved positions,
  // progress) still counts the injected text, exactly as upstream does.
  EXPECT_EQ(parser.finalSourceOffset, 11u);
  EXPECT_EQ(parser.finalVisibleOffset, 11u + static_cast<uint32_t>(strlen("[Image: Cat]")));
  expectParity("image alt fallback", xhtml);
}

TEST(BookFusionParity, TableCellImageAltTextDoesNotShiftSourceOffsets) {
  const std::string xhtml =
      "<html><body><table><tr><td>one<img src=\"dog.png\" alt=\"Dog\"/></td><td>two</td></tr></table>"
      "<p>after</p></body></html>";
  const ParserResult parser = runParser(xhtml);
  ASSERT_TRUE(parser.ok);
  const WalkerScan walker = runWalker(xhtml);
  ASSERT_EQ(walker.status, Status::Ok);
  ASSERT_FALSE(parser.words.empty());
  const uint32_t walkerAfter = walkerOffsetOf(walker, "after");
  ASSERT_NE(walkerAfter, UINT32_MAX);
  EXPECT_EQ(parser.words.back().start, walkerAfter);
  EXPECT_EQ(parser.words.back().end, walkerAfter + 5);
  // Review UP-1: visible text still counts the injected alt text.
  EXPECT_EQ(parser.finalVisibleOffset - parser.finalSourceOffset, static_cast<uint32_t>(strlen("Dog")));
  expectParity("table cell image alt", xhtml);
}

}  // namespace
