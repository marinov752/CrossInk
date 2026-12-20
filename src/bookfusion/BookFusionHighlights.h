#pragma once

// BookFusion highlight sync, stage 2 (DESIGN-highlights.md): CrossInk clippings <-> BookFusion highlights.
//
// The pure logic (mapping store, placement, reconcile, push decisions) lives in lib/BookFusionHighlights.
// This module wires it to the firmware:
//  - main task: per-book state files, the local snapshot of ClippingStore, the sliced reconcile in the
//    reader, the outbox refresh at exit, applying imports/removals to the open book's clippings, the
//    recovery file, pending.bin, deletion evidence, status texts and sync.log lines;
//  - worker (runNet): the search download to the book's list file, the list scan and the POST / PATCH /
//    DELETE requests. The list file is the only SD access of the worker.
//
// State (deleted on sign-out): /.crosspoint/bookfusion-hl/b<bookId>.map (atomic, SyncFiles),
// b<bookId>.rm (deletion evidence), b<bookId>.lst (search reply), pending.bin (books with push work).
// A map that cannot be read is never replaced by an empty one: a damaged file is kept aside as
// b<bookId>.map.bad (.bad1 ...), one written by a later firmware stays in place and the book's highlights
// wait.

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <BfhlPush.h>
#include <BfhlReconcile.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "BookFusionNet.h"

class ClippingStore;
class Epub;
struct Clipping;
namespace freeink {
class SecureHttpClient;
}

