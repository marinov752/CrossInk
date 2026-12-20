#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "BfhlList.h"
#include "BfhlText.h"

using namespace bookfusion::hl;

namespace {

void collect(void* context, const RemoteRec& rec) { static_cast<std::vector<RemoteRec>*>(context)->push_back(rec); }

std::string element(uint32_t id, const std::string& extra = "", uint64_t book = 11) {
  return "{\"id\":" + std::to_string(id) + ",\"book_id\":" + std::to_string(book) +
         ",\"chapter_index\":1,\"start_offset\":10,\"end_offset\":19,\"quote_text\":\"bold tail\","
         "\"quote_prefix\":\"TitlePre\",\"quote_suffix\":\"&end\",\"color\":\"#ffff33\","
         "\"added_at\":\"2024-01-02T03:04:05Z\",\"updated_at\":\"2024-01-02T03:04:06Z\",\"tags\":[\"a\",\"]\"],"
         "\"privacy\":\"private\",\"share_url\":\"https://example.invalid/x?a=[1]\"" +
         extra + "}";
}

ListStats parse(const std::string& json, std::vector<RemoteRec>& out, size_t cap = ListParser::kDefaultElementCap) {
  ListParser parser;
  EXPECT_TRUE(parser.begin(cap));
  MemorySource source(json.data(), json.size());
  return parser.parse(source, 11, &collect, &out);
}

}  // namespace

TEST(BfhlList, ParsesACompleteList) {
  std::vector<RemoteRec> recs;
  const std::string json = " [ " + element(1) + " , " + element(2, ",\"note\":\"заметка\"") + "]\n";
  const ListStats stats = parse(json, recs);
  EXPECT_TRUE(stats.complete());
  ASSERT_EQ(recs.size(), 2u);
  EXPECT_EQ(recs[0].id, 1u);
  EXPECT_TRUE(recs[0].has(kRemoteHasOffsets));
  EXPECT_EQ(recs[0].chapter, 1u);
  EXPECT_EQ(recs[0].start, 10u);
  EXPECT_EQ(recs[0].end, 19u);
  EXPECT_EQ(recs[0].quoteHash, digestText("bold tail").hash);
  EXPECT_EQ(recs[0].noteHash, 0u);  // note omitted when empty
  EXPECT_EQ(recs[0].colour, 0xFFFF33u);
  EXPECT_EQ(recs[1].noteHash, noteHash("заметка"));
  EXPECT_EQ(recs[0].fileOffset, 3u);

  ListParser parser;
  ASSERT_TRUE(parser.begin());
  MemorySource source(json.data(), json.size());
  RemoteTexts texts;
  ASSERT_TRUE(parser.readTexts(source, recs[1].fileOffset, texts));
  EXPECT_EQ(texts.quote, "bold tail");
  EXPECT_EQ(texts.note, "заметка");
  uint32_t added = 0;
  parseIsoUtc("2024-01-02T03:04:05Z", 20, added);
  EXPECT_EQ(texts.addedAt, added);
}

TEST(BfhlList, EmptyListIsComplete) {
  std::vector<RemoteRec> recs;
  EXPECT_TRUE(parse("[]", recs).complete());
  EXPECT_TRUE(recs.empty());
}

TEST(BfhlList, CutOffOrBrokenListsAreNotComplete) {
  std::vector<RemoteRec> recs;
  EXPECT_FALSE(parse("[" + element(1) + "," + element(2), recs).complete());  // no ']'
  recs.clear();
  EXPECT_FALSE(parse("{\"error\":\"x\"}", recs).complete());
  recs.clear();
  const ListStats other = parse("[" + element(1) + "," + element(2, "", 99) + "]", recs);  // another book
  EXPECT_FALSE(other.complete());
  EXPECT_EQ(other.bad, 1u);
  EXPECT_EQ(recs.size(), 1u);
  recs.clear();
  EXPECT_FALSE(parse("[" + element(1) + ",42]", recs).complete());
  recs.clear();
  EXPECT_FALSE(parse("[{\"id\":-1,\"book_id\":11}]", recs).complete());
}

