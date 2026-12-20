#pragma once

// Per-book highlight state (b<bookId>.map): the pair mapping, local notes and colours, the base values
// both sides agreed on, and the create journal (Creating entries with their POST payload). Pure: encodes
// to / decodes from a byte buffer; the firmware stores it with SyncFiles (atomic, CRC, .bak).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "BfhlList.h"
#include "BfhlTypes.h"

namespace bookfusion {
namespace hl {

inline constexpr uint8_t kMapFlagEditionRefused = 1u << 0;
// A reconcile with a list placed this book's BookFusion highlights on the file with fingerprint editionFp
// and did not refuse it (R6): creates may be sent. Cleared when the file changes.
inline constexpr uint8_t kMapFlagEditionChecked = 1u << 1;

struct MapHeader {
  int64_t accountId = 0;
  uint64_t bookId = 0;
  uint32_t editionFp = 0;   // edition fingerprint of the last edition verdict (refused or checked)
  uint32_t listGen = 0;     // complete lists applied
  uint32_t generation = 0;  // bumped by every local note/colour edit (M3: a sliced reconcile restarts)
  uint8_t flags = 0;
  uint8_t suspiciousStreak = 0;
  uint16_t suspiciousMissing = 0;
  uint8_t pushFailures = 0;  // consecutive automatic deliveries whose search or ops failed (backoff)
};

// Result of reading a map from bytes. Unsupported: not damage, but a layout this firmware does not know (a
// format version or a pair state written by a later firmware). Such a file is left exactly as it is.
enum class MapDecode : uint8_t { Ok, Corrupt, Unsupported };

class Map {
 public:
  MapHeader header;
  std::vector<MapEntry> entries;
  std::vector<EntryText> texts;

  void clear();
  // Index of the entry, or -1.
  int findRemote(uint32_t remoteId) const;
  int findLocal(uint64_t fp) const;
  // The entry's texts (created on first use).
  EntryText& textOf(MapEntry& entry);
  const EntryText* textPtr(const MapEntry& entry) const;
  const std::string& noteOf(const MapEntry& entry) const;
  uint32_t localNoteHash(const MapEntry& entry) const;
  void setNote(MapEntry& entry, const std::string& note);
  // Drops the POST payload of an entry (after the create), keeping its note.
  void dropPayload(MapEntry& entry);
  // Removes entries marked dead (state value 0xFF via kill()) and compacts the texts.
  void kill(size_t index) { entries[index].state = static_cast<PairState>(0xFF); }
  void compact();

  bool encode(std::string& out) const;
  // Empty unless Ok.
  MapDecode read(const uint8_t* data, size_t size);
  bool decode(const uint8_t* data, size_t size) { return read(data, size) == MapDecode::Ok; }

