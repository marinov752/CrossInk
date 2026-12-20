// The highlight map as a file: what may be done with a map that cannot be read (crafted data, no user data).
//
// Notes typed on the device, pending deletions and the pairs live only in b<bookId>.map. These tests pin the
// rules that keep that file from being replaced by an empty one (review 2026-12-20, task 3).

#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "BfhlList.h"
#include "BfhlMap.h"

using namespace bookfusion::hl;

namespace {

constexpr size_t kVersionAt = 4;      // after the 4 magic bytes
constexpr size_t kHeaderBytes = 44;   // magic .. suspiciousMissing
constexpr size_t kEntryStateAt = 44;  // within an entry: after fp, 8 x u32, chapter, flags

Map sample() {
  Map map;
  map.header.accountId = 5;
  map.header.bookId = 11;
  map.header.generation = 3;
  MapEntry e;
  e.localFp = 0x1122334455667788ull;
  e.remoteId = 42;
  e.state = PairState::Paired;
  e.baseNote = 7;
  map.entries.push_back(e);
  map.setNote(map.entries[0], "a note that exists only in this file");
  return map;
}

std::string blobOf(const Map& map) {
  std::string blob;
  EXPECT_TRUE(map.encode(blob));
  return blob;
}

MapDecode readInto(Map& out, const std::string& blob) {
  return out.read(reinterpret_cast<const uint8_t*>(blob.data()), blob.size());
}

// A stored copy: the payload followed by its checksum, as the firmware writes it. The checksum here is a
// plain sum; the firmware passes its own.
uint32_t sumOf(const void* data, const size_t length, uint32_t running) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < length; ++i) running = running * 31u + bytes[i];
  return running;
}

std::string storedCopy(const std::string& payload) {
  const uint32_t sum = sumOf(payload.data(), payload.size(), 0);
  std::string file = payload;
  file.append(reinterpret_cast<const char*>(&sum), sizeof(sum));
  return file;
}

// A card that stops answering after `goodBytes` bytes: the read comes back short.
class FailingSource final : public ByteSource {
 public:
  FailingSource(const std::string& file, const size_t goodBytes) : file_(file), good_(goodBytes) {}
  size_t read(uint8_t* buffer, const size_t size) override {
    const size_t left = good_ > at_ ? good_ - at_ : 0;
    const size_t n = size < left ? size : left;
    std::memcpy(buffer, file_.data() + at_, n);
    at_ += n;
    return n;
  }
  bool seek(const uint32_t offset) override {
    at_ = offset;
    return true;
  }

 private:
  const std::string& file_;
  size_t good_;
  size_t at_ = 0;
};

StoredCopy check(const std::string& file, const size_t goodBytes) {
  FailingSource source(file, goodBytes);
  return checkStoredCopy(source, file.size(), &sumOf);
}

}  // namespace

TEST(BfhlMapFile, RoundTripsAndReportsOk) {
  const std::string blob = blobOf(sample());
  Map back;
  ASSERT_EQ(readInto(back, blob), MapDecode::Ok);
  ASSERT_EQ(back.entries.size(), 1u);
  EXPECT_EQ(back.noteOf(back.entries[0]), "a note that exists only in this file");
  EXPECT_EQ(back.header.generation, 3u);
  EXPECT_TRUE(back.decode(reinterpret_cast<const uint8_t*>(blob.data()), blob.size()));
}

// A map written by a later firmware (after a downgrade) is not damage: it must be left exactly as it is.
TEST(BfhlMapFile, AnotherFormatVersionIsUnsupportedNotCorrupt) {
  std::string blob = blobOf(sample());
  blob[kVersionAt] = 2;
  Map back;
  EXPECT_EQ(readInto(back, blob), MapDecode::Unsupported);
  EXPECT_TRUE(back.entries.empty());
  blob = blobOf(sample());
  blob[kVersionAt] = 0;
  EXPECT_EQ(readInto(back, blob), MapDecode::Unsupported);
  blob = blobOf(sample());
  blob[3] = '2';  // "BFH2": a later layout under the same family of magic
  EXPECT_EQ(readInto(back, blob), MapDecode::Unsupported);
}