namespace bookfusion {

struct NetJob;
struct OpenBook;

namespace hlsync {

inline constexpr char kDir[] = "/.crosspoint/bookfusion-hl";
inline constexpr char kRecoveryDir[] = "/.crosspoint/bookfusion-recovery";
inline constexpr char kRecoveryFile[] = "/.crosspoint/bookfusion-recovery/removed-clippings.jsonl";
// The recovery file holds note and clipping text in plain form, so it does not grow without limit: a file
// that would pass kRecoveryMaxBytes becomes the one older generation (replacing the previous one) and a new
// file starts. At most about twice this much text stays on the card.
inline constexpr char kRecoveryOldFile[] = "/.crosspoint/bookfusion-recovery/removed-clippings.1.jsonl";
inline constexpr size_t kRecoveryMaxBytes = 256 * 1024;
inline constexpr size_t kMaxNetBooks = 2;
inline constexpr size_t kMaxListBytes = 6 * 1024 * 1024;
// Time the outbox refresh may spend on chapter passes (design 4.7; a pass already started finishes).
inline constexpr uint32_t kExitBudgetMs = 3000;
inline constexpr uint32_t kSleepBudgetMs = 1500;
inline constexpr uint32_t kManualBudgetMs = 3000;
inline constexpr size_t kParseSlice = 48;          // list elements read per reader loop
inline constexpr uint8_t kMaxAutoFailures = 3;     // failed deliveries before automatic ones pause (CONC-10)
inline constexpr uint32_t kMinHighlightMs = 4000;  // a job deadline closer than this skips highlight work
inline constexpr uint32_t kMinOpMs = 1500;         // ... and no request starts this close to it

// Network half of one book: built and applied on the main task, run by the worker.
struct NetBook {
  uint64_t bookId = 0;
  bool push = false;      // search, scan, then run the ops of `work`
  bool keepList = false;  // the reader reconciles from the list file afterwards
  hl::BookPush work;
  int searchStatus = 0;    // last search: HTTP status, a negative filestatus value, net::kLowMemory, net::kNotSent
  bool listSaved = false;  // the list file holds a 2xx reply fetched after the ops
  long totalCount = -1;    // total-count header of that reply (-1 when absent or not one plain number)
  // The search reply was larger than kMaxListBytes (the download stopped at the limit, or the content-length of
  // a reply that failed on the way said so) and was not kept.
  bool listTooLarge = false;
};

struct NetWork {
  uint8_t count = 0;
  bool manual = false;  // a reader follow-up the user asked for
  NetBook books[kMaxNetBooks];
  bool unauthorized = false;
  bool lowMemory = false;
  // B-M4: BookFusion answered 429 or 503: seconds automatic syncs should wait (0: it did not). The job stops
  // at that answer; what was not sent stays queued.
  uint32_t busySeconds = 0;
};

// ---- worker --------------------------------------------------------------------------------------
void runNet(NetWork& work, freeink::SecureHttpClient* session, const std::string& token, const net::AbortFn& stop,
            uint32_t deadlineMs);

// ---- main task -----------------------------------------------------------------------------------
// Signed in and "Highlights & notes" on.
bool enabled();
// This open book takes part (linked, state ready, map built, not a split book).
bool eligible(const Epub& epub, const OpenBook& book);
// A reader position job should keep its radio for a highlight follow-up (M6).
bool wantsFollowUp(const OpenBook& book);

// Reader follow-up job after the position step: optional push of this book (`allowPush`), then the
// search kept for the reconcile. `manual` refreshes the outbox first (the user asked now).
std::unique_ptr<NetWork> buildReaderWork(const Epub& epub, OpenBook& book, ClippingStore& store, bool manual,
                                         bool allowPush);
// Delivery jobs (exit, sleep, Home): the pending books (pending.bin), at most kMaxNetBooks. An automatic
// delivery leaves out books whose last kMaxAutoFailures deliveries failed.
size_t attachPending(NetJob& job, bool manual);
// Any job: applies push results to the maps, updates pending.bin, logs, removes unkept list files.
void applyNet(NetJob& job);
// A reader job that the reader will not handle (closed, cancelled): its kept list files go too.
void dropLists(const NetJob& job);

// A finished reader Highlights job: starts the sliced reconcile of the open book. Returns a toast text
// when the user asked and nothing can run (nullptr otherwise).
const char* beginReaderReconcile(const NetJob& job, const Epub& epub, OpenBook& book, ClippingStore& store);
bool reconcileActive();
// One chapter pass, or the final apply. Returns true when the clippings changed (redraw). `message`
// receives a toast text (nullptr: nothing to show); `status` tells whether it also belongs on the Settings
// status line (a manual sync, or an outcome to act on: other copy, clipping limit, deletions waiting).
bool stepReconcile(const Epub& epub, OpenBook& book, ClippingStore& store, bool canApply, const char*& message,
                   bool& status);
void endSession();

// Exit / before a manual push: queues local changes (no list), spending at most about budgetMs on
// chapter passes. True when push work is pending.
bool refreshOutbox(const Epub& epub, OpenBook& book, ClippingStore& store, uint32_t budgetMs);
bool hasPending();

// B-M4: BookFusion said "not now" (429 / 503) a short while ago: automatic syncs wait (SyncService::
// automaticGate()). A manual sync does not. The time is kept in /.crosspoint/bookfusion-hl/busy.bin so it
// holds across a sleep; without a clock it holds until the device sleeps.
bool serverBusy();

// Deletion evidence (ClippingStore hooks, m2). 0 when the book has no highlight map.
uint64_t evidenceFor(const ClippingStore& store, const Clipping& clipping);
void evidenceForAll(const ClippingStore& store, std::vector<uint64_t>& out);
void noteRemoved(const std::string& bookPath, const uint64_t* fps, size_t count);
// Key prefix of this book's BookFusion imports (scope + "bf"), empty when the book has no highlight map.
// Their deletions reach BookFusion through the map and the evidence, never through a clipping-sync
// tombstone (rehearsal F4: no sync would ever clear one).
std::string importKeyPrefix(const ClippingStore& store);

// Status text for the highlight half of a delivery result: a problem, else "synced · highlights: N" when
// the job changed highlights on BookFusion (nullptr: nothing to say about highlights).
const char* deliveryText(const NetJob& job);

}  // namespace hlsync
}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
