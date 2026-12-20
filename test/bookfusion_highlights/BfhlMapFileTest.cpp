// The highlight map as a file: what may be done with a map that cannot be read (crafted data, no user data).
//
// Notes typed on the device, pending deletions and the pairs live only in b<bookId>.map. These tests pin the
// rules that keep that file from being replaced by an empty one (review 2026-12-20, task 3).

#include <gtest/gtest.h>

#include <cstring>
#include <string>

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