// The state and flag lists are append-only: a value this firmware does not know was written by a later one.
TEST(BfhlMapFile, AnUnknownPairStateIsUnsupportedNotCorrupt) {
  std::string blob = blobOf(sample());
  ASSERT_GT(blob.size(), kHeaderBytes + kEntryStateAt);
  ASSERT_EQ(static_cast<uint8_t>(blob[kHeaderBytes + kEntryStateAt]), static_cast<uint8_t>(PairState::Paired));
  blob[kHeaderBytes + kEntryStateAt] = 7;
  Map back;
  EXPECT_EQ(readInto(back, blob), MapDecode::Unsupported);
  EXPECT_TRUE(back.entries.empty());
}

TEST(BfhlMapFile, DamagedBytesAreCorrupt) {
  const std::string good = blobOf(sample());
  Map back;
  EXPECT_EQ(readInto(back, good.substr(0, good.size() - 5)), MapDecode::Corrupt);  // cut short
  EXPECT_EQ(readInto(back, good + "x"), MapDecode::Corrupt);                       // trailing bytes
  EXPECT_EQ(readInto(back, std::string(64, '\0')), MapDecode::Corrupt);            // not a map
  EXPECT_EQ(readInto(back, std::string()), MapDecode::Corrupt);
  EXPECT_EQ(readInto(back, "BF"), MapDecode::Corrupt);
  EXPECT_TRUE(back.entries.empty());
}

// Tripwire for the next format change: the firmware in the field writes version 1. A new version must keep
// reading version 1 files (convert them); it must never treat them as unreadable or start the books over.
TEST(BfhlMapFile, TheFormatVersionInTheFieldIsOne) {
  const std::string blob = blobOf(sample());
  ASSERT_GT(blob.size(), kVersionAt);
  EXPECT_EQ(std::memcmp(blob.data(), "BFH1", 4), 0);
  EXPECT_EQ(static_cast<uint8_t>(blob[kVersionAt]), 1)
      << "Map format changed: add a reader for version 1 files before changing kVersion.";
}

TEST(BfhlMapFile, OnlyAMissingMapOrAnotherAccountsMapStartsOver) {
  MapHeader mine;
  mine.accountId = 5;
  mine.bookId = 11;
  EXPECT_EQ(mapOpenPolicy(MapFile::Loaded, mine, 5, 11), MapOpen::Use);
  EXPECT_EQ(mapOpenPolicy(MapFile::Missing, MapHeader{}, 5, 11), MapOpen::StartOver);
  // Another account signed in: its pairs are not this account's (the documented start-over).
  EXPECT_EQ(mapOpenPolicy(MapFile::Loaded, mine, 6, 11), MapOpen::StartOver);
  // A read that failed for now (no memory, a read error on a file whose checksum held): do nothing.
  EXPECT_EQ(mapOpenPolicy(MapFile::Unavailable, MapHeader{}, 5, 11), MapOpen::Refuse);
  // Written by a later firmware: left in place, never overwritten, never renamed.
  EXPECT_EQ(mapOpenPolicy(MapFile::Unsupported, MapHeader{}, 5, 11), MapOpen::Refuse);
  // Damaged (checksum of the file and of its backup failed, or the content does not parse): kept aside.
  EXPECT_EQ(mapOpenPolicy(MapFile::Damaged, MapHeader{}, 5, 11), MapOpen::SetAside);
  // A readable map of another book under this book's name is not this book's state either.
  EXPECT_EQ(mapOpenPolicy(MapFile::Loaded, mine, 5, 12), MapOpen::SetAside);
}

