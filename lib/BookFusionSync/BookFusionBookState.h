#pragma once

// Per-book BookFusion sync state, the pending-push index and the title-link
// attempt log, all under /.crosspoint/bookfusion/ (keyed by BookFusion id, so
// a Read-folder move or rename does not lose a pending push).
//
// Files (JSON, written atomically through PersistableStoreBase: <file>.tmp,
// then publish with <file>.bak kept until the replacement succeeds; an
// interrupted write is recovered on the next load):
//   book_<id>.json   one BookState (schema "v":1, < 3 KiB); the source of truth
//   pending.json     ids whose state holds a push that may be delivered
//                    automatically, most recent first (<= 16). Derived data:
//                    rebuilt from the book_<id>.json files when unreadable.
//   unlinked.json    title-link attempts keyed by book path hash (<= 64)
//
// Threading: main task only (the network worker never touches SD).
// BookState is ~2.3 KiB: keep it on the heap (makeUniqueNoThrow) or static.

#include <cstddef>
#include <cstdint>

#include "BookFusionApi.h"

namespace bookfusion {

inline constexpr char kStateDir[] = "/.crosspoint/bookfusion";
inline constexpr uint8_t kBookStateSchemaVersion = 1;

// Local edition identity of a book (itemref count + hash of all idrefs in
// order, as computed by the position layer's SpineCfiMap).
struct EditionFingerprint {
  uint16_t itemrefCount = 0;
  uint32_t idrefHash = 0;
  bool operator==(const EditionFingerprint& other) const {
    return itemrefCount == other.itemrefCount && idrefHash == other.idrefHash;
  }
  bool operator!=(const EditionFingerprint& other) const { return !(*this == other); }
};

// An encoded local position waiting to be POSTed (crash-safe: stored before
// any network).
struct PendingPush {
  bool present = false;
  uint16_t chapterIndex = 0;      // itemref ordinal
  double pagePositionInBook = 0;  // 0..1
  double percentage = 0;          // CrossInk's percent, 0..100
  int64_t capturedEpoch = 0;      // trusted Unix time at capture, 0 when unknown
  char cfi[api::kCfiBufferSize] = {};

  // Back to "nothing pending" in place (no ~540-byte temporary on the stack).
  void clear();
};

struct BookState {
  uint64_t bookId = 0;
  // Last remote updated_at this device has accounted for (verbatim). Empty:
  // never seen a remote position.
  char remoteUpdatedAt[api::kTimestampBufferSize] = {};
  // api::cfiFingerprint() of the remote CFI text that came with
  // remoteUpdatedAt, 0 = unknown (then only updated_at is compared). Tells
  // apart two writes stamped with the same second but different CFIs.
  uint32_t remoteCfiHash = 0;
  // remoteUpdatedAt names a remote write this device REFUSED as a different
  // copy (DESIGN §4 Pull 4: not decodable / implausible edition), not one it
  // agreed to. While set: a pull of that same write is decided again (an
  // automatic open refuses again; a manual sync can still offer the
  // percentage prompt), capturing refusedLocalCfi is not a push (the user did
  // not read on here), and any pending push was captured after the refusal
  // (applyRefuse drops older ones), so the guard lets it through.
  bool refused = false;
  // The local position shown when the remote write was refused (set with `refused`).
  char refusedLocalCfi[api::kCfiBufferSize] = {};
  // Position both sides agreed on: set after our successful POST (our CFI) or
  // after we jumped to the remote one (the remote CFI). Empty: none.
  char syncedCfi[api::kCfiBufferSize] = {};
  // Optional: this device's own encoding of the page it landed on after a
  // jump to syncedCfi (the remote CFI usually points mid-page while the
  // encoder emits the first word of the page). Treated as "unchanged" too,
  // so merely opening a jumped-to book does not push. Empty: unused.
  char syncedLocalCfi[api::kCfiBufferSize] = {};
  // This device jumped to syncedCfi but has not recorded the page it landed
  // on yet (syncedLocalCfi). Set when the jump starts and saved before the
  // chapter is laid out; cleared once the jump settles. Still set on the next
  // open, the jump was cut short (a low-memory restart, a crash, a power
  // loss): the page CrossInk reopened on is not a reading position, so it is
  // not captured unless a page is turned, and the reader goes back to
  // syncedCfi. Optional JSON key "landPending" (absent = false).
  bool landPending = false;
  PendingPush pending;
  bool conflict = false;  // a push found a newer foreign remote position; the next pull prompts
  // POST said 404: the id is gone. Stops automatic pulls AND pushes (the book
  // leaves pending.json); a manual sync may still try, and any 2xx clears it.
  bool notFound = false;
  bool hasEditionFp = false;
  EditionFingerprint editionFp;
  int64_t lastPullEpoch = 0;  // trusted Unix time of the last pull attempt, 0 = never/unknown

