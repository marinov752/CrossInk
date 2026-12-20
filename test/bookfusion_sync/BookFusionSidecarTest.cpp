#include <ArduinoJson.h>
#include <BookFusionSidecar.h>
#include <BookFusionTitleMatch.h>
#include <HalStorage.h>
#include <Logging.h>
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

using namespace bookfusion;
using bookfusion::sidecar::ReadStatus;
using bookfusion::sidecar::WriteStatus;
using bookfusion::titlematch::LinkMatch;

namespace {

constexpr char kBook[] = "/BookFusion/Проба.epub";
constexpr char kSidecar[] = "/BookFusion/Проба.epub.meta.json";

class BookFusionSidecar : public ::testing::Test {
 protected:
  void SetUp() override {
    Storage.reset();
    Storage.mkdir("/BookFusion");
    testlog::reset();
  }
};

api::SearchCandidate candidate(uint64_t id, const char* title, const char* authors = "Иван Примерен",
                               const char* format = "epub") {
  api::SearchCandidate c;
  c.id = id;
  std::strcpy(c.title, title);
  std::strcpy(c.authors, authors);
  std::strcpy(c.format, format);
  return c;
}

std::string normalized(const char* text) {
  char out[256];
  EXPECT_TRUE(titlematch::normalize(text, out, sizeof(out))) << text;
  return out;
}

}  // namespace

// ---- sidecar read --------------------------------------------------------------

TEST_F(BookFusionSidecar, ReadsPluginSidecars) {
  struct Case {
    const char* content;
    ReadStatus status;
    uint64_t id;
    bool titleLink;
  };
  const Case cases[] = {
      {R"j({"bookfusion_id":"10000003","source":"bookfusion"})j", ReadStatus::Linked, 10000003, false},
      {R"j({"bookfusion_id":10000001})j", ReadStatus::Linked, 10000001, false},
      {R"j({"source":"bookfusion","bookfusion_id":"42","title":"x","opds":{"feed":[1,2]},"n":null})j",
       ReadStatus::Linked, 42, false},
      {R"j({"bookfusion_id":"7","source":"crossink-title-link"})j", ReadStatus::Linked, 7, true},
      {R"j({"bookfusion_id":"7","source":"calibre","bookfusion_source":"crossink-title-link"})j", ReadStatus::Linked, 7,
       true},
      {R"j({"source":"opds"})j", ReadStatus::NoBookFusionId, 0, false},
      {R"j({"bookfusion_id":""})j", ReadStatus::NoBookFusionId, 0, false},
      {R"j({"bookfusion_id":null})j", ReadStatus::NoBookFusionId, 0, false},
      {"{}", ReadStatus::NoBookFusionId, 0, false},
      // Review F6: an id this firmware cannot use is still someone's link:
      // Unreadable (no sync, never replaced by a title link), not "no id".
      {R"j({"bookfusion_id":"abc"})j", ReadStatus::Unreadable, 0, false},
      {R"j({"bookfusion_id":"0"})j", ReadStatus::Unreadable, 0, false},
      {R"j({"bookfusion_id":-3})j", ReadStatus::Unreadable, 0, false},
      {R"j({"bookfusion_id":1.5})j", ReadStatus::Unreadable, 0, false},
      {R"j({"bookfusion_id":"1234567890123456"})j", ReadStatus::Unreadable, 0, false},
      {R"j({"bookfusion_id":" 42"})j", ReadStatus::Unreadable, 0, false},
      {R"j({"bookfusion_id":true})j", ReadStatus::Unreadable, 0, false},
      {R"j({"bookfusion_id":{"id":42}})j", ReadStatus::Unreadable, 0, false},
      {"", ReadStatus::Unreadable, 0, false},
      {"not json", ReadStatus::Unreadable, 0, false},
      {R"j(["bookfusion_id","1"])j", ReadStatus::Unreadable, 0, false},
      {R"j({"bookfusion_id":"1")j", ReadStatus::Unreadable, 0, false},
  };
  for (const Case& c : cases) {
    Storage.put(kSidecar, c.content);
    sidecar::Info info;
    info.bookId = 99;
    EXPECT_EQ(sidecar::read(kBook, info), c.status) << c.content;
    EXPECT_EQ(info.bookId, c.id) << c.content;
    EXPECT_EQ(info.titleLink, c.titleLink) << c.content;
  }
}

