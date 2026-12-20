#pragma once

// Pure, clock-free BookFusion position sync rules (DESIGN.md §4). No I/O, no
// time source: callers pass trusted Unix seconds (0 = unknown) where needed,
// then persist the BookState with bookstate::save() when an apply*() or
// capture changed it.
//
// Typical flows (all on the main task; the worker only does HTTP):
//
// Open/wake (automatic pull):
//   load state; reconcileEdition(); if (!autoPullAllowed(state, now)) skip;
//   job started: notePullStarted(state, now); save; worker: [autoPushAllowed? guard GET + POST] GET;
//   (a pull cut off before its answer was applied: notePullDropped(state); save)
//   applyRemoteSeen(); classifyPull(state, getKind, remote):
//     NoRemotePosition/Unchanged  -> nothing
//     Echo                        -> applyEcho(); save
//     Decode                      -> decode remote.cfi (position layer), then
//                                    decideRemoteChange(inputs):
//       JumpSilently / Prompt->Continue -> jump, applyJump(), noteJumpStarted(); save;
//                                          once the page settles noteJumpLanded(); save
//       Prompt->Stay here               -> applyStayHere(); save
//       AlreadyThere                    -> applyJump() (no move); save
//       PromptPercentage->Continue      -> percent jump, applyPercentageJump(); save
//       PromptPercentage->Stay here     -> applyStayHere(); save
//       RefuseDifferentCopy             -> applyRefuse(state, remote, current local CFI);
//                                          save; status line
//       RetryLater                      -> nothing
//     NeedsRelink                 -> account needsRelink, stop automatic sync
//     RetryLater                  -> nothing
//
// Exit/sleep (push):
//   skip while unlandedJumpBlocksCapture(state, turned);
//   capturePosition(state, payload, now) -> save when captureChangedState();
//   delivery (sleep: bookstate::listPending() ids; skip unless autoPushAllowed()):
//   guard GET -> decideGuard(state, kind, remote, trigger): Post -> POST ->
//   applyPostResult(); save. Conflict -> applyConflict(); save (the next
//   open prompts). BookGone -> skip (automatic delivery of a gone id).

#include <cstdint>

#include "BookFusionApi.h"
#include "BookFusionBookState.h"