// B-M7: an element larger than the element buffer is kept by what identifies it and shows an edit; the
// highlights around it are read as before and the list is complete.
TEST(BfhlList, OversizedElementKeepsItsEssentialsAndTheListStaysComplete) {
  std::vector<RemoteRec> recs;
  const std::string big = element(2, ",\"note\":\"" + std::string(3000, 'n') + "\"");
  const ListStats stats = parse("[" + element(1) + "," + big + " , " + element(3) + "]", recs, 1024);
  EXPECT_TRUE(stats.closed);
  EXPECT_EQ(stats.oversize, 0u);
  EXPECT_EQ(stats.large, 1u);
  EXPECT_EQ(stats.kept, 3u);
  EXPECT_TRUE(stats.complete());
  EXPECT_TRUE(listComplete(stats, 3));
  ASSERT_EQ(recs.size(), 3u);
  EXPECT_EQ(recs[0].id, 1u);
  EXPECT_FALSE(recs[0].has(kRemoteOversize));
  const RemoteRec& r = recs[1];
  EXPECT_EQ(r.id, 2u);
  EXPECT_TRUE(r.has(kRemoteOversize));
  EXPECT_TRUE(r.has(kRemoteHasChapter));
  EXPECT_TRUE(r.has(kRemoteHasOffsets));
  EXPECT_EQ(r.chapter, 1u);
  EXPECT_EQ(r.start, 10u);
  EXPECT_EQ(r.end, 19u);
  EXPECT_EQ(r.colour, 0xFFFF33u);
  EXPECT_EQ(r.noteHash, noteHash(std::string(3000, 'n')));
  EXPECT_FALSE(r.has(kRemoteNoteLong));
  EXPECT_EQ(r.quoteCps, 0u);  // no quote: never placed by its text, never imported
  uint32_t added = 0, updated = 0;
  ASSERT_TRUE(parseIsoUtc("2024-01-02T03:04:05Z", 20, added));
  ASSERT_TRUE(parseIsoUtc("2024-01-02T03:04:06Z", 20, updated));
  EXPECT_EQ(r.addedAt, added);
  EXPECT_EQ(r.updatedAt, updated);
  EXPECT_EQ(recs[2].id, 3u);
  EXPECT_EQ(recs[2].quoteHash, recs[0].quoteHash);  // the element after it is read whole
}

// B-M7: the stream read gives the fields the whole-element parse gives (escapes, surrogate pairs, raw UTF-8,
// a note cut at the limit on a character boundary, null and absent fields, nested values, any member order).
TEST(BfhlList, OversizedElementReadsTheSameFieldsAsTheWholeParse) {
  const std::string filler(1500, 'q');
  const std::vector<std::string> extras = {
      ",\"note\":\"line\\none \\\"two\\\" \\u00e9\\u0416 \\ud83d\\ude00 tab\\t back\\\\slash \\/ end\"",
      ",\"note\":\"заметка 📚 with raw bytes\"",
      ",\"note\":\"" + std::string(4094, 'a') + "жжж\"",  // > 4096 bytes, the limit falls inside a character
      ",\"note\":\"" + std::string(5000, 'b') + "\"",
      ",\"note\":null",
      ",\"note\":\"\"",
      "",
      ",\"start_x\":1.5,\"note\":\"pdf\"",
      ",\"start_x\":null,\"note\":\"not pdf\"",
      ",\"extra\":{\"a\":[1,2,{\"b\":\"}]\"}],\"c\":\"\\\"\"},\"note\":\"after nested\"",
  };
  for (const std::string& extra : extras) {
    const std::string json = "[" + element(7, ",\"pad\":\"" + filler + "\"" + extra) + "]";
    std::vector<RemoteRec> whole, large;
    const ListStats a = parse(json, whole);       // fits the default buffer
    const ListStats b = parse(json, large, 512);  // does not fit
    ASSERT_EQ(whole.size(), 1u) << extra.substr(0, 40);
    ASSERT_EQ(large.size(), 1u) << extra.substr(0, 40);
    EXPECT_TRUE(a.complete());
    EXPECT_TRUE(b.complete());
    EXPECT_EQ(b.large, 1u);
    EXPECT_EQ(a.pdf, b.pdf);
    const RemoteRec& w = whole[0];
    const RemoteRec& l = large[0];
    EXPECT_EQ(l.id, w.id);
    EXPECT_EQ(l.chapter, w.chapter);
    EXPECT_EQ(l.start, w.start);
    EXPECT_EQ(l.end, w.end);
    EXPECT_EQ(l.noteHash, w.noteHash) << extra.substr(0, 40);
    EXPECT_EQ(l.colour, w.colour);
    EXPECT_EQ(l.updatedAt, w.updatedAt);
    EXPECT_EQ(l.addedAt, w.addedAt);
    EXPECT_EQ(l.fileOffset, w.fileOffset);
    EXPECT_EQ(l.flags, static_cast<uint8_t>(w.flags | kRemoteOversize)) << extra.substr(0, 40);
  }
}