  // Back to defaults for `id` (everything empty/false/zero).
  void reset(uint64_t id);
};

namespace bookstate {

inline constexpr size_t kMaxStateFileBytes = 4096;
inline constexpr size_t kMaxPendingIndex = 16;
inline constexpr size_t kPathBufferSize = 64;
// Upper bound of state files read when pending.json has to be rebuilt.
inline constexpr size_t kMaxScannedStates = 256;

enum class LoadStatus : uint8_t {
  Loaded,   // file read and valid
  Missing,  // no state yet (defaults)
  Corrupt,  // unreadable, too large, invalid JSON, other schema version, wrong id or bad field (defaults)
  // Could not be read right now (out of memory, or an interrupted write that
  // could not be recovered). `out` holds defaults but must NOT be saved over
  // the file: skip BookFusion sync for this book until a later load succeeds.
  Unavailable,
};
const char* loadStatusName(LoadStatus status);

// "/.crosspoint/bookfusion/book_<id>.json". False for id 0 or a small buffer.
bool statePath(uint64_t bookId, char* out, size_t outSize);

// Loads the state of `bookId` into `out`. `out` always holds something
// afterwards: on Missing/Corrupt defaults for bookId (a corrupt file is
// replaced on the next save()); see Unavailable for the one status after
// which the caller must not save. Recovers interrupted atomic writes first.
LoadStatus load(uint64_t bookId, BookState& out);

// Writes the state atomically and keeps pending.json in step. A state with a
// push that may be delivered automatically (pending present, not notFound) is
// indexed BEFORE it is written, and nothing is written when indexing fails;
// any other state is written first and then removed from the index. So the
// index never misses such a push that is on disk (it may briefly list a book
// whose push was already sent; listPending callers just find no deliverable
// push in that state). An unreadable or unrecoverable index is rebuilt from
// the state files. False (logged) on any write failure; the previous state
// file then stays intact (callers retry on the next capture: the on-disk
// state still lacks the push).
//
// `order` places an indexed push: Front (a new capture: delivered first) or
// Back (a delivery attempt that kept the push, e.g. Conflict, RetryLater or a
// rejected POST: the other pushes come first next time, so a few stuck books
// cannot starve the rest behind them; listPending() hands out only a few ids
// per delivery).
enum class PendingOrder : uint8_t { Front, Back };
bool save(const BookState& state, PendingOrder order = PendingOrder::Front);

// Deletes one book's state (and its index entry).
bool erase(uint64_t bookId);

// Deletes /.crosspoint/bookfusion/ entirely (sign-out, or sign-in to another
// account). True when the directory is gone afterwards.
bool wipeAll();

// Ids with a push that may be delivered automatically, most recently captured
// first. Returns the number written to `out` (<= capacity). A missing index
// means none; an unreadable or unrecoverable one is rebuilt by scanning the
// book_<id>.json files (at most kMaxScannedStates of them; rare and slow).
size_t listPending(uint64_t* out, size_t capacity);

}  // namespace bookstate

// Title-link attempt log (/.crosspoint/bookfusion/unlinked.json): books that
// have no sidecar and found no unique exact title match are not searched
// again for 24 h.
namespace linklog {

inline constexpr int64_t kRetryAfterSeconds = 24 * 60 * 60;
inline constexpr size_t kMaxEntries = 64;

// FNV-1a 32 of the book's full SD path.
uint32_t pathHash(const char* bookPath);

// True when no attempt is recorded, or the last one is >= 24 h old. With an
// unknown clock (nowEpoch == 0) a recorded attempt blocks (conservative). An
// attempt recorded without a clock (0) blocks only until the clock is known;
// a clock that went backwards allows the attempt. An unreadable log allows it;
// running out of memory to read it does not (retry on a later open).
bool shouldAttempt(uint32_t pathHash, int64_t nowEpoch);

// Records a failed/ambiguous attempt at nowEpoch (most recent first; the
// oldest entry is dropped when the log is full).
bool recordAttempt(uint32_t pathHash, int64_t nowEpoch);

// Removes the entry (call after a successful link).
bool forget(uint32_t pathHash);

}  // namespace linklog

}  // namespace bookfusion