namespace bookfusion {
namespace policy {

inline constexpr int64_t kAutoPullMinIntervalSeconds = 20;

enum class Trigger : uint8_t { Auto, Manual };
// Account setting "When BookFusion is newer".
enum class OnNewer : uint8_t { Jump, Ask };

// ---- edition / rate limit ---------------------------------------------------

// Records the local fingerprint. If the state was created for a different
// local edition, resets syncedCfi, syncedLocalCfi, landPending, remoteUpdatedAt
// (and its CFI fingerprint), the refusal, pending and conflict (positions encoded
// against another edition are meaningless). Returns true when the state
// changed (save it).
bool reconcileEdition(BookState& state, const EditionFingerprint& local);

// Automatic pulls: not for a book whose id is gone (notFound), and not within
// 20 s of the previous pull of the same book. Unknown clock (now == 0), no
// previous pull, or a clock that went backwards: allowed. Manual pulls ignore
// this check.
bool autoPullAllowed(const BookState& state, int64_t nowEpoch);
// Call it once the job has started: a pull that never started must not use up the 20 s.
void notePullStarted(BookState& state, int64_t nowEpoch);
// A started pull whose answer was never applied (cancelled for a page layout, cut off by its
// deadline, Wi-Fi did not come up, the reader closed first): the next open or the retry may pull
// at once. Returns true when the state changed (save it).
bool notePullDropped(BookState& state);

// ---- reading comes first ------------------------------------------------------
// An automatic radio session takes about 40 KB of internal RAM from the reader. It starts only
// when the reader does not need that memory: no page is being laid out in the foreground, the
// background layout of the chapter has stopped (it runs a few pages ahead of the reader, then
// waits), and the reader is not short on memory already.

struct ReaderMemory {
  bool foregroundLayout = false;         // the render task is laying out a page now
  bool layoutWantsTick = false;          // the background layout still has pages to lay out near the reader
  bool layoutPausedForMemory = false;    // ... and waits for memory
  uint32_t internalFree = 0;             // free internal RAM now
  uint32_t layoutMinFree = 0;            // what a page layout needs (MemoryBudget::EPUB_TEXT_LAYOUT_MIN_FREE)
};
enum class AutoStart : uint8_t {
  Start,
  WaitLayout,  // a layout runs: look again soon
  WaitMemory,  // short on memory: no radio now, look again later
};
const char* autoStartName(AutoStart start);
AutoStart automaticStart(const ReaderMemory& memory);

// Look again this long after a layout took the radio from a sync, counted from the last page turn.
inline constexpr uint32_t kLayoutRetryMs = 5000;
// ... while a layout runs.
inline constexpr uint32_t kLayoutBusyRetryMs = 1000;
// ... after a gate that can pass later refused the automatic job of this open (low memory, the
// radio in use by another screen, the Wi-Fi backoff).
inline constexpr uint32_t kGateRetryMs = 60000;
// Time limit of one automatic job (open pull, title link, highlights, delivery after exit).
inline constexpr uint32_t kAutoJobDeadlineMs = 30000;

// millis() deadline `budgetMs` from `nowMs`. Never 0 (0 means "no deadline" to the jobs).
uint32_t jobDeadline(uint32_t nowMs, uint32_t budgetMs);

// ---- images left out for low memory ---------------------------------------------
// When memory is too low for an image while a chapter is laid out, the layout leaves out every
// image of the chapter from there on, and the finished layout is kept on the SD card. It is
// marked (Section::cachedLayoutLacksImages()), and the chapter is laid out again the next time
// it is opened with memory for images, so they return instead of staying missing. Reading comes
// first: never when the page to show is only known as a page number of the old layout (it would
// move), not twice in a row for one chapter, and only with memory for a whole layout.

struct ImageRestore {
  bool layoutLacksImages = false;  // the finished layout on the card was built without its images
  bool alreadyTried = false;       // the last chapter laid out again for this is this one
  bool pageFromOldLayout = false;  // the page to show is a page number of that layout
  bool imageAdmitted = false;      // memory admits an image now
  uint32_t internalFree = 0;       // free internal RAM now
  uint32_t largestBlock = 0;       // ... and its largest block
  uint32_t layoutMinFree = 0;      // what a layout that is not needed for reading asks for
  uint32_t layoutMinBlock = 0;     //   (MemoryBudget::OPTIONAL_EPUB_REBUILD_MIN_FREE, the layout floor)
};
// True when the chapter should be laid out again now to get its images back.
bool restoreImagesNow(const ImageRestore& restore);

// ---- unsent work ----------------------------------------------------------------
// A delivery cut short (File Transfer restarts the device, a radio screen takes the radio, the
// server did not answer) leaves its work on the SD card, but the request to deliver it is gone.
// So unsent work is looked for whenever Home comes to the front, which includes the first Home
// after a boot.

// Not again within this long of the last delivery of this boot that ran to its end (going to and
// fro between Home and another screen must not start a radio session each time).
inline constexpr uint32_t kHomeResendMinMs = 60000;

struct HomeResend {
  bool homeInFront = false;        // now
  bool homeWasInFront = false;     // at the last look
  bool deliveryRequested = false;  // a delivery is asked for already (the reader closed)
  bool deliveryRunning = false;    // ... or runs now
  uint32_t nowMs = 0;
  uint32_t lastDeliveryMs = 0;  // when the last delivery of this boot ended (0: none, or it was cut off)
};
// True when Home just came to the front and unsent work should be looked for.
bool homeResendDue(const HomeResend& resend);
// A pending push that look counts as unsent work: one an automatic delivery may send, and not one
// held back by a conflict (only opening the book settles that).
bool homeResendWanted(const BookState& state);

// Automatic delivery (exit to Home, sleep, the push before an automatic
// pull): only when a push is pending and the id is not known to be gone
// (notFound). Check it BEFORE bringing up Wi-Fi. Manual syncs ignore it.
bool autoPushAllowed(const BookState& state);

// ---- pull (DESIGN §4 Pull 1-6) ----------------------------------------------

enum class PullAction : uint8_t {
  NoRemotePosition,  // 1: 404 or no position at all; a pending push still gets sent
  // 2: same updated_at (and, when known, same CFI text) as remoteUpdatedAt,
  // and not a write this device refused (a refused write is Decode again)
  Unchanged,
  Echo,         // 3: remote cfi == syncedCfi or our pending cfi (our own push echoed): applyEcho()
  Decode,       // 4: remote changed (or was refused before); decode it, then decideRemoteChange()
  NeedsRelink,  // 401
  RetryLater,   // network/429/5xx/malformed/rejected
};
const char* pullActionName(PullAction action);
PullAction classifyPull(const BookState& state, api::ResultKind getKind, const api::ReadingPosition& remote);

// Position-layer decode result, collapsed for the policy.
enum class DecodeOutcome : uint8_t {
  Ok,
  Incompatible,  // no/invalid cfi, BadCfi, AssertionMismatch, EditionMismatch, OutOfRange, NotFound, Unsupported
  Transient,     // ReadFailed, NoMemory: try again on a later open
};

struct RemoteChangeInputs {
  Trigger trigger = Trigger::Auto;
  DecodeOutcome decode = DecodeOutcome::Incompatible;
  bool editionPlausible = false;  // remoteEditionPlausible(): chapter_index/ppib consistent with the local spine
  // localUnchangedSinceSync(): local position still equals the agreed one
  // (or no state yet and the book is at its start), no pending push.
  bool localUnchangedSinceSync = false;
  bool userTurnedPage = false;       // since this open
  OnNewer onNewer = OnNewer::Jump;   // account setting
  bool conflict = false;             // state.conflict
  bool targetIsCurrentPage = false;  // decoded target lies on the page shown now
  bool remoteHasPercentage = false;  // for the manual percentage fallback
};

enum class RemoteChangeAction : uint8_t {
  JumpSilently,         // 5: go there, toast "BookFusion: moved to N%"; then applyJump()
  Prompt,               // 5: kept-position dialog (CrossInk % of the decoded target)
  AlreadyThere,         // decoded target is on the current page: applyJump() without moving
  PromptPercentage,     // manual only: remote not decodable, offer BookFusion's percentage after a prompt
  RefuseDifferentCopy,  // 4: do not move; status "Position on BookFusion is from a different copy"; applyRefuse()
  RetryLater,           // transient decode failure: change nothing, try on a later open
};
const char* remoteChangeActionName(RemoteChangeAction action);
RemoteChangeAction decideRemoteChange(const RemoteChangeInputs& inputs);

// Rule 5's "local unchanged since sync": no pending push AND (the current
// local CFI equals syncedCfi or syncedLocalCfi; or a jump to syncedCfi never
// landed (landPending: the page shown is not where the user read); or, when
// nothing was ever agreed (syncedCfi empty), the local position is the book
// start).
bool localUnchangedSinceSync(const BookState& state, const char* currentLocalCfi, bool localAtBookStart);

// CrossInk's own reading position looks lost (Clear Reading Cache, the book
// deleted and downloaded again, an unreadable progress file): an agreed
// position exists (syncedCfi), nothing is pending, the book opened at its
// start, that start is not the agreed position, and no page was turned in this
// open. Then the start page must not become a push (it would move every other
// device back to the start, unasked): the reader skips the capture, and the
// pull restores the agreed position (decoding syncedCfi) even when the remote
// is unchanged (PullAction::Unchanged/Echo).
bool localProgressLost(const BookState& state, const char* currentLocalCfi, bool localAtBookStart, bool userTurnedPage);

// Bookkeeping after a successful GET: a 2xx proves the id exists (clears notFound).
void applyRemoteSeen(BookState& state, api::ResultKind getKind, const api::ReadingPosition& remote);
// Every apply* below except applyRefuse records the remote write as accounted
// for (remoteUpdatedAt plus its CFI fingerprint) and ends any refusal.
// Rule 3: remoteUpdatedAt = updated_at.
void applyEcho(BookState& state, const api::ReadingPosition& remote);
// Rule 6 (jump / Continue / AlreadyThere): remoteUpdatedAt = updated_at,
// syncedCfi = remote cfi, syncedLocalCfi = landedLocalCfi (nullable: this
// device's encoding of the page it landed on), pending and conflict cleared.
// With a landedLocalCfi the device is already there (landPending cleared);
// without one the jump's landing is still to come (noteJumpStarted()).
void applyJump(BookState& state, const api::ReadingPosition& remote, const char* landedLocalCfi);

// ---- jump landing (BookState::landPending) ------------------------------------
//
// A jump to the agreed position (syncedCfi) is not finished when the reader
// moves: a chapter that is not laid out yet takes seconds on the device, and
// the page the jump settles on is recorded afterwards (syncedLocalCfi).
// landPending marks the time in between, persisted, so a jump cut short by a
// restart or a crash never turns the page CrossInk reopened on into a push.

// The reader started a jump to syncedCfi (save the state before the chapter
// is laid out).
void noteJumpStarted(BookState& state);
// The jump settled. `landedLocalCfi` is this device's encoding of the page it
// settled on: recorded as syncedLocalCfi (opening and closing there pushes
// nothing) when an agreed position exists and nothing is pending. nullptr:
// nothing to record (the user turned a page or left the chapter first, so
// their page is captured as usual). Returns true when the state changed.
bool noteJumpLanded(BookState& state, const char* landedLocalCfi);
// The layout stalled before the jump's target page was laid out (no new page
// for a while): the page shown is short of the target and is not recorded as
// the landing. The jump stays open (landPending kept: save the state). Closing
// the book there pushes nothing and the next open goes to syncedCfi again; a
// page turn ends it (unlandedJumpBlocksCapture()). Returns true when it stays
// open. False (a push captured since, or no agreed position): the landing is
// ended with nothing recorded, as noteJumpLanded(state, nullptr) does.
bool noteJumpStalled(BookState& state);
// Capture rule while a jump never landed (landPending: cut short in an earlier
// session, or stalled in this one): the page shown is not a reading position
// unless the user turned a page since. True = skip the capture; on false with
// landPending set, the caller ends it with noteJumpLanded(state, nullptr) and
// captures.
bool unlandedJumpBlocksCapture(const BookState& state, bool userTurnedPage);
// Rule 6 (Stay here): remoteUpdatedAt = updated_at, conflict cleared, and the
// agreed position is cleared (syncedCfi/syncedLocalCfi) so the local position
// is pushed on exit even if the user does not turn a page: it wins by choice.
// A pending push is kept.
void applyStayHere(BookState& state, const api::ReadingPosition& remote);
// Manual percentage fallback accepted: like Stay here, but the old pending
// push is dropped (the reader moved; exit captures the new position).
void applyPercentageJump(BookState& state, const api::ReadingPosition& remote);
// Rule 4 refusal (RefuseDifferentCopy). `currentLocalCfi` is this device's
// encoding of the page shown now. The remote write is recorded as REFUSED
// (BookState::refused), not agreed:
//  - opening and closing without reading pushes nothing (capturing
//    currentLocalCfi again is "unchanged"), so a position we cannot place
//    never gets overwritten by an unread book start or an old page;
//  - a pending push captured before the refusal is dropped: it predates (or
//    cannot be ordered against) the foreign write, so it must not overwrite
//    it unseen;
//  - a push captured afterwards (the user read on here after being told) is
//    sent: the guard treats the refused write as accounted for, so the book
//    is not blocked forever;
//  - a pull of the same write is still Decode, so a manual sync can offer
//    the percentage prompt (its Continue/Stay here ends the refusal).
// Refusing the same write again changes nothing (a push captured after the
// first refusal is kept). Without a valid currentLocalCfi nothing is recorded
// and the guard keeps reporting Conflict, as DESIGN §4 does. Returns true when
// the state changed (save it).
bool applyRefuse(BookState& state, const api::ReadingPosition& remote, const char* currentLocalCfi);

// ---- push (DESIGN §4 Push 1-3) ----------------------------------------------

enum class CaptureAction : uint8_t {
  Skipped,         // no valid CFI (encode failed): nothing captured
  Unchanged,       // 1: equals the agreed (or refused-at) position and nothing pending
  AlreadyPending,  // same CFI already pending
  ClearedPending,  // back at the agreed (or refused-at) position: the pending push (and conflict) dropped
  StoredPending,   // 2: pending = L (save BEFORE any network)
};
const char* captureActionName(CaptureAction action);
// Rule 1-2 at reader exit / before a manual sync. Mutates `state`.
CaptureAction capturePosition(BookState& state, const api::PositionPayload& local, int64_t nowEpoch);
inline bool captureChangedState(CaptureAction action) {
  return action == CaptureAction::ClearedPending || action == CaptureAction::StoredPending;
}

enum class GuardAction : uint8_t {
  NothingPending,  // nothing to send
  Post,            // POST state.pending
  Conflict,        // 3: someone else wrote since we last looked: do NOT post; applyConflict()
  NeedsRelink,     // 401 on the guard GET
  RetryLater,      // guard GET failed (network/429/5xx/malformed/rejected): keep pending
  BookGone,        // automatic delivery for a notFound id: do NOT post (a manual sync may)
};
const char* guardActionName(GuardAction action);
// Rule 3 guard: decide from the guard GET whether the pending push may be
// sent. Automatic deliveries of a notFound book get BookGone (better: skip
// them before any network with autoPushAllowed()); Manual ones may retry.
GuardAction decideGuard(const BookState& state, api::ResultKind getKind, const api::ReadingPosition& remote,
                        Trigger trigger = Trigger::Auto);
void applyConflict(BookState& state);

enum class PostOutcome : uint8_t {
  Synced,  // 2xx: syncedCfi = posted, remoteUpdatedAt = response.updated_at if any, pending cleared
  // 404: notFound = true; the pending push is kept for a manual sync but no
  // longer delivered automatically (save() takes the book out of pending.json)
  BookGone,
  NeedsRelink,  // 401: account needsRelink, stop all automatic sync; pending kept
  RetryLater,   // network/429/5xx: pending kept
  Rejected,     // other status (400/403/422...): pending kept, report it
};
const char* postOutcomeName(PostOutcome outcome);
// `postedCfi` is the CFI that was sent. The pending push is only cleared when
// it still holds that CFI (a newer capture made meanwhile is kept for the
// next delivery). Mutates `state`.
PostOutcome applyPostResult(BookState& state, api::ResultKind postKind, const api::PostResponse& response,
                            const char* postedCfi);

}  // namespace policy
}  // namespace bookfusion