TEST_F(BookFusionSidecar, ReadBounds) {
  sidecar::Info info;
  EXPECT_EQ(sidecar::read(kBook, info), ReadStatus::Missing);
  EXPECT_EQ(sidecar::read("", info), ReadStatus::Missing);
  EXPECT_EQ(sidecar::read(nullptr, info), ReadStatus::Missing);
  const std::string padded = R"j({"bookfusion_id":"5","note":")j" + std::string(sidecar::kMaxSidecarBytes, 'x') + "\"}";
  Storage.put(kSidecar, padded);
  EXPECT_EQ(sidecar::read(kBook, info), ReadStatus::Unreadable);
  std::string path;
  ASSERT_TRUE(sidecar::pathFor(kBook, path));
  EXPECT_EQ(path, kSidecar);
  EXPECT_FALSE(sidecar::pathFor("", path));
  EXPECT_STREQ(sidecar::readStatusName(ReadStatus::NoBookFusionId), "no_bookfusion_id");
}

// ---- sidecar write -------------------------------------------------------------

TEST_F(BookFusionSidecar, WritesTitleLinkAtomically) {
  ASSERT_EQ(sidecar::writeTitleLink(kBook, 10000001), WriteStatus::Written);
  EXPECT_EQ(Storage.get(kSidecar), R"j({"bookfusion_id":"10000001","source":"crossink-title-link"})j");
  EXPECT_FALSE(Storage.has(std::string(kSidecar) + ".tmp"));
  EXPECT_FALSE(Storage.has(std::string(kSidecar) + ".bak"));
  sidecar::Info info;
  ASSERT_EQ(sidecar::read(kBook, info), ReadStatus::Linked);
  EXPECT_EQ(info.bookId, 10000001u);
  EXPECT_TRUE(info.titleLink);

  // Never overwrites an existing id, whoever wrote it.
  EXPECT_EQ(sidecar::writeTitleLink(kBook, 5), WriteStatus::AlreadyLinked);
  Storage.put(kSidecar, R"j({"bookfusion_id":"10000003","source":"bookfusion"})j");
  EXPECT_EQ(sidecar::writeTitleLink(kBook, 5), WriteStatus::AlreadyLinked);
  EXPECT_EQ(Storage.get(kSidecar), R"j({"bookfusion_id":"10000003","source":"bookfusion"})j");
}

TEST_F(BookFusionSidecar, MergesIntoAnIdLessSidecar) {
  for (const char* content : {R"j({"source":"opds","feed":{"id":"x","tags":[1,2]}})j",
                              R"j({"source":"opds","feed":{"id":"x","tags":[1,2]},"bookfusion_id":null})j",
                              R"j({"source":"opds","feed":{"id":"x","tags":[1,2]},"bookfusion_id":""})j"}) {
    Storage.put(kSidecar, content);
    ASSERT_EQ(sidecar::writeTitleLink(kBook, 77), WriteStatus::Written) << content;
    JsonDocument merged;
    ASSERT_FALSE(deserializeJson(merged, Storage.get(kSidecar)));
    EXPECT_STREQ(merged["bookfusion_id"].as<const char*>(), "77") << content;
    EXPECT_STREQ(merged["source"].as<const char*>(), "opds") << content;
  }
  Storage.put(kSidecar, R"j({"source":"opds","feed":{"id":"x","tags":[1,2]}})j");
  ASSERT_EQ(sidecar::writeTitleLink(kBook, 77), WriteStatus::Written);
  JsonDocument doc;
  ASSERT_FALSE(deserializeJson(doc, Storage.get(kSidecar)));
  EXPECT_STREQ(doc["source"].as<const char*>(), "opds");
  EXPECT_STREQ(doc["feed"]["id"].as<const char*>(), "x");
  EXPECT_EQ(doc["feed"]["tags"][1].as<int>(), 2);
  EXPECT_STREQ(doc["bookfusion_id"].as<const char*>(), "77");
  EXPECT_STREQ(doc["bookfusion_source"].as<const char*>(), "crossink-title-link");
  sidecar::Info info;
  ASSERT_EQ(sidecar::read(kBook, info), ReadStatus::Linked);
  EXPECT_EQ(info.bookId, 77u);
  EXPECT_TRUE(info.titleLink);
}

