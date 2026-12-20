#pragma once

// BookFusion sync orchestrator (DESIGN.md §5.2-5.6). Main task only.
//
// - Gates automatic network jobs (§5.3): signed in and not needing a re-link,
//   battery >= 20 %, a saved Wi-Fi network, TLS heap floor, no Wi-Fi backoff.
// - Reading comes first: a page layout takes the radio's memory back from any
//   job (beginLayout()), and no job starts while a page is being laid out.
// - Owns the open book's identity (sidecar), BookState and SpineCfiMap
//   (cached as <book cache>/bfspine.bin) while an EPUB reader is open.
// - Starts NetJobs on the static worker and applies their push results to the
//   saved BookStates; the reader applies pull results (it moves the page).
// - Synchronous paths: deliverOnSleep() from ActivityManager::goToSleep() and
//   the "sync now" / "sync & sleep" shortcuts outside the reader.
//
// Positions are never posted from an encode status other than Ok.

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <BookFusionBookState.h>
#include <BookFusionPosition.h>
#include <BookFusionSidecar.h>
#include <BookFusionSyncPolicy.h>
#include <I18n.h>
#include <Memory.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "BookFusionSyncWorker.h"

class Epub;
class GfxRenderer;

namespace bookfusion {

inline constexpr uint16_t kMinBatteryPercent = 20;
inline constexpr uint32_t kWifiBackoffSeconds = 10 * 60;
inline constexpr uint32_t kSleepWifiConnectMs = 8000;
inline constexpr uint32_t kSleepDeadlineMs = 10000;
inline constexpr uint32_t kManualDeadlineMs = 20000;
inline constexpr uint32_t kHighlightsDeadlineMs = 45000;  // a manual highlight follow-up (search, ops, search)
// A page layout waits this long for a sync it stopped to switch the radio off (a cancelled job is off within
// a few hundred ms), and up to kLayoutYieldMaxMs while the heap is still under the layout floor (a job stuck
// in DNS or a TCP connect, which do not poll the cancel: its request timeout is 8 s).
// What a page layout needs free in internal RAM (MemoryBudget::EPUB_TEXT_LAYOUT_MIN_FREE: checked where the
// reader hooks include both).
inline constexpr uint32_t kLayoutMinFreeBytes = 44U * 1024U;
inline constexpr uint32_t kLayoutYieldMs = 2000;
inline constexpr uint32_t kLayoutYieldMaxMs = 10000;

// Ok: allowed (or, from start*(), started). Skipped: nothing to do (rate limit,
// setting, not linked). The rest name the gate that failed. RadioBusy: another
// owner holds the radio (net::radioHeldByOther()).
enum class Gate : uint8_t {
  Ok,
  Skipped,
  SignedOut,
  NeedsRelink,
  LowBattery,
  NoWifi,
  LowMemory,
  WifiBackoff,
  Busy,
  RadioBusy,
  ServerBusy,  // BookFusion answered 429 / 503 a short while ago (hlsync::serverBusy()): automatic syncs wait
};
const char* gateName(Gate gate);
// Toast/status text for a failed gate (nullptr for Ok).
const char* gateMessage(Gate gate);

// The EPUB open in the reader (one at a time).
struct OpenBook {
  std::string path;
  uint32_t pathHash = 0;
  sidecar::ReadStatus identity = sidecar::ReadStatus::Missing;
  uint64_t bookId = 0;
  bool stateReady = false;  // state loaded (or defaults for a new book) and safe to save
  BookState state;
  SpineCfiMap map;
  bool mapTried = false;
  bool mapReady = false;
  EditionFingerprint edition;