// B-M7: an oversize element that is not a highlight of this book is bad (the list is not complete), one cut
// off by the end of the reply leaves the list open, and its texts cannot be read back.
TEST(BfhlList, OversizedElementThatCannotBeTrustedIsNotKept) {
  const std::string pad = ",\"note\":\"" + std::string(3000, 'n') + "\"";
  std::vector<RemoteRec> recs;
  ListStats stats = parse("[" + element(1) + "," + element(2, pad, /*book=*/12) + "," + element(3) + "]", recs, 1024);
  EXPECT_EQ(stats.bad, 1u);
  EXPECT_FALSE(stats.complete());
  EXPECT_EQ(recs.size(), 2u);

  recs.clear();
  std::string noId = element(2, pad);
  noId.replace(noId.find("\"id\":2"), 6, "\"id\":\"2\"");  // not a number
  stats = parse("[" + noId + "]", recs, 1024);
  EXPECT_EQ(stats.bad, 1u);
  EXPECT_FALSE(stats.complete());

  recs.clear();
  const std::string cut = "[" + element(1) + "," + element(2, pad).substr(0, 2000);
  stats = parse(cut, recs, 1024);
  EXPECT_FALSE(stats.closed);
  EXPECT_FALSE(stats.complete());
  EXPECT_EQ(recs.size(), 1u);

  recs.clear();
  const std::string json = "[" + element(2, pad) + "]";
  ListParser parser;
  ASSERT_TRUE(parser.begin(1024));
  MemorySource source(json.data(), json.size());
  stats = parser.parse(source, 11, &collect, &recs);
  ASSERT_EQ(recs.size(), 1u);
  RemoteTexts texts;
  EXPECT_FALSE(parser.readTexts(source, recs[0].fileOffset, texts));
}

// B-M7: the sliced parse (the reader) handles a large element in the middle of a slice the same way.
TEST(BfhlList, SlicedParseKeepsALargeElement) {
  std::string json = "[";
  for (uint32_t i = 1; i <= 9; ++i) {
    json += (i > 1 ? "," : "") + element(i, i == 5 ? ",\"note\":\"" + std::string(3000, 'n') + "\"" : "");
  }
  json += "]";
  std::vector<RemoteRec> recs;
  ListParser parser;
  ASSERT_TRUE(parser.begin(1024));
  MemorySource source(json.data(), json.size());
  ASSERT_TRUE(parser.start(source, 11));
  while (parser.step(&collect, &recs, 2)) {
  }
  EXPECT_TRUE(parser.stats().complete());
  EXPECT_EQ(parser.stats().large, 1u);
  ASSERT_EQ(recs.size(), 9u);
  for (uint32_t i = 0; i < 9; ++i) EXPECT_EQ(recs[i].id, i + 1);
  EXPECT_TRUE(recs[4].has(kRemoteOversize));
}

TEST(BfhlList, TruncatesAtTheCap) {
  std::vector<RemoteRec> recs;
  std::string json = "[";
  for (int i = 1; i <= 5; ++i) json += (i > 1 ? "," : "") + element(static_cast<uint32_t>(i));
  json += "]";
  ListParser parser;
  ASSERT_TRUE(parser.begin());
  MemorySource source(json.data(), json.size());
  const ListStats stats = parser.parse(source, 11, &collect, &recs, 3);
  EXPECT_TRUE(stats.truncated);
  EXPECT_FALSE(stats.complete());
  EXPECT_EQ(recs.size(), 3u);
}