TEST_F(BookFusionSidecar, LeavesUnreadableSidecarsAlone) {
  Storage.put(kSidecar, "{broken");
  EXPECT_EQ(sidecar::writeTitleLink(kBook, 77), WriteStatus::Unreadable);
  EXPECT_EQ(Storage.get(kSidecar), "{broken");
  // Review F6: an existing id in a form we cannot parse is never replaced.
  for (const char* content :
       {R"j({"source":"opds","bookfusion_id":"bogus"})j", R"j({"bookfusion_id":"12345678901234567"})j",
        R"j({"bookfusion_id":1.5,"source":"calibre"})j"}) {
    Storage.put(kSidecar, content);
    EXPECT_EQ(sidecar::writeTitleLink(kBook, 77), WriteStatus::Unreadable) << content;
    EXPECT_EQ(Storage.get(kSidecar), content);
  }
}

TEST_F(BookFusionSidecar, WriteFailuresAndBadArguments) {
  EXPECT_EQ(sidecar::writeTitleLink(kBook, 0), WriteStatus::Failed);
  EXPECT_EQ(sidecar::writeTitleLink("", 5), WriteStatus::Failed);
  EXPECT_EQ(sidecar::writeTitleLink("/Missing/book.epub", 5), WriteStatus::Failed);  // no such folder
  Storage.failSync = true;
  EXPECT_EQ(sidecar::writeTitleLink(kBook, 5), WriteStatus::Failed);
  Storage.failSync = false;
  sidecar::Info info;
  EXPECT_EQ(sidecar::read(kBook, info), ReadStatus::Missing);

  // Interrupted earlier write: the backup is restored before deciding.
  Storage.put(std::string(kSidecar) + ".bak", R"j({"bookfusion_id":"3"})j");
  EXPECT_EQ(sidecar::writeTitleLink(kBook, 5), WriteStatus::AlreadyLinked);
  ASSERT_EQ(sidecar::read(kBook, info), ReadStatus::Linked);
  EXPECT_EQ(info.bookId, 3u);
  EXPECT_STREQ(sidecar::writeStatusName(WriteStatus::AlreadyLinked), "already_linked");
}

// ---- normalisation -------------------------------------------------------------

TEST(BookFusionTitleMatch, Normalizes) {
  EXPECT_EQ(normalized("  The   Demo\tSaga \n"), "the demo saga");
  EXPECT_EQ(normalized("Dust"), "dust");
  EXPECT_EQ(normalized("A B　C"), "a b c");  // NBSP and ideographic space
  EXPECT_EQ(normalized("Й"), "Й");           // И + combining breve -> Й
  EXPECT_EQ(normalized("Café"), "café");     // e + acute -> é (ASCII fold only)
  EXPECT_EQ(normalized("ÉCOLE"), "École");   // non-ASCII case is kept
  EXPECT_EQ(normalized("Проба"), "Проба");
  EXPECT_EQ(normalized(""), "");
  EXPECT_EQ(normalized("   "), "");

  char small[6];
  EXPECT_FALSE(titlematch::normalize("Проба", small, sizeof(small)));
  EXPECT_STREQ(small, "Пр");  // UTF-8-safe prefix
  EXPECT_FALSE(titlematch::normalize(nullptr, small, sizeof(small)));
  EXPECT_FALSE(titlematch::normalize("x", small, 0));
}