  // Reader session flags.
  bool pullChecked = false;      // the automatic pull of this open was decided
  bool manualAfterLink = false;  // a manual sync waits for the title link
  bool manualSyncNext = false;   // run the manual sync once the title-link job is released
  bool restoreAgreed = false;    // the decision in progress restores syncedCfi (local progress lost)
  int openSpine = -1;            // page shown when the pull was decided (userTurnedPage)
  int openPage = -1;
  unsigned long retryAtMs = 0;     // next automatic start attempt while the worker is busy
  // Reading first: a page layout took the radio from this open's sync. The work below runs again once no
  // page was turned for policy::kLayoutRetryMs (quietUntilMs, pushed on by every page turn).
  unsigned long quietUntilMs = 0;  // 0: no wait
  int quietSpine = -1;             // the page shown when quietUntilMs was last set
  int quietPage = -1;
  bool manualRetry = false;     // ... a manual sync: run it again
  bool gateSkipLogged = false;  // the refused gate of this open's automatic job is in sync.log (once)
  bool jumpRefinePending = false;  // refine a jump by source offset as the section is laid out
  int jumpSpine = -1;
  uint32_t jumpSourceOffset = 0;
  uint32_t jumpLayoutOffset = 0;
  // The refine window opens when the jump target is first on screen (jumpShownPage set): the refine stops
  // when no page was laid out until jumpIdleUntilMs; a rebuild's catch-up counts until jumpCatchUpUntilMs.
  int jumpShownPage = -1;  // page the jump put on screen (-1: not yet); another page there = the user moved
  uint16_t jumpBuiltPages = 0;
  unsigned long jumpIdleUntilMs = 0;
  unsigned long jumpCatchUpUntilMs = 0;
  bool landPending = false;          // record syncedLocalCfi once the jump settles
  bool relandChecked = false;        // an unlanded jump of an earlier session (BookState::landPending) was handled
  bool highlightsAfterLand = false;  // the highlight follow-up waits until the jump has landed
  bool highlightsAfterLandManual = false;
  unsigned long highlightsRetryAtMs = 0;  // ... looks again then (the reader is short on memory)
  bool promptOpen = false;

  // Scratch for the reader hooks (too large for a task stack).
  EncodedPosition encoded;
  DecodedPosition decoded;
  api::ReadingPosition remote;  // the remote write a prompt is about
};

// What one item's push did (for toasts, status and the log).
enum class PushOutcome : uint8_t { None, Synced, Conflict, NeedsRelink, RetryLater, BookGone, Rejected };
const char* pushOutcomeName(PushOutcome outcome);

class SyncService {
 public:
  static SyncService& instance();

  // ---- gates -----------------------------------------------------------------
  Gate automaticGate() const;
  Gate manualGate() const;

  // ---- open book (EPUB reader) -------------------------------------------------
  // Resolves the book's identity and loads its state, once per open. nullptr
  // when signed out, the sidecar is unreadable or out of memory.
  OpenBook* beginBook(const Epub& epub);
  OpenBook* book() { return book_.get(); }
  // Identity found (sidecar or title link): loads the book's state.
  bool linkBook(uint64_t bookId);
  void endBook();
  // Loads (or builds and caches) the SpineCfiMap and reconciles the edition.
  bool ensureMap(const Epub& epub);
  bool saveBookState();
  // Encodes a CrossInk position of the open book. Ok only when usable.
  Status encode(const Epub& epub, int spineIndex, bool chapterStart, uint32_t sourceOffset, EncodedPosition& out);
  Status decode(const Epub& epub, const char* cfi, DecodedPosition& out);
  static policy::DecodeOutcome decodeOutcome(Status status);

