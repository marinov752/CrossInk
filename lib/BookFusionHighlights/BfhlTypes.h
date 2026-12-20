#pragma once

// BookFusion highlight and note sync (stage 2): shared types and limits.
// Pure: no SD, no network, no Epub, so everything here is host-testable
// (test/bookfusion_highlights).
//
// Two coordinate systems inside one spine item:
// - fw:  CrossInk source codepoints (Clipping::sourceStart/End, ChapterWalker srcCp);
// - u16: BookFusion UTF-16 units over ALL character data under <body> (style/script included).
// BookFusion's chapter_index is the OPF itemref ordinal (SpineCfiMap), not CrossInk's spine index.

#include <cstddef>
#include <cstdint>
#include <string>

namespace bookfusion {
namespace hl {

inline constexpr size_t kMaxRemote = 2000;     // highlights kept from one list per book (R8)
inline constexpr size_t kMaxTextBytes = 4096;  // quote and note cap (CLIPPING_TEXT_MAX)
inline constexpr size_t kContextUnits = 32;    // quote_prefix / quote_suffix sent, in UTF-16 units
inline constexpr size_t kContextBytes = 4 * kContextUnits;
inline constexpr uint16_t kHeadCps = 64;      // head hash window (normalized codepoints)
inline constexpr uint16_t kContextCps = 32;   // prefix/suffix hash window (normalized codepoints)
inline constexpr uint8_t kPlacerVersion = 2;  // bump when placement rules change (unplaced entries retry)
inline constexpr size_t kMaxQueriesPerPass = 64;
inline constexpr uint16_t kMaxPassesPerReconcile = 120;  // the rest of the work waits for the next sync
inline constexpr size_t kMaxTitleBytes = 47;
// Complete lists in a row that are "suspicious" in the same way (the same number of paired highlights
// missing) before the device asks whether they were deleted on BookFusion (a manual sync then removes them).
inline constexpr uint8_t kSuspiciousAskLists = 3;

// Colours: 0x00RRGGBB for "#rrggbb", or one of these.
inline constexpr uint32_t kColourNone = 0x01000000;    // no colour (absent, null or "")
inline constexpr uint32_t kColourCustom = 0x02000000;  // | 24-bit hash: a value that is not #rrggbb (kept, never sent)
// Base values not learned yet (note hash or colour). Unknown never means "edited".
inline constexpr uint32_t kUnknown = 0xFFFFFFFF;

// Persisted (append only).
enum class PairState : uint8_t {
  Paired = 0,             // local record <-> remote id
  Creating = 1,           // local record with BookFusion anchors waiting for its POST (create journal)
  LocalOnly = 2,          // local record that is not pushed (see reason)
  RemoteUnplaced = 3,     // remote highlight this book cannot place (see reason)
  RemoteSkippedFull = 4,  // remote highlight not imported: the book's clipping list is full
  RemoteDeleted = 5,      // we deleted it on BookFusion; kept until a complete list no longer has the id
  // A second copy of a paired highlight: never pushed, never deleted remotely. A local copy (localFp != 0)
  // keeps the anchors of the pair it copies (chapter, bfStart, bfEnd) and takes the pair over when the
  // pair's own clipping is removed (F1). A remote copy (localFp == 0) is a duplicate on BookFusion.
  Alias = 6,
};
const char* pairStateName(PairState state);

// Persisted (append only).
enum class Reason : uint8_t {
  None = 0,
  BadOffsets = 1,
  NotFound = 2,
  Ambiguous = 3,
  NoChapter = 4,
  Oversize = 5,
  Unplaceable = 6,
  TableSelection = 7,
  Rejected = 8,
  NoText = 9,
  ForeignImport = 10,
};
const char* reasonName(Reason reason);

// MapEntry::flags (persisted bits, append only).
inline constexpr uint16_t kFlagImported = 1u << 0;         // the local record is a BookFusion import
inline constexpr uint16_t kFlagNoteReadOnly = 1u << 1;     // the remote note was cut to kMaxTextBytes
inline constexpr uint16_t kFlagQuoteTruncated = 1u << 2;   // the imported quote was cut to kMaxTextBytes
inline constexpr uint16_t kFlagNoteConflict = 1u << 3;     // merged note too long: kept locally, not sent
inline constexpr uint16_t kFlagLocalDeleted = 1u << 4;     // removal evidence: DELETE remotely (or drop the create)
inline constexpr uint16_t kFlagAttempted = 1u << 5;        // Creating: a POST may have reached BookFusion
inline constexpr uint16_t kFlagFresh = 1u << 6;            // just created/adopted: the next list may lag behind
inline constexpr uint16_t kFlagQuoteUnique = 1u << 7;      // Creating: the quote occurs once in its chapter
inline constexpr uint16_t kFlagRemovalDeferred = 1u << 8;  // remote deletion waits for a manual sync (Ask first)
inline constexpr uint16_t kFlagColourSet = 1u << 9;        // the colour was picked on this device
// Creating: buildPush() put it in a job that has not reported back. Saved before the job starts, so after a
// crash it still counts as "may have reached BookFusion"; applyPush() turns it into Attempted when the POST
// was sent and clears it when it was not.
inline constexpr uint16_t kFlagSending = 1u << 10;
// Paired: a PATCH BookFusion side-stepped (the note or colour moved there, or the highlight is gone). It is
// not sent again until a reconcile sees the remote in a list (merge or pull) or the remote deletion rules
// settle it; otherwise every automatic delivery would repeat the same no-op (R2, DEV-1).
inline constexpr uint16_t kFlagAwaitList = 1u << 11;
// Paired: the base note is one this device sent (a create, or a PATCH BookFusion accepted). A pull that
// replaces it with a note that does not contain it keeps a copy in the recovery file (interop F2).
inline constexpr uint16_t kFlagNoteSent = 1u << 12;
// Paired: BookFusion refused (4xx) the PATCH of the local note as it is now. The note stays on the device
// and the agreed base stays as it was; it is not sent again until it is edited here or changes on
// BookFusion (then the two are merged). Without this mark every delivery would repeat the refused PATCH.
inline constexpr uint16_t kFlagNoteRejected = 1u << 13;

// One row of the per-book mapping file. Fixed part; texts live in Map::texts.
struct MapEntry {
  uint64_t localFp = 0;   // 0: no local record (remote-only entry)
  uint32_t remoteId = 0;  // 0: none yet
  uint32_t bfStart = 0;   // Creating: anchors to send. Paired: as last seen on BookFusion. Alias: the pair's
  uint32_t bfEnd = 0;
  // Note hash both sides agreed on. Creating: the note of the POST that may have reached BookFusion (set
  // when the create is first sent), so adopting that POST later knows its note (R4).
  uint32_t baseNote = kUnknown;
  uint32_t baseColour = kUnknown;  // colour both sides agreed on
  uint32_t localColour = kColourNone;
  uint32_t remoteUpdatedAt = 0;  // unix seconds: unplaced entries retry when it changes
  uint32_t addedAt = 0;          // Creating: added_at to send (unix seconds, 0 = now)
  uint16_t chapter = 0;          // itemref ordinal (BookFusion chapter_index)
  uint16_t flags = 0;
  PairState state = PairState::Paired;
  Reason reason = Reason::None;
  uint8_t missCount = 0;  // consecutive complete lists without remoteId
  uint8_t placerVersion = kPlacerVersion;
  int32_t text = -1;  // index into Map::texts, -1 = none

