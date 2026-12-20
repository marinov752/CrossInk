#include <BookFusionBookState.h>
#include <HalStorage.h>
#include <Logging.h>
#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace bookfusion;
using bookfusion::bookstate::LoadStatus;

namespace {

constexpr char kDir[] = "/.crosspoint/bookfusion";
constexpr char kIndex[] = "/.crosspoint/bookfusion/pending.json";
constexpr char kLinkLog[] = "/.crosspoint/bookfusion/unlinked.json";
constexpr char kCfiA[] = "epubcfi(/6/36!/4/2/16/1:339)";
constexpr char kCfiB[] = "epubcfi(/6/36!/4/2/40/1:12)";

std::string pathOf(uint64_t id) { return std::string(kDir) + "/book_" + std::to_string(id) + ".json"; }

std::string maxCfi(char filler) {
  std::string cfi = "epubcfi(/6/2!/4[";
  while (cfi.size() < api::kMaxCfiLength - 2) cfi += filler;
  return cfi + "])";
}

std::unique_ptr<BookState> fullState(uint64_t id) {
  auto state = std::make_unique<BookState>();
  state->reset(id);
  std::strcpy(state->remoteUpdatedAt, "2026-12-17T15:47:33Z");
  state->remoteCfiHash = 0xFFFFFFFFu;
  state->refused = true;
  std::strcpy(state->refusedLocalCfi, maxCfi('d').c_str());
  std::strcpy(state->syncedCfi, maxCfi('a').c_str());
  std::strcpy(state->syncedLocalCfi, maxCfi('b').c_str());
  state->landPending = true;
  state->pending.present = true;
  std::strcpy(state->pending.cfi, maxCfi('c').c_str());
  state->pending.chapterIndex = 65535;
  state->pending.pagePositionInBook = 0.150298214;
  state->pending.percentage = 11.2557;
  state->pending.capturedEpoch = 1797522453;
  state->conflict = true;
  state->notFound = true;
  state->hasEditionFp = true;
  state->editionFp = EditionFingerprint{121, 0xFFFFFFFFu};
  state->lastPullEpoch = 1797522460;
  return state;
}

std::unique_ptr<BookState> simpleState(uint64_t id, const char* pendingCfi = nullptr, int64_t capturedEpoch = 0) {
  auto state = std::make_unique<BookState>();
  state->reset(id);
  std::strcpy(state->syncedCfi, kCfiA);
  std::strcpy(state->remoteUpdatedAt, "2026-12-17T15:47:33Z");
  if (pendingCfi) {
    state->pending.present = true;
    std::strcpy(state->pending.cfi, pendingCfi);
    state->pending.chapterIndex = 17;
    state->pending.pagePositionInBook = 0.5;
    state->pending.percentage = 50;
    state->pending.capturedEpoch = capturedEpoch;
  }
  return state;
}

void expectSameState(const BookState& a, const BookState& b) {
  EXPECT_EQ(a.bookId, b.bookId);
  EXPECT_STREQ(a.remoteUpdatedAt, b.remoteUpdatedAt);
  EXPECT_EQ(a.remoteCfiHash, b.remoteCfiHash);
  EXPECT_EQ(a.refused, b.refused);
  EXPECT_STREQ(a.refusedLocalCfi, b.refusedLocalCfi);
  EXPECT_STREQ(a.syncedCfi, b.syncedCfi);
  EXPECT_STREQ(a.syncedLocalCfi, b.syncedLocalCfi);
  EXPECT_EQ(a.landPending, b.landPending);
  EXPECT_EQ(a.pending.present, b.pending.present);
  EXPECT_STREQ(a.pending.cfi, b.pending.cfi);
  EXPECT_EQ(a.pending.chapterIndex, b.pending.chapterIndex);
  // ArduinoJson parses numbers with <= 7 significant digits as float (11.2557
  // reads back as 11.2557001...): fine for a percentage floored to 4 decimals.
  EXPECT_NEAR(a.pending.pagePositionInBook, b.pending.pagePositionInBook, 1e-6);
  EXPECT_NEAR(a.pending.percentage, b.pending.percentage, 1e-5);
  EXPECT_EQ(a.pending.capturedEpoch, b.pending.capturedEpoch);
  EXPECT_EQ(a.conflict, b.conflict);
  EXPECT_EQ(a.notFound, b.notFound);
  EXPECT_EQ(a.hasEditionFp, b.hasEditionFp);
  EXPECT_EQ(a.editionFp, b.editionFp);
  EXPECT_EQ(a.lastPullEpoch, b.lastPullEpoch);
}

std::vector<uint64_t> pendingIds(size_t capacity = 32) {
  std::vector<uint64_t> ids(capacity);
  ids.resize(bookstate::listPending(ids.data(), ids.size()));
  return ids;
}

class BookFusionBookState : public ::testing::Test {
 protected:
  void SetUp() override {
    Storage.reset();
    testlog::reset();
  }
};

}  // namespace

