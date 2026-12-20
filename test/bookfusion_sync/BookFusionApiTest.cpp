#include <BookFusionApi.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace bookfusion::api;

namespace {

// Bodies shaped like the live API replies of 2026-12-17; titles, authors and
// ids are synthetic and personal fields are left out. Pagination headers
// (current-page, current-per-page, total-count) are transport metadata and
// never reach the parser.
constexpr char kPositionWithCfi[] = R"j({"chapter_index":17,"page_position_in_book":0.150298214,"percentage":11.2557,)j"
                                    R"j("cfi":"epubcfi(/6/36!/4/2/16/1:339)","updated_at":"2026-12-17T15:47:33Z"})j";
// Older record (book 10000004): no cfi at all.
constexpr char kPositionWithoutCfi[] =
    R"j({"chapter_index":2,"page_position_in_book":0.25018681297071954,"percentage":25.767460193707304,)j"
    R"j("updated_at":"2026-11-08T12:22:39Z"})j";
constexpr char kNotFoundBody[] = R"j({"code":"not_found","message":"Not found"})j";

std::string bookJson(const char* id, const char* title, const char* authors, const char* format,
                     const std::string& summary, const char* extra = "") {
  std::string json = "{\"id\":";
  json += id;
  json += ",\"number\":";
  json += id;
  json += R"j(,"updated_at":"2026-12-17T13:18:57Z","added_at":"2026-12-17T13:18:56Z","read_time":0,"title":)j";
  json += title;
  json += ",\"summary\":\"" + summary + "\"";
  json += R"j(,"language":"bg","type":"book","published_at":"2020-01-01T00:00:00Z","format":)j";
  json += format;
  json += R"j(,"cover":{"url":"https://example.invalid/c.jpg","width":600,"height":900},"authors":)j";
  json += authors;
  json += R"j(,"download_size":1400000,"original_file":{"content_type":"application/epub+zip","size":1400000})j";
  json += R"j(,"privacy":{"book":{"audience":"friends"},"highlights":{"audience":"friends"}})j";
  json += R"j(,"tags":["проба","примерен етикет"],"series":{"id":800001,"title":"Серия","index":"1.0"})j";
  json += R"j(,"permissions":{"update_metadata":true,"send_to_kindle":true,"export":true,"return":false})j";
  json += R"j(,"formats":[{"name":"EPUB","download_size":1400000,"content_type":"application/epub+zip"}])j";
  json += extra;
  json += "}";
  return json;
}

std::string summaryOf(size_t bytes) {
  std::string text = "<p>";
  while (text.size() + 4 < bytes) text += "Тест ";
  return text + "</p>";
}

// The search reply of the probe: two Cyrillic books, the second with an
// embedded reading_position; HTML summaries that must not be retained.
std::string probeSearchBody(size_t summaryBytes = 600) {
  const std::string summary = summaryOf(summaryBytes);
  return "[" + bookJson("10000002", R"j("Тест")j", R"j([{"name":"Иван Примерен"}])j", R"j("epub")j", summary) + "," +
         bookJson(
             "10000001", R"j("Проба")j", R"j([{"name":"Иван Примерен"}])j", R"j("epub")j", summary,
             R"j(,"reading_position":{"chapter_index":17,"page_position_in_book":0.150298214,)j"
             R"j("percentage":11.2557,"cfi":"epubcfi(/6/36!/4/2/16/1:339)","updated_at":"2026-12-17T15:47:33Z"})j") +
         "]";
}

ResultKind parsePosition(int status, const std::string& body, ReadingPosition& out) {
  return parseReadingPosition(status, body.data(), body.size(), out);
}

}  // namespace

// ---- classification ---------------------------------------------------------

TEST(BookFusionApi, ClassifiesStatuses) {
  struct Case {
    int status;
    ResultKind kind;
  };
  const Case cases[] = {
      {200, ResultKind::Ok},        {201, ResultKind::Ok},           {204, ResultKind::Ok},
      {404, ResultKind::NotFound},  {401, ResultKind::Unauthorized}, {429, ResultKind::Retryable},
      {500, ResultKind::Retryable}, {503, ResultKind::Retryable},    {408, ResultKind::Retryable},
      {-1, ResultKind::Network},    {0, ResultKind::Network},        {301, ResultKind::Rejected},
      {400, ResultKind::Rejected},  {403, ResultKind::Rejected},     {406, ResultKind::Rejected},
      {422, ResultKind::Rejected},  {100, ResultKind::Rejected},
  };
  for (const Case& c : cases) EXPECT_EQ(classifyHttpStatus(c.status), c.kind) << c.status;
  EXPECT_TRUE(isRetryable(ResultKind::Retryable));
  EXPECT_TRUE(isRetryable(ResultKind::Network));
  EXPECT_FALSE(isRetryable(ResultKind::Rejected));
  EXPECT_FALSE(isRetryable(ResultKind::Unauthorized));
  EXPECT_STREQ(resultKindName(ResultKind::NotFound), "not_found");
}