  // ---- jobs --------------------------------------------------------------------
  // Automatic pull on open/wake (job OpenPull, push of a pending position first).
  Gate startOpenPull(int64_t now);
  // Reader "sync now": push (Trigger::Manual) then pull.
  Gate startManual();
  // Title link for the open book without a sidecar.
  Gate startTitleLink(const Epub& epub, bool manual);
  // Exit to Home: deliver pending pushes once the worker is free (poll()).
  void requestExitDelivery() { exitDeliveryRequested_ = true; }
  bool readerJobRunning() const { return jobKindInFlight_ != JobKind::Delivery && worker().busy(); }
  // A reader job is running, or finished and not released yet.
  bool readerJobPending() const { return readerJobReady_ || readerJobRunning(); }
  // A finished OpenPull/Manual/TitleLink job for the reader (push half already
  // applied); release it with finishJob(). nullptr while none.
  NetJob* takeReaderJob();
  // `keepRadio`: a radio the job kept (NetJob::radioKept) stays up for startHighlights(); otherwise it is
  // torn down here.
  void finishJob(bool keepRadio = false);
  // Highlight follow-up of a reader position job (stage 2, M6). Takes a radio kept by finishJob(true) and
  // releases it when the job cannot start.
  Gate startHighlights(std::unique_ptr<hlsync::NetWork> work, bool manual);
  void releaseRadio();
  // No job in the worker or waiting for the reader, and no kept radio.
  bool idle() const { return !worker().busy() && !job_ && !radioHeld_; }

  // ---- reading comes first -----------------------------------------------------
  // The render task, around a page layout in the foreground (a chapter or page that is not laid out yet).
  // beginLayout(): no job starts until endLayout(); a running job is cancelled and a kept radio switched off,
  // without the 5 s wait of cancelAndWait(); waits (kLayoutYieldMs, kLayoutYieldMaxMs) until the radio is off.
  void beginLayout();
  void endLayout();
  bool layoutActive() const { return layoutDepth_.load(std::memory_order_acquire) > 0; }
  // The render task, after a layout ran short of memory: true when a BookFusion radio session was on at some
  // time since `stamp` (radioStamp()) and is off now (waits up to kLayoutYieldMaxMs for that): lay the page
  // out again instead of restarting. False: the radio is not the reason, or it is still on.
  bool radioTookLayoutMemory(uint32_t stamp);
  // Any task: a value for radioTookLayoutMemory(stamp), taken now.
  static uint32_t radioStamp();
  // The open book's pull was started but its answer never applied (policy::notePullDropped()).
  void notePullDropped();

  // Main loop: applies finished jobs that are not the reader's and starts the
  // after-exit delivery when the worker is free and `deliveryAllowed` (the
  // Home screen is in front: DESIGN §5.4 "after reader exit to Home"). Unsent
  // work of an earlier delivery that was cut short is delivered too when Home
  // comes to the front, which includes the first Home after a boot
  // (policy::homeResendDue()). When
  // `radioScreen` (an ESP-NOW or hotspot screen took the radio), a running job
  // is revoked and cancelled without waiting.
  void poll(bool deliveryAllowed, bool radioScreen);
  // Cancels the running job and waits (bounded) until the worker is idle. The
  // finished job's push results are applied; a reader job's pull half is
  // dropped. On a timeout the radio is revoked from the job
  // (net::revokeRadio()), so the caller may take it; a job that was already
  // revoked is not waited for again. `callerTakesRadio` false (the reader
  // closing, sign-out): nobody takes the revoked radio, so it is switched off
  // once that job has ended (poll()).
  void cancelAndWait(bool callerTakesRadio = true);
  // ActivityManager::goToSleep(): synchronous delivery of pending pushes.
  void deliverOnSleep();
  // "sync & sleep": deliver on the next sleep even when closing sync is Manual.
  void forceDeliveryOnNextSleep() { forceSleepDelivery_ = true; }
  // Shortcuts outside the reader. Returns true when handled.
  bool syncOutsideReader(GfxRenderer& renderer);

  // ---- results -------------------------------------------------------------------
  // Push half of an item applied to `state` (applyRemoteSeen, guard, POST).
  PushOutcome applyPush(BookState& state, const NetItem& item);
  void noteWifiFailure(const NetJob& job);
  void markNeedsRelink();
  void setStatus(const char* text);
  void logItem(const NetJob& job, const NetItem& item, const char* decision);
  void logJob(const NetJob& job, uint64_t bookId, int httpStatus, const char* decision);