TEST_F(BookFusionBookState, PathAndDefaults) {
  char path[bookstate::kPathBufferSize];
  ASSERT_TRUE(bookstate::statePath(10000001, path, sizeof(path)));
  EXPECT_STREQ(path, "/.crosspoint/bookfusion/book_10000001.json");
  EXPECT_TRUE(bookstate::statePath(999999999999999ULL, path, sizeof(path)));
  EXPECT_FALSE(bookstate::statePath(0, path, sizeof(path)));
  EXPECT_FALSE(bookstate::statePath(1, path, 20));

  auto state = fullState(3);
  EXPECT_EQ(bookstate::load(77, *state), LoadStatus::Missing);
  auto defaults = std::make_unique<BookState>();
  defaults->reset(77);
  expectSameState(*state, *defaults);
  EXPECT_STREQ(bookstate::loadStatusName(LoadStatus::Corrupt), "corrupt");
}

TEST_F(BookFusionBookState, RoundTripsEveryFieldAtMaximumSize) {
  auto saved = fullState(10000001);
  ASSERT_TRUE(bookstate::save(*saved));
  EXPECT_TRUE(Storage.hasDir(kDir));
  const std::string text = Storage.get(pathOf(10000001));
  EXPECT_LT(text.size(), bookstate::kMaxStateFileBytes);
  EXPECT_NE(text.find("\"v\":1"), std::string::npos);
  EXPECT_NE(text.find("\"id\":\"10000001\""), std::string::npos);
  EXPECT_FALSE(Storage.has(pathOf(10000001) + ".tmp"));
  EXPECT_FALSE(Storage.has(pathOf(10000001) + ".bak"));

  auto loaded = std::make_unique<BookState>();
  ASSERT_EQ(bookstate::load(10000001, *loaded), LoadStatus::Loaded);
  expectSameState(*saved, *loaded);
  EXPECT_EQ(testlog::errorCount, 0u);
}

TEST_F(BookFusionBookState, MinimalStateStaysMinimal) {
  auto saved = std::make_unique<BookState>();
  saved->reset(42);
  ASSERT_TRUE(bookstate::save(*saved));
  EXPECT_EQ(Storage.get(pathOf(42)), R"j({"v":1,"id":"42"})j");
  EXPECT_FALSE(Storage.has(kIndex));  // no pending push: no index file needed
  auto loaded = fullState(1);
  ASSERT_EQ(bookstate::load(42, *loaded), LoadStatus::Loaded);
  expectSameState(*saved, *loaded);
}