// ---- ids, paths --------------------------------------------------------------

TEST(BookFusionApi, BookIdsAndPaths) {
  uint64_t id = 0;
  EXPECT_TRUE(parseBookId("10000001", id));
  EXPECT_EQ(id, 10000001u);
  EXPECT_TRUE(parseBookId("999999999999999", id));
  for (const char* bad : {"", "0", "000", "-5", "+5", "12a", " 12", "1234567890123456", "1.5"}) {
    EXPECT_FALSE(parseBookId(bad, id)) << bad;
    EXPECT_EQ(id, 0u);
  }
  EXPECT_FALSE(parseBookId(nullptr, id));

  char text[24];
  EXPECT_EQ(formatBookId(10000001, text, sizeof(text)), 8u);
  EXPECT_STREQ(text, "10000001");
  EXPECT_EQ(formatBookId(0, text, sizeof(text)), 0u);
  EXPECT_EQ(formatBookId(10000001, text, 8), 0u);

  char path[kPathBufferSize];
  ASSERT_TRUE(readingPositionPath(10000001, path, sizeof(path)));
  EXPECT_STREQ(path, "/api/user/books/10000001/reading_position");
  EXPECT_FALSE(readingPositionPath(0, path, sizeof(path)));
  EXPECT_FALSE(readingPositionPath(10000001, path, 20));
  EXPECT_STREQ(path, "");

  char url[kUrlBufferSize];
  ASSERT_TRUE(buildUrl("/api/user/books/search", url, sizeof(url)));
  EXPECT_STREQ(url, "https://www.bookfusion.com/api/user/books/search");
  ASSERT_TRUE(readingPositionPath(999999999999999ULL, path, sizeof(path)));
  EXPECT_TRUE(buildUrl(path, url, sizeof(url)));
  EXPECT_FALSE(buildUrl("no-slash", url, sizeof(url)));
}

// ---- timestamps --------------------------------------------------------------

TEST(BookFusionApi, ParsesTimestamps) {
  struct Case {
    const char* text;
    int64_t epoch;
  };
  const Case good[] = {
      {"2026-12-17T15:47:33Z", 1797522453},
      {"2026-11-08T12:22:39Z", 1794140559},
      {"2026-12-17T15:47:33.123Z", 1797522453},
      {"2026-12-17T15:47:33.123456789Z", 1797522453},
      {"2026-12-17 15:47:33 UTC", 1797522453},
      {"2026-12-17T15:47:33", 1797522453},
      {"2026-12-17T17:47:33+02:00", 1797522453},
      {"2026-12-17T17:47:33+0200", 1797522453},
      {"2026-12-17T17:47:33+02", 1797522453},
      {"2026-12-17T10:17:33-05:30", 1797522453},
      {"2026-12-17t15:47:33z", 1797522453},
      {"2024-02-29T00:00:00Z", 1709164800},
      {"1970-01-01T00:00:00Z", 0},
      {"2000-03-01T12:00:00Z", 951912000},
  };
  for (const Case& c : good) {
    int64_t epoch = -1;
    EXPECT_TRUE(parseTimestamp(c.text, epoch)) << c.text;
    EXPECT_EQ(epoch, c.epoch) << c.text;
  }
  const char* bad[] = {"",
                       "12/17/2026 15:47:33",
                       "2026-12-17",
                       "2026-12-17T15:47Z",
                       "2026-13-01T00:00:00Z",
                       "2025-02-29T00:00:00Z",
                       "2026-12-32T00:00:00Z",
                       "2026-12-17T24:00:00Z",
                       "2026-12-17T15:60:00Z",
                       "2026-12-17T15:47:33Zjunk",
                       "2026-12-17T15:47:33.Z",
                       "2026-12-17T15:47:33+2:00",
                       "2026-12-17X15:47:33Z",
                       "2026-12-17T15:47:33 GMT"};
  for (const char* text : bad) {
    int64_t epoch = 42;
    EXPECT_FALSE(parseTimestamp(text, epoch)) << text;
    EXPECT_EQ(epoch, 0);
  }
  int64_t epoch = 0;
  EXPECT_FALSE(parseTimestamp(nullptr, epoch));

  // Sub-second digits, as nanoseconds.
  struct Fraction {
    const char* text;
    uint32_t nanoseconds;
  };
  const Fraction fractions[] = {
      {"2026-12-17T15:47:33Z", 0},
      {"2026-12-17T15:47:33.1Z", 100000000},
      {"2026-12-17T15:47:33.123Z", 123000000},
      {"2026-12-17T15:47:33,5+02:00", 500000000},
      {"2026-12-17T15:47:33.123456789Z", 123456789},
      {"2026-12-17T15:47:33.1234567891Z", 123456789},  // below a nanosecond: ignored
  };
  for (const Fraction& f : fractions) {
    uint32_t nanoseconds = 7;
    ASSERT_TRUE(parseTimestamp(f.text, epoch, nanoseconds)) << f.text;
    EXPECT_EQ(nanoseconds, f.nanoseconds) << f.text;
  }
  uint32_t nanoseconds = 7;
  EXPECT_FALSE(parseTimestamp("2026-12-17T15:47:33.Z", epoch, nanoseconds));
  EXPECT_EQ(nanoseconds, 0u);
}