// No outcome other than Use and StartOver hands the caller a map it may save.
TEST(BfhlMapFile, AnUnreadableMapIsNeverWritable) {
  for (const MapFile file : {MapFile::Unavailable, MapFile::Damaged, MapFile::Unsupported}) {
    const MapOpen open = mapOpenPolicy(file, MapHeader{}, 5, 11);
    EXPECT_FALSE(mapWritable(open)) << static_cast<int>(file);
  }
  EXPECT_TRUE(mapWritable(MapOpen::Use));
  EXPECT_TRUE(mapWritable(MapOpen::StartOver));
  EXPECT_FALSE(mapWritable(MapOpen::SetAside));
  EXPECT_FALSE(mapWritable(MapOpen::Refuse));
}

// Review finding (2026-12-20, second pass): a read that fails while the file is checked is not damage. Only a
// copy that was read to its last byte and whose checksum does not match is.
TEST(BfhlMapFile, AReadErrorWhileCheckingACopyIsNotDamage) {
  const std::string file = storedCopy(std::string(700, 'm') + blobOf(sample()));
  EXPECT_EQ(check(file, file.size()), StoredCopy::Good);
  for (const size_t good : {size_t{0}, size_t{1}, size_t{127}, size_t{128}, size_t{300}, file.size() - 5,
                            file.size() - 4, file.size() - 1}) {
    EXPECT_EQ(check(file, good), StoredCopy::Unreadable) << good;
  }
  std::string flipped = file;
  flipped[40] = static_cast<char>(flipped[40] ^ 0x01);
  EXPECT_EQ(check(flipped, flipped.size()), StoredCopy::Corrupt);
  flipped = file;
  flipped.back() = static_cast<char>(flipped.back() ^ 0x80);
  EXPECT_EQ(check(flipped, flipped.size()), StoredCopy::Corrupt);
  // Too short to hold a checksum: a torn file, whatever the read says.
  EXPECT_EQ(check(std::string("abc"), 3), StoredCopy::Corrupt);
  EXPECT_EQ(check(std::string(), 0), StoredCopy::Corrupt);
  // A payload of no bytes with its checksum is a valid (empty) copy.
  EXPECT_EQ(check(storedCopy(std::string()), 4), StoredCopy::Good);
}

// What a map that could not be opened is, from its copies (the file, its backup, its temp file). It is damaged,
// and so may be moved aside, only when every copy on the card was read in full and failed its checksum.
TEST(BfhlMapFile, AMapIsDamagedOnlyWhenEveryCopyWasReadAndFailedItsChecksum) {
  using C = StoredCopy;
  EXPECT_EQ(unopenedMapFile(C::Corrupt, C::Absent, C::Absent), MapFile::Damaged);
  EXPECT_EQ(unopenedMapFile(C::Corrupt, C::Corrupt, C::Absent), MapFile::Damaged);
  EXPECT_EQ(unopenedMapFile(C::Corrupt, C::Corrupt, C::Corrupt), MapFile::Damaged);
  EXPECT_EQ(unopenedMapFile(C::Absent, C::Corrupt, C::Absent), MapFile::Damaged);
  EXPECT_EQ(unopenedMapFile(C::Absent, C::Absent, C::Corrupt), MapFile::Damaged);
  const C all[] = {C::Absent, C::Unreadable, C::Corrupt, C::Good};
  for (const C file : all) {
    for (const C backup : all) {
      for (const C temp : all) {
        const MapFile result = unopenedMapFile(file, backup, temp);
        const bool unread = file == C::Unreadable || backup == C::Unreadable || temp == C::Unreadable;
        // A good copy that the open did not get a moment ago: that open hit a read error.
        const bool good = file == C::Good || backup == C::Good || temp == C::Good;
        const bool none = file == C::Absent && backup == C::Absent && temp == C::Absent;
        if (unread || good || none) {
          EXPECT_EQ(result, MapFile::Unavailable)
              << static_cast<int>(file) << static_cast<int>(backup) << static_cast<int>(temp);
          EXPECT_EQ(mapOpenPolicy(result, MapHeader{}, 5, 11), MapOpen::Refuse);
        } else {
          EXPECT_EQ(result, MapFile::Damaged);
        }
        // Never "missing": the open saw a file, so nothing here may start a new map.
        EXPECT_NE(result, MapFile::Missing);
        EXPECT_NE(result, MapFile::Loaded);
      }
    }
  }
}