TEST(BfhlList, PdfAndMissingFields) {
  std::vector<RemoteRec> recs;
  const std::string json =
      "[{\"id\":5,\"book_id\":11,\"start_x\":0.5,\"quote_text\":\"p\"},"
      "{\"id\":6,\"book_id\":11,\"chapter_index\":2,\"quote_text\":\"q\",\"color\":null,\"note\":null}]";
  const ListStats stats = parse(json, recs);
  EXPECT_TRUE(stats.complete());
  ASSERT_EQ(recs.size(), 2u);
  EXPECT_TRUE(recs[0].has(kRemotePdf));
  EXPECT_FALSE(recs[1].has(kRemoteHasOffsets));
  EXPECT_TRUE(recs[1].has(kRemoteHasChapter));
  EXPECT_EQ(recs[1].colour, kColourNone);
  EXPECT_EQ(recs[1].noteHash, 0u);
}

TEST(BfhlList, CreatedId) {
  const std::string body = "{\"id\":4242,\"book_id\":11,\"quote_text\":\"x\"}";
  ListParser idle;
  EXPECT_EQ(idle.parseCreatedId(body.data(), body.size()), 0u);  // nothing allocated yet
  ListParser parser;
  ASSERT_TRUE(parser.begin());
  EXPECT_EQ(parser.parseCreatedId(body.data(), body.size()), 4242u);
  EXPECT_EQ(parser.parseCreatedId("{}", 2), 0u);
  EXPECT_EQ(parser.parseCreatedId("not json", 8), 0u);
}

TEST(BfhlList, AddedAtIsKeptPerRecord) {  // M2 adoption matches on it
  std::vector<RemoteRec> recs;
  ASSERT_TRUE(parse("[" + element(1) + "]", recs).complete());
  ASSERT_EQ(recs.size(), 1u);
  uint32_t added = 0;
  ASSERT_TRUE(parseIsoUtc("2024-01-02T03:04:05Z", 20, added));
  EXPECT_EQ(recs[0].addedAt, added);
}

TEST(BfhlList, SlicedParseMatchesTheOneShotParse) {  // CONC-5
  std::string json = "[";
  for (int i = 1; i <= 7; ++i) json += (i > 1 ? "," : "") + element(static_cast<uint32_t>(i));
  json += "]";
  std::vector<RemoteRec> whole;
  const ListStats one = parse(json, whole);
  ASSERT_TRUE(one.complete());

  ListParser parser;
  ASSERT_TRUE(parser.begin());
  MemorySource source(json.data(), json.size());
  ASSERT_TRUE(parser.start(source, 11));
  std::vector<RemoteRec> sliced;
  int slices = 0;
  while (parser.step(&collect, &sliced, 2)) ++slices;
  EXPECT_GE(slices, 3);
  EXPECT_TRUE(parser.stats().complete());
  ASSERT_EQ(sliced.size(), whole.size());
  for (size_t i = 0; i < whole.size(); ++i) {
    EXPECT_EQ(sliced[i].id, whole[i].id);
    EXPECT_EQ(sliced[i].fileOffset, whole[i].fileOffset);
    EXPECT_EQ(sliced[i].quoteHash, whole[i].quoteHash);
  }
}

TEST(BfhlList, ManyElementsReuseOneArena) {  // CONC-4: the arena is reset per element, it does not grow
  std::string json = "[";
  for (int i = 1; i <= 400; ++i) {
    json += (i > 1 ? "," : "") + element(static_cast<uint32_t>(i), ",\"note\":\"" + std::string(900, 'n') + "\"");
  }
  json += "]";
  std::vector<RemoteRec> recs;
  const ListStats stats = parse(json, recs);
  EXPECT_TRUE(stats.complete());
  EXPECT_EQ(recs.size(), 400u);
}

TEST(BfhlList, AStoppedParseIsNotComplete) {  // CONC-7
  std::string json = "[";
  for (int i = 1; i <= 5; ++i) json += (i > 1 ? "," : "") + element(static_cast<uint32_t>(i));
  json += "]";
  struct Stopper {
    std::vector<RemoteRec>* recs;
    static bool afterTwo(void* context) { return static_cast<Stopper*>(context)->recs->size() >= 2; }
  };
  std::vector<RemoteRec> recs;
  Stopper stopper{&recs};
  ListParser parser;
  ASSERT_TRUE(parser.begin());
  MemorySource source(json.data(), json.size());
  const ListStats stats = parser.parse(source, 11, &collect, &recs, kMaxRemote, &Stopper::afterTwo, &stopper);
  EXPECT_TRUE(stats.stopped);
  EXPECT_FALSE(stats.complete());
  EXPECT_EQ(recs.size(), 2u);
}