TEST(BookFusionTitleMatch, ComparesTitles) {
  EXPECT_TRUE(titlematch::titlesEqual("Проба", "Проба"));
  EXPECT_TRUE(titlematch::titlesEqual("The Demo  Saga", " the demo saga"));
  EXPECT_TRUE(titlematch::titlesEqual("Пробната книга, която има много дълго заглавие",
                                      "Пробната  книга, която има много дълго заглавие "));
  EXPECT_TRUE(titlematch::titlesEqual("Й", "Й"));
  EXPECT_FALSE(titlematch::titlesEqual("Проба", "Проба 2"));
  EXPECT_FALSE(titlematch::titlesEqual("Dust", "Dusty"));
  EXPECT_FALSE(titlematch::titlesEqual("Demo", "Demo: Part 1"));
  EXPECT_FALSE(titlematch::titlesEqual("Проба", "проба"));  // Cyrillic is not case-folded
  EXPECT_FALSE(titlematch::titlesEqual(nullptr, "x"));
  EXPECT_TRUE(titlematch::titlesEqual("\xFF\xFE", "\xFF\xFE"));  // malformed bytes compare consistently
}

TEST(BookFusionTitleMatch, MatchesAuthors) {
  EXPECT_TRUE(titlematch::authorMatches("Иван Примерен", "Иван Примерен"));
  EXPECT_TRUE(titlematch::authorMatches("John Sample", "john sample"));
  EXPECT_TRUE(titlematch::authorMatches("Sample, John", "John Sample"));
  EXPECT_TRUE(titlematch::authorMatches("John Sample, Jane Doe", "Jane Doe"));
  EXPECT_TRUE(titlematch::authorMatches("Jane Doe", "John Sample\nJane Doe"));
  EXPECT_TRUE(titlematch::authorMatches("", "Anyone"));
  EXPECT_TRUE(titlematch::authorMatches(nullptr, ""));
  EXPECT_TRUE(titlematch::authorMatches("Мария Примерна-Пробна", "Мария Примерна-Пробна"));
  EXPECT_FALSE(titlematch::authorMatches("Мария Примерна Пробна", "Мария Примерна-Пробна"));
  EXPECT_FALSE(titlematch::authorMatches("J. Sample", "John Sample"));
  EXPECT_FALSE(titlematch::authorMatches("John Sample", "John Other"));
  EXPECT_FALSE(titlematch::authorMatches("John Sample", ""));
  EXPECT_FALSE(titlematch::authorMatches("John Sample", "\n"));
  EXPECT_FALSE(titlematch::authorMatches("John Sample", nullptr));
}

// ---- picking a title link ------------------------------------------------------