TEST_F(BookFusionBookState, CorruptFilesLoadDefaultsAndAreReplaced) {
  const std::string oversized = R"j({"v":1,"id":"7","remoteUpdatedAt":")j" + std::string(5000, 'x') + "\"}";
  const char* bad[] = {
      "garbage",
      "",
      "[]",
      "{\"v\":1,\"id\":\"7\"",
      R"j({"v":2,"id":"7"})j",
      R"j({"id":"7"})j",
      R"j({"v":1,"id":"8"})j",
      R"j({"v":1})j",
      R"j({"v":1,"id":7.5})j",
      R"j({"v":1,"id":"7","syncedCfi":"not a cfi"})j",
      R"j({"v":1,"id":"7","syncedCfi":12})j",
      R"j({"v":1,"id":"7","remoteUpdatedAt":"0123456789012345678901234567890123456789"})j",
      R"j({"v":1,"id":"7","pending":{"chapterIndex":1,"ppib":0.1,"percentage":1}})j",
      R"j({"v":1,"id":"7","pending":{"cfi":"epubcfi(/6/2)","chapterIndex":1,"ppib":2,"percentage":1}})j",
      R"j({"v":1,"id":"7","pending":{"cfi":"epubcfi(/6/2)","chapterIndex":70000,"ppib":0,"percentage":1}})j",
      R"j({"v":1,"id":"7","pending":{"cfi":"epubcfi(/6/2)","chapterIndex":1,"ppib":0,"percentage":101}})j",
      R"j({"v":1,"id":"7","pending":"yes"})j",
      R"j({"v":1,"id":"7","conflict":"yes"})j",
      R"j({"v":1,"id":"7","lastPullEpoch":-1})j",
      R"j({"v":1,"id":"7","editionFp":{"itemrefs":121}})j",
      // A refusal needs the refused-at page and the refused write's updated_at.
      R"j({"v":1,"id":"7","remoteUpdatedAt":"2026-12-17T15:47:33Z","refused":true})j",
      R"j({"v":1,"id":"7","refused":true,"refusedLocalCfi":"epubcfi(/6/2)"})j",
      R"j({"v":1,"id":"7","remoteUpdatedAt":"2026-12-17T15:47:33Z","refused":true,"refusedLocalCfi":"page 2"})j",
      R"j({"v":1,"id":"7","refused":"yes"})j",
      R"j({"v":1,"id":"7","remoteCfiHash":-1})j",
      R"j({"v":1,"id":"7","remoteCfiHash":4294967296})j",
      R"j({"v":1,"id":"7","remoteCfiHash":"12"})j",
      oversized.c_str(),
  };
  for (const char* content : bad) {
    Storage.reset();
    Storage.put(pathOf(7), content);
    auto state = fullState(1);
    EXPECT_EQ(bookstate::load(7, *state), LoadStatus::Corrupt) << content;
    EXPECT_EQ(state->bookId, 7u);
    EXPECT_STREQ(state->syncedCfi, "") << content;
    EXPECT_FALSE(state->pending.present) << content;

    // The next save replaces the corrupt file.
    std::strcpy(state->syncedCfi, kCfiA);
    ASSERT_TRUE(bookstate::save(*state)) << content;
    auto reloaded = std::make_unique<BookState>();
    ASSERT_EQ(bookstate::load(7, *reloaded), LoadStatus::Loaded) << content;
    EXPECT_STREQ(reloaded->syncedCfi, kCfiA);
  }
}

TEST_F(BookFusionBookState, LandPendingIsOptional) {
  // Absent (every state file written before it existed): false.
  Storage.put(pathOf(8), R"j({"v":1,"id":"8","syncedCfi":"epubcfi(/6/2!/4)"})j");
  auto state = fullState(1);
  ASSERT_EQ(bookstate::load(8, *state), LoadStatus::Loaded);
  EXPECT_FALSE(state->landPending);

  // Written only while set, read back.
  state->landPending = true;
  ASSERT_TRUE(bookstate::save(*state));
  EXPECT_NE(Storage.get(pathOf(8)).find("\"landPending\":true"), std::string::npos);
  auto loaded = std::make_unique<BookState>();
  ASSERT_EQ(bookstate::load(8, *loaded), LoadStatus::Loaded);
  EXPECT_TRUE(loaded->landPending);
  loaded->landPending = false;
  ASSERT_TRUE(bookstate::save(*loaded));
  EXPECT_EQ(Storage.get(pathOf(8)).find("landPending"), std::string::npos);

  // Not a boolean: corrupt, like every other field.
  Storage.put(pathOf(8), R"j({"v":1,"id":"8","landPending":1})j");
  EXPECT_EQ(bookstate::load(8, *state), LoadStatus::Corrupt);
  EXPECT_FALSE(state->landPending);
}