// M3 check at the end of a sliced reconcile: its result is saved only over the very file it started from.
TEST(BfhlMapFile, AReconcileResultIsSavedOnlyOverTheFileItStartedFrom) {
  MapHeader disk;
  disk.accountId = 5;
  disk.generation = 3;
  EXPECT_TRUE(mapStillCurrent(MapFile::Loaded, 3, 5, MapFile::Loaded, disk));
  disk.generation = 4;  // a note was edited, or a push result applied, meanwhile
  EXPECT_FALSE(mapStillCurrent(MapFile::Loaded, 3, 5, MapFile::Loaded, disk));
  disk.generation = 3;
  disk.accountId = 6;
  EXPECT_FALSE(mapStillCurrent(MapFile::Loaded, 3, 5, MapFile::Loaded, disk));
  disk.accountId = 5;
  // The second read failed: it used to count as "unchanged" and the stale result was saved.
  EXPECT_FALSE(mapStillCurrent(MapFile::Loaded, 3, 5, MapFile::Unavailable, MapHeader{}));
  EXPECT_FALSE(mapStillCurrent(MapFile::Loaded, 3, 5, MapFile::Damaged, MapHeader{}));
  EXPECT_FALSE(mapStillCurrent(MapFile::Loaded, 3, 5, MapFile::Unsupported, MapHeader{}));
  EXPECT_FALSE(mapStillCurrent(MapFile::Loaded, 3, 5, MapFile::Missing, MapHeader{}));
  // Started without a file: still none.
  EXPECT_TRUE(mapStillCurrent(MapFile::Missing, 0, 0, MapFile::Missing, MapHeader{}));
  disk.generation = 0;  // a first note saved meanwhile created the file (generation 0 must not pass)
  EXPECT_FALSE(mapStillCurrent(MapFile::Missing, 0, 0, MapFile::Loaded, disk));
  EXPECT_FALSE(mapStillCurrent(MapFile::Missing, 0, 0, MapFile::Unavailable, MapHeader{}));
  // A reconcile never starts from an unreadable file.
  EXPECT_FALSE(mapStillCurrent(MapFile::Unavailable, 0, 0, MapFile::Unavailable, MapHeader{}));
  EXPECT_FALSE(mapStillCurrent(MapFile::Damaged, 0, 0, MapFile::Missing, MapHeader{}));
}

// ---- pending.bin (A-M3) ------------------------------------------------------------------------------------

namespace {
std::vector<uint64_t> decoded(const std::string& bytes, bool* ok = nullptr) {
  std::vector<uint64_t> out;
  const bool good = decodePending(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), out);
  if (ok) *ok = good;
  return out;
}
}  // namespace

// The list never drops a book to make room: with the old limit of 64 the 65th book pushed the oldest one out,
// and that book's notes and highlights were then never sent.
TEST(BfhlPending, NothingIsEvicted) {
  std::vector<uint64_t> ids;
  for (uint64_t id = 1; id <= 300; ++id) EXPECT_TRUE(pendingAdd(ids, id * 1000));
  ASSERT_EQ(ids.size(), 300u);
  EXPECT_EQ(ids.front(), 1000u);  // the oldest is still there
  EXPECT_EQ(ids.back(), 300000u);
  EXPECT_FALSE(pendingAdd(ids, 1000));  // no duplicates
  EXPECT_FALSE(pendingAdd(ids, 0));
  std::string bytes;
  encodePending(ids, bytes);
  bool ok = false;
  EXPECT_EQ(decoded(bytes, &ok), ids);
  EXPECT_TRUE(ok);
  // At the sanity bound nothing is added and nothing is pushed out.
  std::vector<uint64_t> full;
  for (uint64_t id = 1; id <= kMaxPendingBooks; ++id) full.push_back(id);
  EXPECT_FALSE(pendingAdd(full, 999999));
  EXPECT_EQ(full.size(), kMaxPendingBooks);
  EXPECT_EQ(full.front(), 1u);
}