  bool has(uint16_t flag) const { return (flags & flag) != 0; }
  void set(uint16_t flag, bool on) {
    flags = on ? static_cast<uint16_t>(flags | flag) : static_cast<uint16_t>(flags & ~flag);
  }
  // Creating: a POST may have reached BookFusion.
  bool maybeSent() const { return has(kFlagAttempted) || has(kFlagSending); }
};

// Texts of one entry. Only local-backed entries have one: the local note, and
// for Creating entries the payload of the POST.
struct EntryText {
  std::string note;
  std::string quote;
  std::string prefix;
  std::string suffix;
  std::string title;
};

// One remote highlight from POST /api/user/highlights/search (BfhlList).
inline constexpr uint8_t kRemoteHasOffsets = 1u << 0;  // chapter_index, start_offset, end_offset are integers
inline constexpr uint8_t kRemotePdf = 1u << 1;         // start_x...: a PDF highlight (never placed, never deleted)
inline constexpr uint8_t kRemoteNoteLong = 1u << 2;    // note longer than kMaxTextBytes
inline constexpr uint8_t kRemoteQuoteLong = 1u << 3;   // quote longer than kMaxTextBytes
inline constexpr uint8_t kRemoteHasChapter = 1u << 4;  // chapter_index is an integer
// The element was larger than the list parser's element buffer (a very long note or quote): only its id,
// chapter, offsets, colour, times and note hash were read. It has no quote (quoteCps == 0) and its texts
// cannot be read back, so it is never imported; it still counts as present on BookFusion.
inline constexpr uint8_t kRemoteOversize = 1u << 5;

struct RemoteRec {
  uint64_t quoteHash = 0;   // normalized quote (BfhlText)
  uint64_t headHash = 0;    // first min(kHeadCps, quoteCps) normalized codepoints
  uint64_t prefixHash = 0;  // last prefixCps normalized codepoints of quote_prefix
  uint64_t suffixHash = 0;  // first suffixCps normalized codepoints of quote_suffix
  uint32_t id = 0;
  uint32_t start = 0;
  uint32_t end = 0;
  uint32_t noteHash = 0;
  uint32_t colour = kColourNone;
  uint32_t updatedAt = 0;
  uint32_t addedAt = 0;     // unix seconds, 0 when absent (BookFusion keeps added_at as it was sent)
  uint32_t fileOffset = 0;  // the element's '{' in the list file (re-read for its texts)
  uint16_t chapter = 0;
  uint16_t quoteCps = 0;  // normalized, saturating
  uint8_t prefixCps = 0;
  uint8_t suffixCps = 0;
  uint8_t flags = 0;
  bool has(uint8_t flag) const { return (flags & flag) != 0; }
};

// One clipping of the open book (snapshot of ClippingStore records).
enum class LocalKind : uint8_t {
  Native,         // made on this device, or a CrossPoint/KOReader sync record: may be pushed
  OurImport,      // key = bfScope + "bf" + id (this account and book)
  ForeignImport,  // key = another scope + "bf" + digits: another BookFusion account or book, never pushed
};

struct LocalRec {
  uint64_t fp = 0;
  uint64_t quoteHash = 0;  // normalized text
  uint64_t headHash = 0;
  // The text without CrossInk's layout words (list markers, table cell labels: stripLayoutMarkers()).
  // altCps == 0: the text has none. When only this form matches the chapter, the reconcile makes it the
  // record's quote (quoteHash/headHash/quoteCps) and sends the stripped text.
  uint64_t altHash = 0;
  uint64_t altHead = 0;
  uint16_t altCps = 0;
  uint32_t srcStart = UINT32_MAX;  // Clipping::sourceStart/End (fw)
  uint32_t srcEnd = UINT32_MAX;
  uint32_t importId = 0;  // OurImport: the BookFusion id from the key
  uint32_t timestamp = 0;
  uint16_t ordinal = 0;  // index in the store
  uint16_t spine = 0;    // CrossInk spine index
  uint16_t textLength = 0;
  uint16_t quoteCps = 0;
  uint16_t paragraph = UINT16_MAX;
  LocalKind kind = LocalKind::Native;
  bool tableSelection = false;
  bool hasRange() const { return srcStart < srcEnd && srcEnd != UINT32_MAX; }
};

}  // namespace hl
}  // namespace bookfusion