TEST_F(BookFusionBookState, ToleratesUnknownFields) {
  Storage.put(pathOf(9), R"j({"v":1,"id":9,"future":{"a":[1,2]},"syncedCfi":"epubcfi(/6/2!/4)","notFound":true})j");
  auto state = std::make_unique<BookState>();
  ASSERT_EQ(bookstate::load(9, *state), LoadStatus::Loaded);
  EXPECT_STREQ(state->syncedCfi, "epubcfi(/6/2!/4)");
  EXPECT_TRUE(state->notFound);
}

TEST_F(BookFusionBookState, RecoversInterruptedWrites) {
  auto before = simpleState(5, kCfiB);
  ASSERT_TRUE(bookstate::save(*before));
  const std::string previous = Storage.get(pathOf(5));

  // Crash after "path -> path.bak" but before "path.tmp -> path".
  Storage.reset();
  Storage.put(pathOf(5) + ".bak", previous);
  Storage.put(pathOf(5) + ".tmp", R"j({"v":1,"id":"5","syncedCfi":"epubcfi(/6/99)"})j");
  auto state = std::make_unique<BookState>();
  ASSERT_EQ(bookstate::load(5, *state), LoadStatus::Loaded);
  expectSameState(*before, *state);
  EXPECT_FALSE(Storage.has(pathOf(5) + ".bak"));

  // First save interrupted after writing a complete temporary file.
  Storage.reset();
  Storage.put(pathOf(5) + ".tmp", previous);
  ASSERT_EQ(bookstate::load(5, *state), LoadStatus::Loaded);
  expectSameState(*before, *state);
  EXPECT_TRUE(Storage.has(pathOf(5)));

  // A torn temporary file is discarded: no state.
  Storage.reset();
  Storage.put(pathOf(5) + ".tmp", previous.substr(0, previous.size() / 2));
  EXPECT_EQ(bookstate::load(5, *state), LoadStatus::Missing);
  EXPECT_FALSE(Storage.has(pathOf(5) + ".tmp"));
}

TEST_F(BookFusionBookState, UnrecoverableFilesAreUnavailableNotCorrupt) {
  auto before = simpleState(5, kCfiB);
  ASSERT_TRUE(bookstate::save(*before));
  const std::string previous = Storage.get(pathOf(5));
  Storage.reset();
  Storage.put(pathOf(5) + ".bak", previous);

  Storage.failNextRenameFrom(pathOf(5) + ".bak");  // the backup cannot be restored right now
  auto state = fullState(1);
  EXPECT_EQ(bookstate::load(5, *state), LoadStatus::Unavailable);
  EXPECT_EQ(state->bookId, 5u);
  EXPECT_FALSE(state->pending.present);
  EXPECT_TRUE(Storage.has(pathOf(5) + ".bak"));  // nothing was thrown away
  EXPECT_STREQ(bookstate::loadStatusName(LoadStatus::Unavailable), "unavailable");

  ASSERT_EQ(bookstate::load(5, *state), LoadStatus::Loaded);  // the next attempt recovers it
  expectSameState(*before, *state);

  // An unrecoverable pending index is never rewritten from a partial read:
  // it is derived data, rebuilt from the state files (review F3).
  Storage.reset();
  ASSERT_TRUE(bookstate::save(*simpleState(4, kCfiB)));
  ASSERT_TRUE(Storage.rename(kIndex, (std::string(kIndex) + ".bak").c_str()));  // crash mid-publish
  Storage.failNextRenameFrom(std::string(kIndex) + ".bak");
  ASSERT_TRUE(bookstate::save(*simpleState(6, kCfiB)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{6, 4}));
  EXPECT_FALSE(Storage.has(std::string(kIndex) + ".bak"));
}