  // ---- reader toast ----------------------------------------------------------------
  // The render task reads the toast while it draws a page. setToastText()
  // writes the buffer and is called under RenderLock only; clearToast() only
  // hides it (atomic), so it is safe from any task without the lock.
  void setToastText(const char* text, bool sticky);  // copies (formatted texts)
  void clearToast() { toastVisible_.store(false, std::memory_order_release); }
  const char* toast() const { return toastVisible_.load(std::memory_order_acquire) ? toast_ : nullptr; }
  bool toastSticky() const { return toastSticky_; }
  unsigned long toastShownAt() const { return toastShownAt_; }

 private:
  SyncService() = default;
  static SyncWorker& worker() { return SyncWorker::instance(); }
  NetJob* newJob(JobKind kind);
  bool prepareCommon(NetJob& job);
  bool startJob(JobKind kind);
  // Applies the push halves to the per-book states and logs them. An automatic
  // push the server refused (404: book gone, or another 4xx) also sets the
  // status line; manual syncs report their own result.
  void applyPushResults(NetJob& job);
  void handleFinished(NetJob* job);
  void startExitDelivery();
  size_t fillPendingItems(NetJob& job, policy::Trigger trigger, bool honourAutoPush);
  // The job was built for the account signed in now. Results of another
  // account, or of a session signed out meanwhile, are dropped.
  static bool jobAccountCurrent(const NetJob& job);
  // One sync.log line for a delivery that did not start.
  static void logSkip(JobKind kind, const char* reason);
  // Toast/popup/status text for a finished delivery job.
  static const char* deliveryMessage(const NetJob& job);
  // sync.log line of a radio session that went off and was not logged yet (synclog::appendSession()).
  void logRadioSession(JobKind kind, uint64_t bookId);
  // Any task: cancels the running job, has a kept radio switched off and waits until the radio session is
  // closed (see kLayoutYieldMs). `maxMs` 0: the two-step wait of beginLayout(). True when a session was on.
  bool takeRadioForLayout(uint32_t maxMs);
  // Marks a collected job that a page layout cancelled (NetJob::yieldedToLayout).
  void noteCollected(NetJob& job);
  // A pull job whose answer is dropped: its book may pull again at once.
  void dropPull(const NetJob& job);
  // A radio revoked from a cut-off job that nobody took (cancelAndWait(false)): off, once the job has ended.
  void switchOffOrphanRadio();
  // SD: a pending position an automatic delivery may send, or queued highlight work (policy::homeResendWanted()).
  bool unsentWorkWaits();
  // A Delivery job ended (ran to its end, or was cut off: `cutOff`).
  void noteDeliveryEnded(bool cutOff);

  HeapObject<OpenBook> book_;
  HeapObject<NetJob> job_;
  JobKind jobKindInFlight_ = JobKind::Delivery;
  bool readerJobReady_ = false;
  bool beginFailed_ = false;
  bool exitDeliveryRequested_ = false;
  bool homeInFront_ = false;        // Home was in front at the last poll()
  uint32_t lastDeliveryMs_ = 0;     // policy::HomeResend::lastDeliveryMs
  bool deliveryCutOff_ = false;     // the running Delivery job was cancelled by another radio owner
  bool radioHeld_ = false;            // a reader job kept its radio for the highlight follow-up
  unsigned long keptRadioSince_ = 0;  // a finished, untaken reader job holds its radio since (0: none)
  bool forceSleepDelivery_ = false;
  bool revokedOrphan_ = false;              // a revoked radio nobody took: switchOffOrphanRadio()
  std::atomic<int> layoutDepth_{0};         // foreground layouts in progress (render task)
  std::atomic<bool> layoutYield_{false};    // a layout cancelled the running job (noteCollected())
  uint32_t loggedRadioSession_ = 0;  // net::RadioSession::id of the last session logged
  char toast_[96] = {};
  std::atomic<bool> toastVisible_{false};
  bool toastSticky_ = false;
  unsigned long toastShownAt_ = 0;
};

}  // namespace bookfusion

#define BFSYNC bookfusion::SyncService::instance()

#endif  // CROSSINK_BOOKFUSION