TEST(BookFusionTitleMatch, PicksAUniqueExactEpub) {
  struct Case {
    const char* name;
    std::vector<api::SearchCandidate> candidates;
    const char* localAuthor;
    LinkMatch expected;
    uint64_t id;
  };
  api::SearchCandidate truncated = candidate(5, "Проба");
  truncated.titleTruncated = true;
  const std::vector<Case> cases = {
      {"unique exact",
       {candidate(10000002, "Тест"), candidate(10000001, "Проба")},
       "Иван Примерен",
       LinkMatch::Linked,
       10000001},
      {"spacing ok, Cyrillic case not folded",
       {candidate(9, " ПРОБА ", "Иван Примерен")},
       "Иван Примерен",
       LinkMatch::NoMatch,
       0},
      {"spacing", {candidate(9, "  Проба ", "Иван  Примерен")}, "Иван Примерен", LinkMatch::Linked, 9},
      {"no author locally", {candidate(9, "Проба", "")}, "", LinkMatch::Linked, 9},
      {"author differs", {candidate(9, "Проба", "Someone Else")}, "Иван Примерен", LinkMatch::NoMatch, 0},
      {"candidate without authors", {candidate(9, "Проба", "")}, "Иван Примерен", LinkMatch::NoMatch, 0},
      {"pdf only", {candidate(9, "Проба", "Иван Примерен", "pdf")}, "Иван Примерен", LinkMatch::NoMatch, 0},
      {"EPUB upper case", {candidate(9, "Проба", "Иван Примерен", "EPUB")}, "Иван Примерен", LinkMatch::Linked, 9},
      {"no format", {candidate(9, "Проба", "Иван Примерен", "")}, "Иван Примерен", LinkMatch::NoMatch, 0},
      {"two copies",
       {candidate(10000003, "Проба"), candidate(10000001, "Проба")},
       "Иван Примерен",
       LinkMatch::Ambiguous,
       0},
      {"same id twice",
       {candidate(10000001, "Проба"), candidate(10000001, "Проба")},
       "Иван Примерен",
       LinkMatch::Linked,
       10000001},
      {"other edition is pdf",
       {candidate(1, "Проба", "Иван Примерен", "pdf"), candidate(2, "Проба")},
       "Иван Примерен",
       LinkMatch::Linked,
       2},
      {"prefix only", {candidate(9, "Проба (Серия #2)")}, "Иван Примерен", LinkMatch::NoMatch, 0},
      {"truncated title", {truncated}, "Иван Примерен", LinkMatch::NoMatch, 0},
      {"id zero", {candidate(0, "Проба")}, "Иван Примерен", LinkMatch::NoMatch, 0},
      {"empty results", {}, "Иван Примерен", LinkMatch::NoMatch, 0},
  };
  for (const Case& c : cases) {
    uint64_t id = 123;
    EXPECT_EQ(titlematch::pickTitleLink("Проба", c.localAuthor, c.candidates.data(), c.candidates.size(), id),
              c.expected)
        << c.name;
    EXPECT_EQ(id, c.id) << c.name;
  }
  uint64_t id = 1;
  const api::SearchCandidate demo = candidate(31, "the DEMO saga", "John Sample");
  EXPECT_EQ(titlematch::pickTitleLink("The Demo Saga", "Sample, John", &demo, 1, id), LinkMatch::Linked);
  EXPECT_EQ(id, 31u);
  const api::SearchCandidate one = candidate(9, "Проба");
  EXPECT_EQ(titlematch::pickTitleLink("  ", "Иван Примерен", &one, 1, id), LinkMatch::NoLocalTitle);
  EXPECT_EQ(titlematch::pickTitleLink(nullptr, "Иван Примерен", &one, 1, id), LinkMatch::NoLocalTitle);
  EXPECT_EQ(titlematch::pickTitleLink("Проба", "Иван Примерен", nullptr, 3, id), LinkMatch::NoMatch);
  EXPECT_STREQ(titlematch::linkMatchName(LinkMatch::Ambiguous), "ambiguous");
}

TEST(BookFusionTitleMatch, EndToEndFromSearchReply) {
  const std::string body =
      R"j([{"id":10000002,"title":"Тест","authors":[{"name":"Иван Примерен"}],"format":"epub","summary":"<p>…</p>"},)j"
      R"j({"id":10000001,"title":"Проба","authors":[{"name":"Иван Примерен"}],"format":"epub",)j"
      R"j("reading_position":{"chapter_index":17,"cfi":"epubcfi(/6/36!/4/2/16/1:339)"}}])j";
  std::vector<api::SearchCandidate> candidates(api::kMaxSearchCandidates);
  size_t count = 0;
  ASSERT_EQ(api::parseSearchResults(200, body.data(), body.size(), candidates.data(), candidates.size(), count),
            api::ResultKind::Ok);
  uint64_t id = 0;
  ASSERT_EQ(titlematch::pickTitleLink("Проба", "Иван Примерен", candidates.data(), count, id), LinkMatch::Linked);
  EXPECT_EQ(id, 10000001u);
}