  // Counts for status and pending work.
  bool hasPushWork() const;
};

// What the clipping list may do with the note of an entry (DESIGN-highlights 7.2). `editable`: the device
// edits it: pairs a sync sends and clippings BookFusion does not have, but not a note BookFusion cut short, a
// multi-line note (the keyboard has no line breaks), one longer than `maxEditBytes` (R5: the keyboard does
// not scroll), the note of a clipping being deleted, or a note in conflict (both sides edited it and the two
// do not fit one note: BookFusion keeps its note and the device this one; an edit here would be sent over
// the one on BookFusion). `deviceOnly`: BookFusion does not have this clipping (not placed in this file, or
// refused), so its note stays on the device (R3).
struct NoteAccess {
  bool editable = false;
  bool deviceOnly = false;
};
NoteAccess noteAccess(const Map& map, const MapEntry& entry, size_t maxEditBytes);
// A note edited on the device. A clipping BookFusion did not take, or a note it refused, is tried again with
// it (R3). False (nothing changed) for a note in conflict: it is settled on BookFusion.
bool editLocalNote(Map& map, MapEntry& entry, const std::string& note);

// ---- the map as a file ---------------------------------------------------------------------------------------
// Notes typed on the device, pending deletions and the pairs exist only in the map file, so a map that cannot
// be read is never replaced by an empty one. The firmware reports what its read found (MapFile) and these rules
// say what it may do.
enum class MapFile : uint8_t {
  Loaded,       // read and parsed
  Missing,      // no file, no backup, no temp file
  Unavailable,  // could not be read now (no memory, a read error): the file may be fine
  Damaged,      // every copy on the card was read in full and fails its checksum, or the content does not parse
  Unsupported,  // MapDecode::Unsupported
};
enum class MapOpen : uint8_t {
  Use,        // this account's map of this book
  StartOver,  // no file, or the map of another account: begin with an empty map (it may be saved)
  SetAside,   // damaged: move the file out of the way under another name first, then stop; never overwrite it
  Refuse,     // leave everything as it is: nothing is read from it, nothing is written
};
// One stored copy of the map (the file, its ".bak" or its ".tmp"), read from the first byte to the last.
enum class StoredCopy : uint8_t {
  Absent,      // no such file
  Unreadable,  // it could not be opened, or a read came back short: this says nothing about the bytes on the card
  Corrupt,     // every byte was read and the checksum at the end does not match (or it is too short to have one)
  Good,        // every byte was read and the checksum matches
};
// The checksum the storage layer uses (SyncFiles::crc): the running value over more bytes.
using ChecksumFn = uint32_t (*)(const void* data, size_t length, uint32_t running);
// Reads a copy of `size` bytes from its start: the payload, then its 4-byte checksum (as SyncFiles writes it).
StoredCopy checkStoredCopy(ByteSource& source, size_t size, ChecksumFn checksum);
// A map the storage layer would not open although a file of it is there. That open fails the same way for a
// file it could not read and for one whose checksum is wrong, so the copies are read again one by one and
// this says what the map is: Damaged only when every copy that is there was read in full and is Corrupt. Any
// copy that could not be read, a good copy (the open hit an error a moment ago), or no copy at all (the card
// does not answer the same twice) is Unavailable: the files stay where they are.
MapFile unopenedMapFile(StoredCopy file, StoredCopy backup, StoredCopy temp);
MapOpen mapOpenPolicy(MapFile file, const MapHeader& header, int64_t accountId, uint64_t bookId);
// The caller holds a map it may change and save.
inline bool mapWritable(const MapOpen open) { return open == MapOpen::Use || open == MapOpen::StartOver; }
// M3: a reconcile that started from (`before`, generation, account) may save its result when the read just
// before the save (`now`, `nowHeader`) finds the same file: still missing, or loaded with the same
// generation and account. A read that fails now is not "unchanged".
bool mapStillCurrent(MapFile before, uint32_t generationBefore, int64_t accountBefore, MapFile now,
                     const MapHeader& nowHeader);

// ---- the list of books with work to send (pending.bin) --------------------------------------------------------
// The list is derived data: every book in it has a map file that says the same (Map::hasPushWork()). It only
// saves reading every map before each delivery. So (A-M3):
// - nothing is ever evicted from it (it used to drop the oldest book at 64, whose work then never went out);
// - a list that cannot be read is not "nothing to send": the firmware rebuilds it from the b<id>.map files;
// - a writer lists a book BEFORE it saves the map that gives it work, and unlists it AFTER saving the map
//   that has none, so a power cut between the two leaves the book listed (a book listed without work is
//   dropped by the next delivery; a book with work that is not listed would wait for its next open).
// Payload: u16 count, then count book ids (u64, little endian).
inline constexpr size_t kMaxPendingBooks = 4096;  // sanity bound for the file; not a queue length
// False when the bytes are not a list this code wrote (wrong length for the count, over the bound, a zero or
// repeated id): the caller rebuilds the list.
bool decodePending(const uint8_t* data, size_t size, std::vector<uint64_t>& out);
void encodePending(const std::vector<uint64_t>& ids, std::string& out);
// Adds at the back. False when nothing changed (already listed, id 0, or the bound reached: never evicts).
bool pendingAdd(std::vector<uint64_t>& ids, uint64_t bookId);
bool pendingRemove(std::vector<uint64_t>& ids, uint64_t bookId);
// A book that still has work after a delivery goes to the back in one step (others get their turn), never
// through "remove, then add" as two writes.
bool pendingToBack(std::vector<uint64_t>& ids, uint64_t bookId);
// The book id of a map file name ("b<decimal id>.map", no leading zero, no other suffix). False otherwise.
bool mapFileBookId(const char* name, uint64_t& bookId);

// One record of b<bookId>.rm (removal evidence), 16 bytes.
struct Evidence {
  uint64_t fp = 0;
  uint32_t epoch = 0;
};
void encodeEvidence(const Evidence& evidence, uint8_t out[16]);
bool decodeEvidence(const uint8_t in[16], Evidence& out);  // false when the check word does not match

}  // namespace hl
}  // namespace bookfusion
