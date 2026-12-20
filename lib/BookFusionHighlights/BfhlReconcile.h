#pragma once

// Reconcile of one book (pure; the firmware drives it from the reader loop, one step per tick):
// match .map entries, local clippings and a BookFusion list; place remote highlights and anchor local
// clippings with chapter passes (BfhlMapper); then decide imports, local removals, note/colour merges,
// adoptions and new creates (the create journal lives in the .map as Creating entries).
//
// Without a list (haveList == false: the outbox refresh at reader exit) only local anchors are computed and
// Creating entries written.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "BfhlList.h"
#include "BfhlMap.h"
#include "BfhlMapper.h"
#include "BfhlTypes.h"

namespace bookfusion {
class ChapterSource;

namespace hl {

// A-H1: when the reader may run one step of the sliced reconcile (a slice of the list, one chapter pass, or the
// final apply). A step runs on the reader's own loop with the render lock, and a chapter pass streams a whole
// spine item and cannot be cut short, so a step that starts while the user is turning pages delays that page.
// A step starts only when no key press or queued page turn is waiting and the page on screen has been up for
// `idleMs`; reading comes first, the reconcile fills the pauses. `pageShownAtMs` is millis() when the current
// page was shown (unsigned arithmetic: a millis() wrap is fine).
inline constexpr uint32_t kReconcileIdleMs = 1500;
inline bool reconcileStepAllowed(const bool inputPending, const uint32_t nowMs, const uint32_t pageShownAtMs,
                                 const uint32_t idleMs = kReconcileIdleMs) {
  return !inputPending && static_cast<uint32_t>(nowMs - pageShownAtMs) >= idleMs;
}

class ChapterMap {
 public:
  virtual ~ChapterMap() = default;
  virtual int spineForChapter(uint16_t chapter) const = 0;  // CrossInk spine index, -1 when not in this book
  virtual int chapterForSpine(int spine) const = 0;         // itemref ordinal, -1 when none
};

class TextSource {
 public:
  virtual ~TextSource() = default;
  virtual bool remoteTexts(const RemoteRec& remote, RemoteTexts& out) = 0;
  virtual bool localText(const LocalRec& local, std::string& out) = 0;
  virtual void chapterTitle(int spine, std::string& out) = 0;
};

struct ImportAction {
  uint32_t remote = 0;  // index into the remotes
  int entry = -1;       // map entry index
  uint16_t spine = 0;
  Placement place;
  uint32_t fwTotal = 0;
  uint32_t timestamp = 0;
  std::string text;
  uint64_t fp = 0;
  bool restore = false;
};

struct RemovalAction {
  uint16_t ordinal = 0;
  uint64_t fp = 0;
  uint32_t remoteId = 0;
  std::string note;  // the local note (recovery line)
  uint32_t colour = kColourNone;
};

struct RecoveryNote {
  uint32_t remoteId = 0;
  std::string note;
  // false: a BookFusion note too long to merge (BookFusion keeps it). true: a note this device sent that a
  // pull replaced (interop F2): this line may be its only copy.
  bool replaced = false;
};

struct ReconcileStats {
  uint16_t imported = 0;
  uint16_t restored = 0;
  uint16_t removed = 0;
  uint16_t deferred = 0;
  uint16_t merged = 0;
  uint16_t noteConflicts = 0;
  uint16_t notesPulled = 0;
  uint16_t coloursPulled = 0;
  uint16_t unplaced = 0;
  uint16_t skippedFull = 0;  // newly skipped (store full); earlier ones wait without counting again
  uint16_t adopted = 0;
  uint16_t aliased = 0;
  uint16_t queued = 0;  // new Creating entries
  uint16_t localUnplaced = 0;
  uint16_t pdf = 0;
  uint16_t verified = 0;   // remote offsets that hold in this file
  uint16_t relocated = 0;  // placed by searching the quote (offsets missing or wrong)
  uint16_t failed = 0;     // remote offsets that do not hold here (relocated, ambiguous, not found, bad)
  uint16_t passes = 0;
  uint16_t deferredWork = 0;  // records left for the next sync (pass cap or time budget)
  uint16_t repointed = 0;     // pairs moved to a remaining BookFusion copy (S5)
  uint16_t takenOver = 0;     // pairs moved to a remaining local copy (F1)
  uint16_t mapped = 0;        // eligible pairs for the deletion check
  uint16_t missing = 0;       // ... missing from the list
  // Offsets a few units short after astral characters (KOReader, interop F3): neither verified nor failed.
  uint16_t astralShifted = 0;
  bool suspicious = false;
  bool editionRefused = false;
  bool editionCleared = false;
};

class Reconciler {
 public:
  struct Options {
    bool haveList = false;
    bool listComplete = false;
    bool manual = false;
    bool askFirst = false;  // remote deletions wait for a manual sync
    uint32_t now = 0;
    uint32_t editionFp = 0;
    size_t storeCount = 0;      // clippings in the store now
    size_t maxClippings = 224;  // imports stop here (headroom under CLIPPING_MAX_PER_BOOK)
    char scope[17] = {};        // bfScope (16 hex)
  };