TEST(BfhlList, TruncationEndsTheParse) {  // CONC-5: nothing past the cap is read
  std::string json = "[";
  for (int i = 1; i <= 5; ++i) json += (i > 1 ? "," : "") + element(static_cast<uint32_t>(i));
  json += "]";
  std::vector<RemoteRec> recs;
  ListParser parser;
  ASSERT_TRUE(parser.begin());
  MemorySource source(json.data(), json.size());
  const ListStats stats = parser.parse(source, 11, &collect, &recs, 2);
  EXPECT_TRUE(stats.truncated);
  EXPECT_EQ(stats.elements, 3u);  // the one past the cap, then stop
  EXPECT_EQ(recs.size(), 2u);
}

// A-M4: the count header is one plain number or it is unknown.
TEST(BfhlList, TotalCountHeaderIsParsedStrictly) {
  const auto count = [](const std::string& text) { return parseTotalCount(text.data(), text.size()); };
  EXPECT_EQ(count("0"), 0);
  EXPECT_EQ(count("17"), 17);
  EXPECT_EQ(count(" 2000 "), 2000);
  EXPECT_EQ(count("999999999"), 999999999);
  for (const char* bad : {"", " ", "-1", "+3", "3.0", "3 items", "12abc", "abc", "0x10", "3, 3", "3,4", "1e3",
                          "1234567890", "99999999999999999999"}) {
    EXPECT_EQ(count(bad), -1) << bad;
  }
  EXPECT_EQ(parseTotalCount(nullptr, 0), -1);
}

// A-M4: a list is complete only with a count that names exactly the highlights read.
TEST(BfhlList, ACompleteListNeedsItsExactCount) {
  std::vector<RemoteRec> recs;
  const ListStats two = parse("[" + element(1) + "," + element(2) + "]", recs);
  ASSERT_TRUE(two.complete());
  EXPECT_TRUE(listComplete(two, 2));
  EXPECT_FALSE(listComplete(two, -1));  // no header, two headers, not a number
  EXPECT_FALSE(listComplete(two, 1));   // more read than BookFusion counted: not the list it described
  EXPECT_FALSE(listComplete(two, 3));
  recs.clear();
  const ListStats empty = parse("[]", recs);
  EXPECT_TRUE(listComplete(empty, 0));
  EXPECT_FALSE(listComplete(empty, -1));  // an empty reply without a count is not "no highlights"
  EXPECT_FALSE(listComplete(empty, 4));
  recs.clear();
  const ListStats cut = parse("[" + element(1) + "," + element(2), recs);
  EXPECT_FALSE(listComplete(cut, 2));
}

// "List too large" is told apart from a lost connection by the reply's own length; BookFusion has no second
// page, so a list over a limit is reported, never fetched in parts.
TEST(BfhlList, AReplyOverTheByteLimitIsTooLarge) {
  const size_t limit = 6 * 1024 * 1024;
  const auto tooLarge = [limit](const char* header) {
    return replyTooLarge(header, header ? std::char_traits<char>::length(header) : 0, limit);
  };
  EXPECT_TRUE(tooLarge("6291457"));
  EXPECT_TRUE(tooLarge("90000000"));
  EXPECT_FALSE(tooLarge("6291456"));
  EXPECT_FALSE(tooLarge("120"));
  EXPECT_FALSE(tooLarge(nullptr));  // chunked, absent or sent twice: not known
  EXPECT_FALSE(tooLarge(""));
  EXPECT_FALSE(tooLarge("lots"));
}

// More highlights than the cap: the list is cut there, is not complete whatever the count header says, and
// says why (ListStats::truncated is the "list too large" outcome of the log).
TEST(BfhlList, AListOverTheHighlightCapIsTruncatedNotComplete) {
  std::string json = "[";
  for (uint32_t i = 1; i <= 6; ++i) json += (i > 1 ? "," : "") + element(i);
  json += "]";
  std::vector<RemoteRec> recs;
  ListParser parser;
  ASSERT_TRUE(parser.begin());
  MemorySource source(json.data(), json.size());
  const ListStats stats = parser.parse(source, 11, &collect, &recs, 5);
  EXPECT_TRUE(stats.truncated);
  EXPECT_EQ(stats.kept, 5u);
  EXPECT_FALSE(listComplete(stats, 5));
  EXPECT_FALSE(listComplete(stats, 6));
}