TEST_F(BookFusionBookState, FailedWritesKeepThePreviousState) {
  auto first = simpleState(6);
  ASSERT_TRUE(bookstate::save(*first));
  const std::string previous = Storage.get(pathOf(6));
  auto second = simpleState(6);
  std::strcpy(second->syncedCfi, kCfiB);

  struct Fault {
    const char* name;
    void (*inject)();
  };
  const Fault faults[] = {
      {"publish rename fails", [] { Storage.failNextRenameTo(pathOf(6)); }},
      {"backup rename fails", [] { Storage.failNextRenameFrom(pathOf(6)); }},
      {"sync fails", [] { Storage.failSync = true; }},
      {"short write", [] { Storage.shortWrite = true; }},
      {"open fails", [] { Storage.failOpenForWrite = true; }},
  };
  for (const Fault& fault : faults) {
    fault.inject();
    testlog::reset();
    EXPECT_FALSE(bookstate::save(*second)) << fault.name;
    EXPECT_GT(testlog::errorCount, 0u) << fault.name;
    Storage.failSync = Storage.shortWrite = Storage.failOpenForWrite = false;
    EXPECT_EQ(Storage.get(pathOf(6)), previous) << fault.name;
    EXPECT_FALSE(Storage.has(pathOf(6) + ".bak")) << fault.name;
    // A torn temporary may stay behind; it never shadows the published file.
    auto loaded = std::make_unique<BookState>();
    ASSERT_EQ(bookstate::load(6, *loaded), LoadStatus::Loaded) << fault.name;
    EXPECT_STREQ(loaded->syncedCfi, kCfiA) << fault.name;
  }
  ASSERT_TRUE(bookstate::save(*second));
  EXPECT_FALSE(Storage.has(pathOf(6) + ".tmp"));
  EXPECT_FALSE(Storage.has(pathOf(6) + ".bak"));
  auto loaded = std::make_unique<BookState>();
  ASSERT_EQ(bookstate::load(6, *loaded), LoadStatus::Loaded);
  EXPECT_STREQ(loaded->syncedCfi, kCfiB);
}

TEST_F(BookFusionBookState, PendingIndexFollowsSaves) {
  ASSERT_TRUE(bookstate::save(*simpleState(1, kCfiB)));
  ASSERT_TRUE(bookstate::save(*simpleState(2, kCfiB)));
  ASSERT_TRUE(bookstate::save(*simpleState(3, kCfiB)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{3, 2, 1}));

  const size_t writes = Storage.writeOpens;
  ASSERT_TRUE(bookstate::save(*simpleState(3, kCfiA)));  // already first: index untouched
  EXPECT_EQ(Storage.writeOpens, writes + 1);
  ASSERT_TRUE(bookstate::save(*simpleState(2, kCfiA)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2, 3, 1}));

  ASSERT_TRUE(bookstate::save(*simpleState(3)));  // push delivered
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2, 1}));
  ASSERT_TRUE(bookstate::erase(1));
  EXPECT_FALSE(Storage.has(pathOf(1)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2}));
  EXPECT_EQ(pendingIds(0).size(), 0u);

  uint64_t one = 0;
  EXPECT_EQ(bookstate::listPending(&one, 1), 1u);
  EXPECT_EQ(one, 2u);
  EXPECT_EQ(bookstate::listPending(nullptr, 4), 0u);
}

TEST_F(BookFusionBookState, PendingIndexIsBounded) {
  for (uint64_t id = 1; id <= 20; ++id) ASSERT_TRUE(bookstate::save(*simpleState(id, kCfiB)));
  const std::vector<uint64_t> ids = pendingIds();
  ASSERT_EQ(ids.size(), bookstate::kMaxPendingIndex);
  EXPECT_EQ(ids.front(), 20u);
  EXPECT_EQ(ids.back(), 5u);
}

TEST_F(BookFusionBookState, PendingIndexSurvivesBadContent) {
  Storage.put(kIndex, R"j({"v":1,"ids":["5","5","x","0",7,-1,"18446744073709551616"]})j");
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{5, 7}));
  Storage.put(kIndex, "garbage");
  EXPECT_TRUE(pendingIds().empty());  // rebuilt: no state files
  ASSERT_TRUE(bookstate::save(*simpleState(9, kCfiB)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{9}));
}