TEST(BookFusionApi, ComparesTimestampsByInstant) {
  EXPECT_TRUE(sameTimestamp("2026-12-17T15:47:33Z", "2026-12-17T15:47:33Z"));
  EXPECT_TRUE(sameTimestamp("2026-12-17T15:47:33Z", "2026-12-17T15:47:33.000Z"));
  EXPECT_TRUE(sameTimestamp("2026-12-17T15:47:33Z", "2026-12-17T17:47:33+02:00"));
  EXPECT_FALSE(sameTimestamp("2026-12-17T15:47:33Z", "2026-12-17T15:47:34Z"));
  // Review F4: sub-second digits are compared, not dropped.
  EXPECT_FALSE(sameTimestamp("2026-12-17T15:47:33.100Z", "2026-12-17T15:47:33.900Z"));
  EXPECT_FALSE(sameTimestamp("2026-12-17T15:47:33Z", "2026-12-17T15:47:33.5Z"));
  EXPECT_TRUE(sameTimestamp("2026-12-17T15:47:33.1Z", "2026-12-17T15:47:33.100Z"));
  EXPECT_TRUE(sameTimestamp("2026-12-17T15:47:33.25Z", "2026-12-17T17:47:33.250+02:00"));
  EXPECT_TRUE(sameTimestamp("weird", "weird"));
  EXPECT_FALSE(sameTimestamp("weird", "2026-12-17T15:47:33Z"));
  EXPECT_TRUE(sameTimestamp("", ""));
  EXPECT_TRUE(sameTimestamp(nullptr, ""));
  EXPECT_FALSE(sameTimestamp("", "2026-12-17T15:47:33Z"));
  EXPECT_FALSE(sameTimestamp("2026-12-17T15:47:33Z", nullptr));
}

// ---- CFIs --------------------------------------------------------------------

TEST(BookFusionApi, ValidatesCfis) {
  EXPECT_TRUE(isValidCfi("epubcfi(/6/36!/4/2/16/1:339)"));
  EXPECT_TRUE(isValidCfi("epubcfi(/6/30!/4[Silo2_Body-7]/2/24,/1:0,/1:1)"));
  EXPECT_TRUE(isValidCfi("epubcfi(/6/14!/5:0)"));
  std::string longest = "epubcfi(/6/2!/4";
  while (longest.size() < kMaxCfiLength - 1) longest += "/2";
  longest.resize(kMaxCfiLength - 1);
  longest += ")";
  ASSERT_EQ(longest.size(), kMaxCfiLength);
  EXPECT_TRUE(isValidCfi(longest.c_str()));
  std::string tooLong = longest;
  tooLong.insert(10, "2");
  EXPECT_FALSE(isValidCfi(tooLong.c_str()));
  for (const char* bad : {"", "epubcfi()", "epubcfi(/6/2", "/6/2!/4", "EPUBCFI(/6/2)", "epubcfi(/6/2\n)"}) {
    EXPECT_FALSE(isValidCfi(bad)) << bad;
  }
  EXPECT_FALSE(isValidCfi(nullptr));
}