  Reconciler() = default;
  Reconciler(const Reconciler&) = delete;
  Reconciler& operator=(const Reconciler&) = delete;

  // Takes the inputs (kept by reference until done). False when nothing can run (OOM, or the book is
  // refused and this is not a manual sync).
  bool begin(Map& map, std::vector<LocalRec>& locals, std::vector<RemoteRec>& remotes,
             const std::vector<uint64_t>& evidence, const Options& options);
  // One step: building the work list, one chapter pass, or the final decision. True while more steps
  // remain. At most kMaxPassesPerReconcile passes run; the rest waits for the next sync.
  bool step(ChapterSource& source, const ChapterMap& chapters, TextSource& texts);
  bool done() const { return phase_ == Phase::Done; }
  // The deletion records given to begin() were turned into marks in the map (kFlagLocalDeleted), so the caller
  // may consume them. False when the reconcile ended before its decisions (the list showed another copy of
  // the book, B-L8): the records must stay for the reconcile that does decide.
  bool evidenceApplied() const { return evidenceApplied_; }
  size_t passesLeft() const;
  // Skips the passes not run yet (their records wait for the next sync); the next step() decides.
  void deferRest();

  std::vector<ImportAction> imports;
  std::vector<RemovalAction> removals;
  std::vector<RecoveryNote> recoveries;
  ReconcileStats stats;

 private:
  enum class Phase : uint8_t { Idle, Passes, Decide, Done };
  struct Anchor {
    bool tried = false;
    bool ok = false;
    bool rangeVerified = false;
    bool unique = false;
    bool stripped = false;  // matched without CrossInk's layout words: the create sends the stripped text
    Reason reason = Reason::None;
    uint16_t chapter = 0;
    uint32_t u16Start = 0;
    uint32_t u16End = 0;
    uint32_t fwStart = 0;  // placed by the search: the range a context pass reads prefix and suffix around
    uint32_t fwEnd = 0;
    std::string prefix;
    std::string suffix;
  };
  struct Place {
    bool tried = false;
    bool placed = false;
    bool verified = false;
    bool unique = false;
    Reason reason = Reason::None;
    int spine = -1;
    Placement range;
    uint32_t fwTotal = 0;
  };
  struct Work {
    int spine;
    bool remote;
    uint32_t index;
    // A local anchor the search placed: a second pass over its chapter reads quote_prefix / quote_suffix
    // around the found range (a search match does not keep the text around it).
    bool context = false;
  };

  void match();
  void buildWork(const ChapterMap& chapters);
  bool repoint(size_t entryIndex, const LocalRec& local, TextSource& texts);
  bool orphanPair(size_t pairIndex, int ownIndex) const;
  int aliasCopyOf(size_t pairIndex, const ChapterMap& chapters) const;
  void takeOver(size_t pairIndex, size_t aliasIndex);
  void runPass(ChapterSource& source);
  void decide(const ChapterMap& chapters, TextSource& texts);
  bool editionVerdict();
  void adopt(TextSource& texts);
  void pairEntry(MapEntry& entry, const RemoteRec& remote, TextSource& texts);
  void mergeNotes(MapEntry& entry, const RemoteRec& remote, TextSource& texts, bool baseUnknown);
  void importRemote(uint32_t r, int entry, bool restore, TextSource& texts);
  int localIndex(uint64_t fp) const;
  int remoteIndex(uint32_t id) const;
  bool evidenceFor(uint64_t fp) const;

  Map* map_ = nullptr;
  std::vector<LocalRec>* locals_ = nullptr;
  std::vector<RemoteRec>* remotes_ = nullptr;
  const std::vector<uint64_t>* evidence_ = nullptr;
  Options options_;
  Phase phase_ = Phase::Idle;

  std::vector<int> localEntry_;     // per local: map entry or -1
  std::vector<int> remoteEntry_;    // per remote: map entry or -1
  std::vector<uint8_t> localDone_;  // claimed by a pair, alias or duplicate
  std::vector<uint8_t> remoteDone_;
  std::vector<uint8_t> localNeedsAnchor_;
  std::vector<Anchor> anchors_;        // per local
  std::vector<Place> places_;          // per remote (only those that need placing are tried)
  std::vector<uint32_t> remoteOrder_;  // remotes sorted by id
  std::vector<Work> work_;
  size_t workPos_ = 0;
  bool workBuilt_ = false;
  bool editionChanged_ = false;  // the file differs from the one of the last verdict: unplaced records retry
  bool evidenceApplied_ = false;
  std::unique_ptr<Mapper> mapper_;
};

}  // namespace hl
}  // namespace bookfusion