// ---- review F3: the index is derived data and is rebuilt, never trusted blindly ----

// F3a: an orphan temporary that is not JSON used to make every save() fail
// after writing the state anyway (a push on disk the index never lists).
TEST_F(BookFusionBookState, UnrecoverableIndexIsRebuilt) {
  ASSERT_TRUE(bookstate::save(*simpleState(1, kCfiB, 100)));
  Storage.remove(kIndex);
  Storage.put(std::string(kIndex) + ".tmp", "\x01\x02garbage");
  ASSERT_TRUE(bookstate::save(*simpleState(2, kCfiB, 50)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2, 1}));
  EXPECT_FALSE(Storage.has(std::string(kIndex) + ".tmp"));
  ASSERT_TRUE(bookstate::save(*simpleState(3, kCfiB)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{3, 2, 1}));

  // Found by listPending() first (sleep delivery): repaired there too.
  Storage.remove(kIndex);
  Storage.put(std::string(kIndex) + ".tmp", "\x01\x02garbage");
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{1, 2, 3}));  // by capture time
  EXPECT_FALSE(Storage.has(std::string(kIndex) + ".tmp"));
  EXPECT_TRUE(Storage.has(kIndex));
}

// F3b: a corrupt index used to be replaced by the saving book alone.
TEST_F(BookFusionBookState, CorruptIndexIsRebuiltFromTheStates) {
  ASSERT_TRUE(bookstate::save(*simpleState(1, kCfiB, 100)));
  ASSERT_TRUE(bookstate::save(*simpleState(2, kCfiB, 200)));
  ASSERT_TRUE(bookstate::save(*simpleState(4)));                              // nothing pending: never listed
  Storage.put(pathOf(5), "garbage");                                          // unreadable state: skipped
  Storage.put(std::string(kDir) + "/book_007.json", Storage.get(pathOf(1)));  // not a name we write
  Storage.put(pathOf(8) + ".bak", Storage.get(pathOf(1)));
  Storage.put(std::string(kDir) + "/notes.json", "{}");
  Storage.mkdir((std::string(kDir) + "/book_9.json").c_str());
  Storage.put(kIndex, R"j({"v":1,"ids":["1","2")j");  // truncated in place
  ASSERT_TRUE(bookstate::save(*simpleState(3, kCfiB, 150)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{3, 2, 1}));

  Storage.put(kIndex, "[]");
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2, 3, 1}));
  // Removing a book from a corrupt index also rebuilds it.
  Storage.put(kIndex, "{");
  ASSERT_TRUE(bookstate::save(*simpleState(2)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{3, 1}));
  EXPECT_FALSE(Storage.has(pathOf(8)));  // the scan only reads, never recovers other names
}

TEST_F(BookFusionBookState, RebuildFailureSavesNothing) {
  ASSERT_TRUE(bookstate::save(*simpleState(1, kCfiB, 100)));
  Storage.put(kIndex, "garbage");
  Storage.failListingAfter = 0;
  testlog::reset();
  EXPECT_FALSE(bookstate::save(*simpleState(2, kCfiB)));
  EXPECT_FALSE(Storage.has(pathOf(2)));  // never a push on disk that the index misses
  EXPECT_GT(testlog::errorCount, 0u);
  EXPECT_TRUE(pendingIds().empty());  // listing fails: nothing to deliver now
  Storage.failListingAfter = SIZE_MAX;
  ASSERT_TRUE(bookstate::save(*simpleState(2, kCfiB, 200)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2, 1}));
}