TEST(BookFusionApi, FingerprintsCfis) {
  EXPECT_EQ(cfiFingerprint(""), 2166136261u);  // FNV-1a basis: "no CFI"
  EXPECT_EQ(cfiFingerprint(nullptr), cfiFingerprint(""));
  EXPECT_EQ(cfiFingerprint("epubcfi(/6/36!/4/2/16/1:339)"), cfiFingerprint("epubcfi(/6/36!/4/2/16/1:339)"));
  EXPECT_NE(cfiFingerprint("epubcfi(/6/36!/4/2/16/1:339)"), cfiFingerprint("epubcfi(/6/36!/4/2/16/1:338)"));
  EXPECT_NE(cfiFingerprint("epubcfi(/6/36!/4/2/16/1:339)"), cfiFingerprint(""));
  for (const char* cfi : {"a", "epubcfi(/6/2)", "epubcfi(/6/14!/5:0)"}) EXPECT_NE(cfiFingerprint(cfi), 0u) << cfi;
}

// ---- request bodies ----------------------------------------------------------

TEST(BookFusionApi, BuildsPositionBody) {
  PositionPayload payload;
  payload.cfi = "epubcfi(/6/36!/4/2/16/1:339)";
  payload.chapterIndex = 17;
  payload.pagePositionInBook = 0.150298214;
  payload.percentage = 11.2557;
  char body[kPositionBodyBufferSize];
  size_t length = 0;
  ASSERT_TRUE(buildReadingPositionBody(payload, body, sizeof(body), &length));
  EXPECT_STREQ(body, R"j({"percentage":11.2557,"chapter_index":17,"page_position_in_book":0.150298214,)j"
                     R"j("cfi":"epubcfi(/6/36!/4/2/16/1:339)"})j");
  EXPECT_EQ(length, std::strlen(body));

  // Truncated (not rounded) to 4 decimals, clamped, integers without ".0".
  payload.percentage = 42.123456;
  payload.pagePositionInBook = 1.5;
  ASSERT_TRUE(buildReadingPositionBody(payload, body, sizeof(body)));
  EXPECT_NE(std::strstr(body, R"j("percentage":42.1234,)j"), nullptr) << body;
  EXPECT_NE(std::strstr(body, R"j("page_position_in_book":1,)j"), nullptr) << body;
  payload.percentage = 250;
  payload.pagePositionInBook = -0.2;
  ASSERT_TRUE(buildReadingPositionBody(payload, body, sizeof(body)));
  EXPECT_NE(std::strstr(body, R"j("percentage":100,)j"), nullptr) << body;
  EXPECT_NE(std::strstr(body, R"j("page_position_in_book":0,)j"), nullptr) << body;
}

