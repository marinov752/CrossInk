#pragma once

// Per-book highlight state (b<bookId>.map): the pair mapping, local notes and colours, the base values
// both sides agreed on, and the create journal (Creating entries with their POST payload). Pure: encodes
// to / decodes from a byte buffer; the firmware stores it with SyncFiles (atomic, CRC, .bak).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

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
  bool decode(const uint8_t* data, size_t size);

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

// One record of b<bookId>.rm (removal evidence), 16 bytes.
struct Evidence {
  uint64_t fp = 0;
  uint32_t epoch = 0;
};
void encodeEvidence(const Evidence& evidence, uint8_t out[16]);
bool decodeEvidence(const uint8_t in[16], Evidence& out);  // false when the check word does not match

}  // namespace hl
}  // namespace bookfusion