// A deliverable push is written only once the index lists it.
TEST_F(BookFusionBookState, StateIsNotSavedWhenIndexingFails) {
  ASSERT_TRUE(bookstate::save(*simpleState(1, kCfiB)));
  const std::string first = Storage.get(pathOf(1));

  Storage.failNextRenameTo(kIndex);
  testlog::reset();
  EXPECT_FALSE(bookstate::save(*simpleState(2, kCfiB)));
  EXPECT_GT(testlog::errorCount, 0u);
  EXPECT_FALSE(Storage.has(pathOf(2)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{1}));
  ASSERT_TRUE(bookstate::save(*simpleState(2, kCfiB)));  // the next capture retries
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2, 1}));

  // An existing state keeps its previous (indexed) content.
  Storage.failNextRenameTo(kIndex);
  EXPECT_FALSE(bookstate::save(*simpleState(1, kCfiA)));  // must move to the front
  EXPECT_EQ(Storage.get(pathOf(1)), first);
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2, 1}));
}

// F2: a book whose id is gone (notFound) leaves the index; its push stays on
// disk for a manual sync.
TEST_F(BookFusionBookState, GoneBooksLeaveThePendingIndex) {
  ASSERT_TRUE(bookstate::save(*simpleState(1, kCfiB, 100)));
  auto gone = simpleState(2, kCfiB, 200);
  ASSERT_TRUE(bookstate::save(*gone));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2, 1}));
  gone->notFound = true;
  ASSERT_TRUE(bookstate::save(*gone));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{1}));
  auto loaded = std::make_unique<BookState>();
  ASSERT_EQ(bookstate::load(2, *loaded), LoadStatus::Loaded);
  EXPECT_TRUE(loaded->notFound);
  EXPECT_TRUE(loaded->pending.present);
  Storage.put(kIndex, "garbage");  // nor does a rebuild bring it back
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{1}));
  gone->notFound = false;  // a 2xx (manual sync) brings it back
  ASSERT_TRUE(bookstate::save(*gone));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{2, 1}));
}

TEST_F(BookFusionBookState, WipeAllRemovesEverything) {
  ASSERT_TRUE(bookstate::save(*simpleState(1, kCfiB)));
  ASSERT_TRUE(linklog::recordAttempt(linklog::pathHash("/a.epub"), 1000));
  Storage.put("/.crosspoint/bookfusion.json", "{}");  // the account store is not ours to delete
  ASSERT_TRUE(bookstate::wipeAll());
  EXPECT_FALSE(Storage.hasDir(kDir));
  EXPECT_TRUE(Storage.filesUnder(kDir).empty());
  EXPECT_TRUE(Storage.has("/.crosspoint/bookfusion.json"));
  auto state = std::make_unique<BookState>();
  EXPECT_EQ(bookstate::load(1, *state), LoadStatus::Missing);
  EXPECT_TRUE(pendingIds().empty());
  EXPECT_TRUE(bookstate::wipeAll());
}

TEST_F(BookFusionBookState, LinkLogBacksOffForADay) {
  EXPECT_EQ(linklog::pathHash(""), 2166136261u);
  const uint32_t a = linklog::pathHash("/Books/Проба.epub");
  const uint32_t b = linklog::pathHash("/Books/Тест.epub");
  EXPECT_NE(a, b);
  EXPECT_EQ(a, linklog::pathHash("/Books/Проба.epub"));

  EXPECT_TRUE(linklog::shouldAttempt(a, 1000));
  ASSERT_TRUE(linklog::recordAttempt(a, 1000));
  EXPECT_FALSE(linklog::shouldAttempt(a, 1000));
  EXPECT_FALSE(linklog::shouldAttempt(a, 1000 + linklog::kRetryAfterSeconds - 1));
  EXPECT_TRUE(linklog::shouldAttempt(a, 1000 + linklog::kRetryAfterSeconds));
  EXPECT_FALSE(linklog::shouldAttempt(a, 0));   // unknown clock: blocked
  EXPECT_TRUE(linklog::shouldAttempt(a, 500));  // clock went backwards
  EXPECT_TRUE(linklog::shouldAttempt(b, 1000));

  ASSERT_TRUE(linklog::recordAttempt(a, 5000));  // re-record moves the window
  EXPECT_FALSE(linklog::shouldAttempt(a, 1000 + linklog::kRetryAfterSeconds));
  ASSERT_TRUE(linklog::forget(a));
  EXPECT_TRUE(linklog::shouldAttempt(a, 5001));
  ASSERT_TRUE(linklog::forget(a));  // absent: no-op

  ASSERT_TRUE(linklog::recordAttempt(b, 0));  // attempted without a clock
  EXPECT_FALSE(linklog::shouldAttempt(b, 0));
  EXPECT_TRUE(linklog::shouldAttempt(b, 2000));
}