TEST(BookFusionApi, EscapesCfiAndRejectsBadPayloads) {
  PositionPayload payload;
  payload.cfi = R"j(epubcfi(/6/30!/4[a"b\c]/2))j";
  char body[kPositionBodyBufferSize];
  ASSERT_TRUE(buildReadingPositionBody(payload, body, sizeof(body)));
  EXPECT_NE(std::strstr(body, R"j("cfi":"epubcfi(/6/30!/4[a\"b\\c]/2)")j"), nullptr) << body;

  // Worst case still fits the documented buffer.
  std::string quotes = "epubcfi(";
  while (quotes.size() < kMaxCfiLength - 1) quotes += "\"";
  quotes += ")";
  payload.cfi = quotes.c_str();
  ASSERT_TRUE(buildReadingPositionBody(payload, body, sizeof(body)));

  payload.cfi = "epubcfi(/6/2)";
  EXPECT_FALSE(buildReadingPositionBody(payload, body, 20));
  EXPECT_STREQ(body, "");
  payload.cfi = nullptr;
  EXPECT_FALSE(buildReadingPositionBody(payload, body, sizeof(body)));
  payload.cfi = "not a cfi";
  EXPECT_FALSE(buildReadingPositionBody(payload, body, sizeof(body)));
  payload.cfi = "epubcfi(/6/2)";
  payload.percentage = std::nan("");
  EXPECT_FALSE(buildReadingPositionBody(payload, body, sizeof(body)));
  payload.percentage = 1;
  payload.pagePositionInBook = INFINITY;
  EXPECT_FALSE(buildReadingPositionBody(payload, body, sizeof(body)));
}

TEST(BookFusionApi, BuildsSearchBody) {
  char body[kSearchBodyBufferSize];
  ASSERT_TRUE(buildSearchBody("Проба", kDefaultSearchPerPage, 1, body, sizeof(body)));
  EXPECT_STREQ(body, R"j({"query":"Проба","per_page":20,"page":1})j");
  ASSERT_TRUE(buildSearchBody("Say \"hi\"\n", 0, 0, body, sizeof(body)));
  EXPECT_STREQ(body, R"j({"query":"Say \"hi\"\u000a","per_page":1,"page":1})j");
  ASSERT_TRUE(buildSearchBody(nullptr, 500, 3, body, sizeof(body)));
  EXPECT_STREQ(body, R"j({"query":"","per_page":20,"page":3})j");

  // Long titles are cut at a UTF-8 boundary (2-byte Cyrillic letters).
  std::string longTitle;
  while (longTitle.size() < 300) longTitle += "Ж";
  ASSERT_TRUE(buildSearchBody(longTitle.c_str(), 20, 1, body, sizeof(body)));
  const std::string text = body;
  const size_t start = text.find("\"query\":\"") + 9;
  const size_t end = text.find('"', start);
  EXPECT_EQ(end - start, kMaxSearchQueryBytes);
  EXPECT_FALSE(buildSearchBody("x", 20, 1, body, 10));
}

// ---- GET reading_position ----------------------------------------------------

TEST(BookFusionApi, ParsesLivePositionWithCfi) {
  auto position = std::make_unique<ReadingPosition>();
  ASSERT_EQ(parsePosition(200, kPositionWithCfi, *position), ResultKind::Ok);
  EXPECT_TRUE(position->present);
  EXPECT_TRUE(position->hasCfi);
  EXPECT_FALSE(position->cfiRejected);
  EXPECT_STREQ(position->cfi, "epubcfi(/6/36!/4/2/16/1:339)");
  EXPECT_TRUE(position->hasChapterIndex);
  EXPECT_EQ(position->chapterIndex, 17);
  EXPECT_TRUE(position->hasPagePosition);
  EXPECT_DOUBLE_EQ(position->pagePositionInBook, 0.150298214);
  EXPECT_TRUE(position->hasPercentage);
  EXPECT_NEAR(position->percentage, 11.2557, 1e-5);  // 7 digits parse as float
  EXPECT_STREQ(position->updatedAt, "2026-12-17T15:47:33Z");
  EXPECT_EQ(position->updatedAtEpoch, 1797522453);
}

TEST(BookFusionApi, ParsesLivePositionWithoutCfi) {
  auto position = std::make_unique<ReadingPosition>();
  ASSERT_EQ(parsePosition(200, kPositionWithoutCfi, *position), ResultKind::Ok);
  EXPECT_TRUE(position->present);
  EXPECT_FALSE(position->hasCfi);
  EXPECT_FALSE(position->cfiRejected);
  EXPECT_STREQ(position->cfi, "");
  EXPECT_EQ(position->chapterIndex, 2);
  EXPECT_DOUBLE_EQ(position->pagePositionInBook, 0.25018681297071954);
  EXPECT_DOUBLE_EQ(position->percentage, 25.767460193707304);
  EXPECT_EQ(position->updatedAtEpoch, 1794140559);
}

TEST(BookFusionApi, ClassifiesPositionErrors) {
  auto position = std::make_unique<ReadingPosition>();
  EXPECT_EQ(parsePosition(404, kNotFoundBody, *position), ResultKind::NotFound);
  EXPECT_FALSE(position->present);
  EXPECT_EQ(parsePosition(404, "<html>gone</html>", *position), ResultKind::NotFound);
  // 401 comes with an empty text/html body.
  EXPECT_EQ(parseReadingPosition(401, "", 0, *position), ResultKind::Unauthorized);
  EXPECT_EQ(parseReadingPosition(401, nullptr, 0, *position), ResultKind::Unauthorized);
  EXPECT_EQ(parsePosition(429, "", *position), ResultKind::Retryable);
  EXPECT_EQ(parsePosition(502, "<html>", *position), ResultKind::Retryable);
  EXPECT_EQ(parsePosition(-1, "", *position), ResultKind::Network);
  EXPECT_EQ(parsePosition(406, R"j({"code":"missing_api_version"})j", *position), ResultKind::Rejected);
  EXPECT_EQ(parsePosition(200, "", *position), ResultKind::Malformed);
  EXPECT_EQ(parsePosition(200, "[1,2]", *position), ResultKind::Malformed);
  EXPECT_EQ(parsePosition(200, R"j({"cfi":)j", *position), ResultKind::Malformed);
  EXPECT_EQ(parsePosition(200, "<html></html>", *position), ResultKind::Malformed);
  EXPECT_FALSE(position->present);
}

TEST(BookFusionApi, PositionFieldTolerance) {
  auto position = std::make_unique<ReadingPosition>();
  // No position fields at all: Ok but no position.
  for (const char* body : {"{}", R"j({"updated_at":null})j", R"j({"code":"none","updated_at":"never"})j",
                           R"j({"cfi":null,"percentage":null})j"}) {
    ASSERT_EQ(parsePosition(200, body, *position), ResultKind::Ok) << body;
    EXPECT_FALSE(position->present) << body;
  }
  // Review F5: a position without a usable updated_at cannot be dated, so it
  // is Malformed (retry later, pending kept), never "no position" (which the
  // push guard would overwrite unchecked).
  for (const char* body : {
           R"j({"percentage":5,"cfi":"epubcfi(/6/2!/4)"})j",
           R"j({"percentage":5,"updated_at":"yesterday"})j",
           R"j({"cfi":"epubcfi(/6/40!/4/2/8/1:0)","percentage":80,"updated_at":1797522453})j",
           R"j({"chapter_index":3,"updated_at":null})j",
           R"j({"page_position_in_book":0.5,"updated_at":"2026-12-17T15:47:33Z and some more text"})j",
           R"j({"cfi":12})j",
       }) {
    EXPECT_EQ(parsePosition(200, body, *position), ResultKind::Malformed) << body;
    EXPECT_FALSE(position->present) << body;
    EXPECT_FALSE(position->hasCfi) << body;
  }

  // cfi null, wrong type, not a CFI, too long.
  ASSERT_EQ(parsePosition(200, R"j({"cfi":null,"updated_at":"2026-12-17T15:47:33Z"})j", *position), ResultKind::Ok);
  EXPECT_TRUE(position->present);
  EXPECT_FALSE(position->hasCfi);
  EXPECT_FALSE(position->cfiRejected);
  ASSERT_EQ(parsePosition(200, R"j({"cfi":12,"updated_at":"2026-12-17T15:47:33Z"})j", *position), ResultKind::Ok);
  EXPECT_FALSE(position->hasCfi);
  EXPECT_TRUE(position->cfiRejected);
  ASSERT_EQ(parsePosition(200, R"j({"cfi":"/6/2!/4","updated_at":"2026-12-17T15:47:33Z"})j", *position),
            ResultKind::Ok);
  EXPECT_FALSE(position->hasCfi);
  EXPECT_TRUE(position->cfiRejected);
  std::string longCfi = "epubcfi(/6/2!/4";
  while (longCfi.size() < 600) longCfi += "/2";
  longCfi += ")";
  ASSERT_EQ(parsePosition(200, R"j({"cfi":")j" + longCfi + R"j(","updated_at":"2026-12-17T15:47:33Z"})j", *position),
            ResultKind::Ok);
  EXPECT_FALSE(position->hasCfi);
  EXPECT_TRUE(position->cfiRejected);
  EXPECT_STREQ(position->cfi, "");

  // Legacy page number in page_position_in_book, out-of-range percentage,
  // negative or fractional chapter_index, float chapter index.
  ASSERT_EQ(parsePosition(200,
                          R"j({"chapter_index":-1,"page_position_in_book":57,"percentage":180,)j"
                          R"j("updated_at":"2026-12-17T15:47:33Z"})j",
                          *position),
            ResultKind::Ok);
  EXPECT_TRUE(position->present);
  EXPECT_FALSE(position->hasChapterIndex);
  EXPECT_FALSE(position->hasPagePosition);
  EXPECT_FALSE(position->hasPercentage);
  ASSERT_EQ(parsePosition(200, R"j({"chapter_index":3.0,"updated_at":"2026-12-17T15:47:33Z"})j", *position),
            ResultKind::Ok);
  EXPECT_TRUE(position->hasChapterIndex);
  EXPECT_EQ(position->chapterIndex, 3);
  ASSERT_EQ(parsePosition(200, R"j({"chapter_index":3.5,"updated_at":"2026-12-17T15:47:33Z"})j", *position),
            ResultKind::Ok);
  EXPECT_FALSE(position->hasChapterIndex);

  // Extra fields are ignored; a reused struct is cleared.
  ASSERT_EQ(parsePosition(200,
                          R"j({"id":5,"book_id":"10000001","created_at":"x","cfi":"epubcfi(/6/4!/4)",)j"
                          R"j("updated_at":"2026-12-17T15:47:33.250Z","extra":{"deep":[1,2,3]}})j",
                          *position),
            ResultKind::Ok);
  EXPECT_TRUE(position->hasCfi);
  EXPECT_FALSE(position->hasChapterIndex);
  EXPECT_STREQ(position->updatedAt, "2026-12-17T15:47:33.250Z");
  EXPECT_EQ(parsePosition(404, kNotFoundBody, *position), ResultKind::NotFound);
  EXPECT_FALSE(position->hasCfi);
  EXPECT_STREQ(position->updatedAt, "");
}

// ---- POST reading_position ---------------------------------------------------

TEST(BookFusionApi, ParsesPostResponses) {
  PostResponse response;
  const std::string echoed = kPositionWithCfi;
  ASSERT_EQ(parsePostResponse(200, echoed.data(), echoed.size(), response), ResultKind::Ok);
  EXPECT_TRUE(response.hasUpdatedAt);
  EXPECT_STREQ(response.updatedAt, "2026-12-17T15:47:33Z");
  EXPECT_EQ(response.updatedAtEpoch, 1797522453);
  EXPECT_EQ(response.cfiHash, cfiFingerprint("epubcfi(/6/36!/4/2/16/1:339)"));  // the server's own text
  const std::string withoutCfi = kPositionWithoutCfi;
  ASSERT_EQ(parsePostResponse(200, withoutCfi.data(), withoutCfi.size(), response), ResultKind::Ok);
  EXPECT_TRUE(response.hasUpdatedAt);
  EXPECT_EQ(response.cfiHash, 0u);

  for (const char* body : {"", "{}", "[]", "ok", R"j({"updated_at":12})j", R"j({"cfi":"not a cfi"})j"}) {
    EXPECT_EQ(parsePostResponse(201, body, std::strlen(body), response), ResultKind::Ok) << body;
    EXPECT_FALSE(response.hasUpdatedAt) << body;
    EXPECT_EQ(response.cfiHash, 0u) << body;
  }
  EXPECT_EQ(parsePostResponse(204, nullptr, 0, response), ResultKind::Ok);
  EXPECT_EQ(parsePostResponse(404, kNotFoundBody, std::strlen(kNotFoundBody), response), ResultKind::NotFound);
  EXPECT_EQ(parsePostResponse(401, "", 0, response), ResultKind::Unauthorized);
  EXPECT_EQ(parsePostResponse(422, R"j({"errors":["bad"]})j", 18, response), ResultKind::Rejected);
  EXPECT_EQ(parsePostResponse(503, "", 0, response), ResultKind::Retryable);
  EXPECT_EQ(parsePostResponse(-3, "", 0, response), ResultKind::Network);
}

// ---- POST books/search -------------------------------------------------------

TEST(BookFusionApi, ParsesLiveSearchArray) {
  const std::string body = probeSearchBody();
  std::vector<SearchCandidate> candidates(kMaxSearchCandidates);
  size_t count = 0;
  ASSERT_EQ(parseSearchResults(200, body.data(), body.size(), candidates.data(), candidates.size(), count),
            ResultKind::Ok);
  ASSERT_EQ(count, 2u);
  EXPECT_EQ(candidates[0].id, 10000002u);
  EXPECT_STREQ(candidates[0].title, "Тест");
  EXPECT_STREQ(candidates[0].authors, "Иван Примерен");
  EXPECT_EQ(candidates[0].authorCount, 1);
  EXPECT_STREQ(candidates[0].format, "epub");
  EXPECT_FALSE(candidates[0].titleTruncated);
  EXPECT_EQ(candidates[1].id, 10000001u);
  EXPECT_STREQ(candidates[1].title, "Проба");
}

TEST(BookFusionApi, SearchFilterDropsBigSummaries) {
  // ~30 KB of summaries (the transport caps replies at 32 KB) still parse
  // within the 24 KB live-memory cap because summaries are never stored.
  const std::string body = probeSearchBody(15000);
  ASSERT_GT(body.size(), 29000u);
  ASSERT_LE(body.size(), kMaxResponseBytes);
  std::vector<SearchCandidate> candidates(kMaxSearchCandidates);
  size_t count = 0;
  ASSERT_EQ(parseSearchResults(200, body.data(), body.size(), candidates.data(), candidates.size(), count),
            ResultKind::Ok);
  EXPECT_EQ(count, 2u);
}

TEST(BookFusionApi, SearchAcceptsIdAndAuthorVariants) {
  const std::string body = "{\"books\":[" +
                           bookJson(R"j("123")j", R"j("A")j", R"j(["Ann Author","Bob Writer"])j", R"j("EPUB")j", "s") +
                           "," + bookJson("456", R"j("B")j", R"j({"name":"Solo Author"})j", R"j("pdf")j", "s") + "," +
                           bookJson(R"j("x9")j", R"j("bad id")j", "[]", R"j("epub")j", "s") + "," +
                           bookJson("0", R"j("zero id")j", "[]", R"j("epub")j", "s") + "," +
                           bookJson("789", "17", "[]", R"j("epub")j", "s") + "," +
                           bookJson("790", R"j("No authors")j", "null", "null", "s") + "]}";
  std::vector<SearchCandidate> candidates(kMaxSearchCandidates);
  size_t count = 0;
  ASSERT_EQ(parseSearchResults(200, body.data(), body.size(), candidates.data(), candidates.size(), count),
            ResultKind::Ok);
  ASSERT_EQ(count, 3u);
  EXPECT_EQ(candidates[0].id, 123u);
  EXPECT_STREQ(candidates[0].authors, "Ann Author\nBob Writer");
  EXPECT_EQ(candidates[0].authorCount, 2);
  EXPECT_STREQ(candidates[0].format, "EPUB");
  EXPECT_EQ(candidates[1].id, 456u);
  EXPECT_STREQ(candidates[1].authors, "Solo Author");
  EXPECT_STREQ(candidates[1].format, "pdf");
  EXPECT_EQ(candidates[2].id, 790u);
  EXPECT_STREQ(candidates[2].authors, "");
  EXPECT_EQ(candidates[2].authorCount, 0);
  EXPECT_STREQ(candidates[2].format, "");

  const std::string results = R"j({"results":[{"book_id":"55","title":"R"}]})j";
  ASSERT_EQ(parseSearchResults(200, results.data(), results.size(), candidates.data(), candidates.size(), count),
            ResultKind::Ok);
  ASSERT_EQ(count, 1u);
  EXPECT_EQ(candidates[0].id, 55u);
}

TEST(BookFusionApi, SearchBoundsAndErrors) {
  // Capacity limits the kept entries.
  std::string many = "[";
  for (int i = 1; i <= 30; ++i) {
    if (i > 1) many += ",";
    many += R"j({"id":)j" + std::to_string(i) + R"j(,"title":"T","format":"epub"})j";
  }
  many += "]";
  std::vector<SearchCandidate> candidates(5);
  size_t count = 99;
  ASSERT_EQ(parseSearchResults(200, many.data(), many.size(), candidates.data(), candidates.size(), count),
            ResultKind::Ok);
  EXPECT_EQ(count, 5u);
  EXPECT_EQ(candidates[4].id, 5u);

  // Long titles are flagged truncated (never an exact match), long author
  // lists keep the names that fit.
  const std::string title(400, 'x');
  std::string authors = "[";
  for (int i = 0; i < 20; ++i)
    authors += std::string(i ? "," : "") + R"j({"name":"Author Number )j" + std::to_string(i) + R"j("})j";
  authors += "]";
  const std::string longOne = R"j([{"id":1,"title":")j" + title + R"j(","authors":)j" + authors + "}]";
  ASSERT_EQ(parseSearchResults(200, longOne.data(), longOne.size(), candidates.data(), candidates.size(), count),
            ResultKind::Ok);
  ASSERT_EQ(count, 1u);
  EXPECT_TRUE(candidates[0].titleTruncated);
  EXPECT_EQ(std::strlen(candidates[0].title), kTitleBufferSize - 1);
  EXPECT_TRUE(candidates[0].authorsTruncated);
  EXPECT_GT(candidates[0].authorCount, 0);
  EXPECT_LT(std::strlen(candidates[0].authors), kAuthorsBufferSize);

  EXPECT_EQ(parseSearchResults(200, "[]", 2, candidates.data(), candidates.size(), count), ResultKind::Ok);
  EXPECT_EQ(count, 0u);
  EXPECT_EQ(parseSearchResults(200, "", 0, candidates.data(), candidates.size(), count), ResultKind::Malformed);
  EXPECT_EQ(parseSearchResults(200, "\"x\"", 3, candidates.data(), candidates.size(), count), ResultKind::Malformed);
  EXPECT_EQ(parseSearchResults(200, "{\"code\":1}", 10, candidates.data(), candidates.size(), count),
            ResultKind::Malformed);
  EXPECT_EQ(parseSearchResults(200, "[{\"id\":1,", 9, candidates.data(), candidates.size(), count),
            ResultKind::Malformed);
  EXPECT_EQ(parseSearchResults(401, "", 0, candidates.data(), candidates.size(), count), ResultKind::Unauthorized);
  EXPECT_EQ(parseSearchResults(500, "", 0, candidates.data(), candidates.size(), count), ResultKind::Retryable);
  EXPECT_EQ(count, 0u);

  // A reply whose kept data exceeds the parse cap is reported, not truncated.
  std::string huge = "[";
  for (int i = 1; i <= 400; ++i) {
    if (i > 1) huge += ",";
    huge += R"j({"id":)j" + std::to_string(i) + R"j(,"title":")j" + std::string(150, 't') + R"j("})j";
  }
  huge += "]";
  EXPECT_EQ(parseSearchResults(200, huge.data(), huge.size(), candidates.data(), candidates.size(), count),
            ResultKind::Malformed);
}