// A list that is not what this code wrote is "unreadable" (rebuilt from the maps), never "nothing to send".
TEST(BfhlPending, ADamagedListIsNotAnEmptyList) {
  std::string good;
  encodePending({11, 22, 33}, good);
  bool ok = false;
  EXPECT_EQ(decoded(good, &ok).size(), 3u);
  EXPECT_TRUE(ok);

  std::string empty;
  encodePending({}, empty);
  EXPECT_TRUE(decoded(empty, &ok).empty());
  EXPECT_TRUE(ok);  // a real empty list

  for (const std::string& bad : {
           std::string(),                                // no bytes
           std::string(1, '\x03'),                       // half a count
           good.substr(0, good.size() - 1),              // cut short
           good.substr(0, 2 + 8),                        // the count says 3, one id is there
           good + std::string(8, '\x01'),                // more ids than the count
           std::string("\xFF\xFF", 2) + std::string(16, '\x01'),  // a count over the bound
       }) {
    EXPECT_TRUE(decoded(bad, &ok).empty());
    EXPECT_FALSE(ok) << bad.size();
  }
  std::string zero;
  encodePending({11, 0, 33}, zero);
  decoded(zero, &ok);
  EXPECT_FALSE(ok);
  std::string twice;
  encodePending({11, 22, 11}, twice);
  decoded(twice, &ok);
  EXPECT_FALSE(ok);
}

// After a delivery a book with work left goes to the back in one step: it is never off the list in between.
TEST(BfhlPending, ABookWithWorkLeftMovesToTheBackWithoutLeavingTheList) {
  std::vector<uint64_t> ids = {11, 22, 33};
  EXPECT_TRUE(pendingToBack(ids, 11));
  EXPECT_EQ(ids, (std::vector<uint64_t>{22, 33, 11}));
  EXPECT_FALSE(pendingToBack(ids, 11));  // already last: no write needed
  EXPECT_TRUE(pendingToBack(ids, 44));   // not listed (the list was rebuilt meanwhile): listed
  EXPECT_EQ(ids, (std::vector<uint64_t>{22, 33, 11, 44}));
  EXPECT_TRUE(pendingRemove(ids, 33));
  EXPECT_FALSE(pendingRemove(ids, 33));
  EXPECT_EQ(ids, (std::vector<uint64_t>{22, 11, 44}));
}

// The rebuild lists the maps by file name: only "b<id>.map" counts, not its backup, temp or set-aside copies,
// the list file, the deletion records or the other files of the directory.
TEST(BfhlPending, OnlyMapFilesNameABook) {
  uint64_t id = 0;
  EXPECT_TRUE(mapFileBookId("b101.map", id));
  EXPECT_EQ(id, 101u);
  EXPECT_TRUE(mapFileBookId("b18446744073709551615.map", id));
  EXPECT_EQ(id, UINT64_MAX);
  for (const char* name : {"b101.map.bak", "b101.map.tmp", "b101.map.bad", "b101.map.bad2", "b101.lst", "b101.rm",
                           "pending.bin", "busy.bin", "b.map", "b0.map", "b0101.map", "b-1.map", "b12x.map",
                           "101.map", "B101.map", "b101.MAP", "b101map", "b18446744073709551616.map", ""}) {
    EXPECT_FALSE(mapFileBookId(name, id)) << name;
    EXPECT_EQ(id, 0u);
  }
  EXPECT_FALSE(mapFileBookId(nullptr, id));
}