TEST_F(BookFusionBookState, LinkLogIsBoundedAndRecoversFromCorruption) {
  for (uint32_t i = 0; i < linklog::kMaxEntries + 6; ++i) ASSERT_TRUE(linklog::recordAttempt(i + 1, 1000 + i));
  EXPECT_LT(Storage.get(kLinkLog).size(), bookstate::kMaxStateFileBytes);
  for (uint32_t i = 0; i < 6; ++i) EXPECT_TRUE(linklog::shouldAttempt(i + 1, 1100)) << i;  // evicted
  for (uint32_t i = 6; i < linklog::kMaxEntries + 6; ++i) EXPECT_FALSE(linklog::shouldAttempt(i + 1, 1100)) << i;

  Storage.put(kLinkLog, "{broken");
  EXPECT_TRUE(linklog::shouldAttempt(7, 1100));
  ASSERT_TRUE(linklog::recordAttempt(7, 1100));
  EXPECT_FALSE(linklog::shouldAttempt(7, 1101));
}

// Review S2: deliveries take only the first ids of pending.json. A push that a
// delivery kept (Conflict, RetryLater, Rejected) goes to the back, so a few
// stuck books cannot hide the older pushes behind them for ever.
TEST_F(BookFusionBookState, KeptPushesRotateToTheBack) {
  for (uint64_t id = 1; id <= 5; ++id) ASSERT_TRUE(bookstate::save(*simpleState(id, kCfiB)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{5, 4, 3, 2, 1}));
  uint64_t batch[4] = {};
  ASSERT_EQ(bookstate::listPending(batch, 4), 4u);
  EXPECT_EQ(std::vector<uint64_t>(batch, batch + 4), (std::vector<uint64_t>{5, 4, 3, 2}));
  // The delivery attempted 5, 4, 3 and 2, and every push stayed pending.
  for (const uint64_t id : batch) {
    ASSERT_TRUE(bookstate::save(*simpleState(id, kCfiB), bookstate::PendingOrder::Back));
  }
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{1, 5, 4, 3, 2}));
  ASSERT_EQ(bookstate::listPending(batch, 4), 4u);
  EXPECT_EQ(batch[0], 1u);

  // Already last: the index is not rewritten.
  const size_t writes = Storage.writeOpens;
  ASSERT_TRUE(bookstate::save(*simpleState(2, kCfiA), bookstate::PendingOrder::Back));
  EXPECT_EQ(Storage.writeOpens, writes + 1);
  // A new capture still goes to the front; a delivered push leaves the index.
  ASSERT_TRUE(bookstate::save(*simpleState(3, kCfiA)));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{3, 1, 5, 4, 2}));
  ASSERT_TRUE(bookstate::save(*simpleState(5), bookstate::PendingOrder::Back));
  EXPECT_EQ(pendingIds(), (std::vector<uint64_t>{3, 1, 4, 2}));
}

TEST_F(BookFusionBookState, KeptPushStaysIndexedInAFullIndex) {
  for (uint64_t id = 1; id <= bookstate::kMaxPendingIndex; ++id) {
    ASSERT_TRUE(bookstate::save(*simpleState(id, kCfiB)));
  }
  ASSERT_TRUE(bookstate::save(*simpleState(bookstate::kMaxPendingIndex, kCfiB), bookstate::PendingOrder::Back));
  const std::vector<uint64_t> ids = pendingIds();
  ASSERT_EQ(ids.size(), bookstate::kMaxPendingIndex);
  EXPECT_EQ(ids.back(), bookstate::kMaxPendingIndex);
  EXPECT_EQ(ids.front(), bookstate::kMaxPendingIndex - 1);
}
