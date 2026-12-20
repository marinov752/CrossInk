// BookFusion hooks of EpubReaderActivity (DESIGN.md §5.4): pull after the
// first page is shown, jump or prompt on the main task under RenderLock,
// capture on exit, manual sync. Declared in EpubReaderActivity.h under
// CROSSINK_BOOKFUSION; the reader calls them from small inserted hunks.

#include "bookfusion/BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <BookFusionPageSearch.h>
#include <BookFusionPosition.h>
#include <BookFusionSidecar.h>
#include <BookFusionStore.h>
#include <BookFusionSyncPolicy.h>
#include <BookFusionTimeText.h>
#include <BookFusionTitleMatch.h>
#include <Epub/Page.h>
#include <Epub/blocks/TextBlock.h>
#include <I18n.h>
#include <Logging.h>
#include <MemoryBudget.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "GlobalActions.h"
#include "SilentRestart.h"
#include "activities/RenderLock.h"
#include "activities/home/RecentBookProgress.h"
#include "activities/reader/BackgroundBuildMemoryGuard.h"
#include "activities/reader/EpubReaderActivity.h"
#include "activities/reader/EpubReaderUtils.h"
#include "bookfusion/BookFusionHighlights.h"
#include "bookfusion/BookFusionPromptActivity.h"
#include "bookfusion/BookFusionSyncLog.h"
#include "bookfusion/BookFusionSyncService.h"

namespace {

using bookfusion::Gate;
using bookfusion::JobKind;
using bookfusion::NetItem;
using bookfusion::NetJob;
using bookfusion::OpenBook;
using bookfusion::PushOutcome;
namespace api = bookfusion::api;
namespace policy = bookfusion::policy;

constexpr const char* TAG = "BFSYNC";
constexpr unsigned long kRetryMs = 1000;
// A jump's refine waits for the chapter layout while it makes progress: a fresh chapter with an SD font and
// hyphenation lays out page by page, seconds each, on the X4 Pro. It stops kRefineIdleMs after the last new
// page (a stuck layout). A rebuild over a partial cache adds no page until it has passed the cached ones;
// it counts as progress for kRefineCatchUpMaxMs after the target was first shown, no longer.
constexpr unsigned long kRefineIdleMs = 20000;
constexpr unsigned long kRefineCatchUpMaxMs = 300000;
constexpr size_t kPromptBodyBytes = 128;

int64_t nowEpoch() { return trustedtime::trustedNow(); }

bool reached(const unsigned long now, const unsigned long at) { return static_cast<long>(now - at) >= 0; }

#ifdef SIMULATOR
// Simulator only, opt-in (test/bookfusion_e2e s14b): CROSSINK_SIM_BF_JUMP_KEEPS_RADIO=1 starts the highlight
// follow-up on the kept radio while a jump's chapter is still being laid out, as before the landing fix, so
// the low-heap restart of that layout can be tested. Unset: no effect.
bool simJumpKeepsRadio() {
  const char* value = std::getenv("CROSSINK_SIM_BF_JUMP_KEEPS_RADIO");
  return value && value[0] == '1';
}
#endif

// Smallest known word source offset of a page's text lines.
bool scanFirstSource(const PageTextLine& line, void* context) {
  auto* first = static_cast<uint32_t*>(context);
  const TextBlock* block = line.block;
  if (!block) return true;
  for (uint16_t i = 0; i < block->wordCount(); ++i) {
    const TextBlock::SourceRange range = block->wordSourceRange(i);
    if (range.known() && range.start < *first) *first = range.start;
  }
  return true;
}

// "BookFusion, 9:41 AM" (or just "BookFusion" without a time). Kept out of
// bookFusionPrompt() so its std::tm and std::string do not share that frame.
__attribute__((noinline)) void formatRemoteDevice(char* out, const size_t outSize, const int64_t updatedAtEpoch) {
  std::tm parts = {};
  if (updatedAtEpoch > 0 &&
      bookfusion::localTimeParts(static_cast<uint32_t>(updatedAtEpoch), SETTINGS.clockUtcOffsetQ, parts)) {
    const std::string clock =
        bookfusion::formatClock(parts.tm_hour, parts.tm_min, SETTINGS.clockFormat == 1, tr(STR_AM), tr(STR_PM));
    snprintf(out, outSize, "%s, %s", tr(STR_BOOKFUSION), clock.c_str());
    return;
  }
  snprintf(out, outSize, "%s", tr(STR_BOOKFUSION));
}

// Builds the kept-position dialog ("Progress found Continue from N% (BookFusion,
// 10:32)?", as ConfirmationActivity joins heading and body). Separate from
// bookFusionPrompt() so the text buffers do not share the frame of the result
// callback set-up.
__attribute__((noinline)) std::unique_ptr<BookFusionPromptActivity> makeRemotePrompt(GfxRenderer& renderer,
                                                                                     MappedInputManager& mappedInput,
                                                                                     const int percent,
                                                                                     const int64_t updatedAtEpoch) {
  char device[48];
  formatRemoteDevice(device, sizeof(device), updatedAtEpoch);
  std::string text(tr(STR_PROGRESS_FOUND));
  const size_t bodyAt = text.size() + 1;
  text.resize(bodyAt + kPromptBodyBytes, '\0');
  text[bodyAt - 1] = ' ';
  snprintf(&text[bodyAt], kPromptBodyBytes, tr(STR_KEPT_POSITION_FORMAT), std::clamp(percent, 0, 100), device);
  text.resize(std::strlen(text.c_str()));
  return makeUniqueNoThrow<BookFusionPromptActivity>(renderer, mappedInput, std::move(text));
}

bool wifiFailed(const NetJob& job) { return !bookfusion::net::wifiUsable(job.wifiResult); }

// ---- heap restart (safety net) --------------------------------------------------------------------------------
// Should a radio session still leave the internal heap split (enough free memory, no 32 KB block), the reader
// would lay out every new page in the foreground, an "Indexing" screen every page or two, until a reboot. Then
// the reader restarts once into the same page (bookFusionHeapRestart()). The reopened book skips its automatic
// pull, so the restart cannot repeat: that pull and its highlights ran seconds before. At most once per boot
// and book; the token below carries the book across the restart.
constexpr unsigned long kHeapSplitHoldMs = 3000;      // a split that lasts, not a passing allocation
constexpr unsigned long kHeapCheckMs = 500;           // the watch looks this often (a session ran, not settled)
constexpr unsigned long kLayoutWaitSettledMs = 1000;  // a layout waiting for memory this long is settled
constexpr uint32_t kHeapRestartMagic = 0x42464852;    // "BFHR"
bool heapRestartUsed = false;                         // this boot restarted for the heap, or opened after one

#ifdef SIMULATOR
// The simulator restarts by re-exec: the environment carries the token as RTC memory would.
constexpr char kHeapRestartEnv[] = "CROSSINK_SIM_BF_HEAP_RESTART";

void armHeapRestart(const uint32_t pathHash) {
  char value[16];
  snprintf(value, sizeof(value), "%08lx", static_cast<unsigned long>(pathHash ^ kHeapRestartMagic));
  setenv(kHeapRestartEnv, value, 1);
}

void disarmHeapRestart() { unsetenv(kHeapRestartEnv); }

bool consumeHeapRestart(const uint32_t pathHash) {
  const char* value = std::getenv(kHeapRestartEnv);
  const bool armed = value && std::strtoul(value, nullptr, 16) == (pathHash ^ kHeapRestartMagic);
  disarmHeapRestart();
  return armed;
}
#else
RTC_NOINIT_ATTR uint32_t heapRestartMagic;
RTC_NOINIT_ATTR uint32_t heapRestartPathHash;

void armHeapRestart(const uint32_t pathHash) {
  heapRestartPathHash = pathHash;
  heapRestartMagic = kHeapRestartMagic;
}

void disarmHeapRestart() {
  heapRestartMagic = 0;
  heapRestartPathHash = 0;
}

bool consumeHeapRestart(const uint32_t pathHash) {
  const bool armed = heapRestartMagic == kHeapRestartMagic && heapRestartPathHash == pathHash;
  disarmHeapRestart();
  return armed;
}
#endif

// Stage 2: the highlight job that follows a reader position job on the radio it kept (M6: the position
// result is applied first, so the open jump never waits for highlights).
void startHighlightsFollowUp(const Epub& epub, OpenBook& book, const bool manual) {
  namespace hlsync = bookfusion::hlsync;
  auto& sync = BFSYNC;
  std::unique_ptr<hlsync::NetWork> work;
  if (!BOOKFUSION_STORE.getNeedsRelink() && hlsync::enabled() && !book.promptOpen) {
    std::optional<RenderLock> lock;
    if (!RenderLock::heldByCurrentTask()) lock.emplace();
    work = hlsync::buildReaderWork(epub, book, CLIPPINGS, manual, manual || BOOKFUSION_STORE.autoDeliveryEnabled());
  }
  const Gate gate = sync.startHighlights(std::move(work), manual);
  if (gate != Gate::Ok && gate != Gate::Skipped) {
    const bookfusion::net::HeapSample heap = bookfusion::net::sampleHeap();
    char decision[24];
    snprintf(decision, sizeof(decision), "skip:%s", bookfusion::gateName(gate));
    bookfusion::synclog::append(bookfusion::jobKindName(JobKind::Highlights), book.bookId, 0, decision, heap, heap);
  }
}

// Toast text for a manual job whose Wi-Fi did not come up (nullptr: cancelled, say nothing).
const char* wifiFailureMessage(const NetJob& job) {
  switch (job.wifiResult) {
    case bookfusion::net::WifiResult::RadioBusy:
      return tr(STR_BOOKFUSION_RADIO_BUSY);
    case bookfusion::net::WifiResult::Failed:
      return tr(STR_BOOKFUSION_WIFI_FAILED);
    default:
      return nullptr;
  }
}

}  // namespace

const char* EpubReaderActivity::bookFusionToastText() const { return BFSYNC.toast(); }

void EpubReaderActivity::bookFusionToast(const char* text, const bool sticky) {
  if (!text) return;
  std::optional<RenderLock> lock;
  if (!RenderLock::heldByCurrentTask()) lock.emplace(*this);
  BFSYNC.setToastText(text, sticky);
  requestUpdate();
}

void EpubReaderActivity::bookFusionCancelNetwork() { BFSYNC.cancelAndWait(); }

uint32_t EpubReaderActivity::bookFusionPageFirstSource(const int page) {
  if (!section || page < 0 || page >= section->pageCount) return UINT32_MAX;
  const auto loaded = section->loadPage(page);
  if (!loaded) return UINT32_MAX;
  uint32_t first = UINT32_MAX;
  loaded->forEachTextLine(scanFirstSource, &first);
  return first;
}

// The page showing `sourceOffset` (bookfusion::pagesearch::findPage(): the
// candidate from the layout offset, the pages within ±8, then a binary
// search; the layout estimate when no page there has a known source range).
// `retry` is set when the answer may lie in pages not laid out yet. The
// caller holds RenderLock.
std::optional<uint16_t> EpubReaderActivity::bookFusionFindPage(const uint32_t sourceOffset, const uint32_t layoutOffset,
                                                               bool& retry) {
  retry = false;
  if (!section) return std::nullopt;
  const int count = section->pageCount;
  const bool complete = !section->isBuilding() && !section->isPartial();
  const int center =
      count > 0 ? std::min<int>(count - 1, section->getPageForVisibleTextOffset(layoutOffset).value_or(count - 1)) : 0;
  const bookfusion::pagesearch::Result result = bookfusion::pagesearch::findPage(
      count, complete, center, sourceOffset, [this](const int page) { return bookFusionPageFirstSource(page); });
  retry = result.retry;
  if (result.page < 0) return std::nullopt;
  return static_cast<uint16_t>(result.page);
}

// The first page of the book's text, where CrossInk opens a book without
// saved progress. The caller holds RenderLock.
bool EpubReaderActivity::bookFusionAtBookStart() const {
  return epub && section && section->currentPage == 0 &&
         currentSpineIndex <= std::max(0, epub->getSpineIndexForTextReference());
}

// policy::localProgressLost() for the page shown now (`localCfi`, its
// encoding). The caller holds RenderLock.
bool EpubReaderActivity::bookFusionLocalLost(const char* localCfi) {
  const OpenBook* book = BFSYNC.book();
  if (!book || !section) return false;
  // openSpine < 0: the first loop pass never ran, so nothing was shown or read.
  const bool turned =
      book->openSpine >= 0 && (currentSpineIndex != book->openSpine || section->currentPage != book->openPage);
  return policy::localProgressLost(book->state, localCfi, bookFusionAtBookStart(), turned);
}

// Encodes the page shown now (first known word source offset; the chapter
// start when no word on the page has one). The caller holds RenderLock.
bool EpubReaderActivity::bookFusionEncodeCurrent(bookfusion::EncodedPosition& out) {
  if (!epub || !section || activeFootnotePreview || section->pageCount == 0) return false;
  const uint32_t first = bookFusionPageFirstSource(section->currentPage);
  const bool chapterStart = first == UINT32_MAX;
  const bookfusion::Status status =
      BFSYNC.encode(*epub, currentSpineIndex, chapterStart, chapterStart ? 0 : first, out);
  if (status != bookfusion::Status::Ok) {
    // Never posted: only an Ok encoding becomes a push.
    LOG_ERR(TAG, "Cannot encode the current page: %s", bookfusion::statusName(status));
    return false;
  }
  return true;
}

// Push capture (DESIGN §4 Push 1-2). True when a push is pending. The caller
// holds RenderLock.
bool EpubReaderActivity::bookFusionCapture() {
  auto& sync = BFSYNC;
  OpenBook* book = sync.book();
  if (!book || book->bookId == 0 || !book->stateReady) return false;
  // Still on the way to a jump target: the agreed position is the remote one.
  if (book->landPending || book->jumpRefinePending) return book->state.pending.present;
  if (!bookFusionEncodeCurrent(book->encoded)) return book->state.pending.present;
  if (bookFusionLocalLost(book->encoded.cfi)) {
    // CrossInk lost its own position (the book opened at its start) and
    // nothing was read: the start is not a reading position to push.
    LOG_INF(TAG, "Capture skipped: unread book start, the agreed position is kept");
    return false;
  }
  // A jump of an earlier session never landed (a restart or a crash cut it
  // short): the page shown is where CrossInk reopened, not where the user
  // read, unless a page was turned in this open.
  bool landingEnded = false;
  if (book->state.landPending) {
    const bool turned =
        book->openSpine >= 0 && (currentSpineIndex != book->openSpine || section->currentPage != book->openPage);
    if (policy::unlandedJumpBlocksCapture(book->state, turned)) {
      LOG_INF(TAG, "Capture skipped: a jump never landed, the agreed position is kept");
      return book->state.pending.present;
    }
    landingEnded = policy::noteJumpLanded(book->state, nullptr);
  }
  api::PositionPayload payload;
  payload.cfi = book->encoded.cfi;
  payload.chapterIndex = book->encoded.chapterIndex;
  payload.pagePositionInBook = book->encoded.pagePositionInBook;
  payload.percentage = getCurrentBookProgressPercent();
  const policy::CaptureAction action = policy::capturePosition(book->state, payload, nowEpoch());
  LOG_DBG(TAG, "Capture: %s", policy::captureActionName(action));
  if (policy::captureChangedState(action) || landingEnded) sync.saveBookState();
  return book->state.pending.present;
}

void EpubReaderActivity::bookFusionOnExit() {
  auto& sync = BFSYNC;
  OpenBook* book = sync.book();
  if (!book && epub && BOOKFUSION_STORE.isSignedIn()) book = sync.beginBook(*epub);
  bool pending = false;
  if (book && !book->promptOpen) {
    // goToSleep() already holds the (non-recursive) render lock.
    const bool sleeping = RenderLock::heldByCurrentTask();
    std::optional<RenderLock> lock;
    if (!sleeping) lock.emplace(*this);
    pending = bookFusionCapture();
    // Highlights: local changes are queued now, so highlight-only work also delivers on exit (M8). The
    // chapter passes get a time budget (design 4.7: less on the way to sleep).
    if (bookfusion::hlsync::enabled() && book->identity == bookfusion::sidecar::ReadStatus::Linked &&
        book->stateReady && sync.ensureMap(*epub) &&
        bookfusion::hlsync::refreshOutbox(
            *epub, *book, CLIPPINGS,
            sleeping ? bookfusion::hlsync::kSleepBudgetMs : bookfusion::hlsync::kExitBudgetMs)) {
      pending = true;
    }
  }
  bookfusion::hlsync::endSession();
  sync.endBook();
  if (pending || (bookfusion::hlsync::enabled() && bookfusion::hlsync::hasPending())) sync.requestExitDelivery();
}

bool EpubReaderActivity::bookFusionShortcut(const CrossPointSettings::SHORT_PWRBTN action) {
  if (action == CrossPointSettings::SHORT_PWRBTN::BOOKFUSION_SYNC) {
    bookFusionManualSync();
    return true;
  }
  // Sync & sleep: onExit() captures, goToSleep() delivers.
  return handleGlobalPowerButtonAction(action);
}

void EpubReaderActivity::bookFusionManualSync() {
  auto& sync = BFSYNC;
  if (!epub) return;
  if (!BOOKFUSION_STORE.isSignedIn()) {
    bookFusionToast(tr(STR_BOOKFUSION_SIGN_IN_FIRST), false);
    return;
  }
  OpenBook* book = sync.book() ? sync.book() : sync.beginBook(*epub);
  if (!book) {
    bookFusionToast(tr(STR_BOOKFUSION_LOW_MEMORY), false);
    return;
  }
  if (book->promptOpen) return;
  // Running, or finished and not released yet (a new job cannot start then).
  if (sync.readerJobPending()) {
    bookFusionToast(tr(STR_BOOKFUSION_BUSY), false);
    return;
  }
  if (book->identity == bookfusion::sidecar::ReadStatus::Missing) {
    const Gate gate = sync.startTitleLink(*epub, true);
    if (gate == Gate::Ok) {
      book->manualAfterLink = true;
      bookFusionToast(tr(STR_BOOKFUSION_SYNCING), true);
    } else {
      const char* message = bookfusion::gateMessage(gate);
      bookFusionToast(message ? message : tr(STR_BOOKFUSION_NOT_LINKED), false);
    }
    return;
  }
  if (book->identity != bookfusion::sidecar::ReadStatus::Linked) {
    bookFusionToast(tr(STR_BOOKFUSION_NOT_LINKED), false);
    return;
  }
  if (!book->stateReady) {
    bookFusionToast(tr(STR_BOOKFUSION_LOW_MEMORY), false);
    return;
  }
  Gate gate = sync.manualGate();
  if (gate != Gate::Ok) {
    bookFusionToast(bookfusion::gateMessage(gate), false);
    return;
  }
  {
    // Menu and shortcut callers do not hold the render lock; stay safe if one does.
    std::optional<RenderLock> lock;
    if (!RenderLock::heldByCurrentTask()) lock.emplace(*this);
    if (!sync.ensureMap(*epub)) {
      bookFusionToast(tr(STR_BOOKFUSION_UNSUPPORTED_BOOK), false);
      return;
    }
    bookFusionCapture();
  }
  gate = sync.startManual();
  if (gate != Gate::Ok) {
    const char* message = bookfusion::gateMessage(gate);
    if (message) bookFusionToast(message, false);
    return;
  }
  bookFusionToast(tr(STR_BOOKFUSION_SYNCING), true);
}

// Starts the automatic job of this open: title link without a sidecar, else
// the pull (with this book's pending push first).
void EpubReaderActivity::bookFusionStartOpen() {
  auto& sync = BFSYNC;
  OpenBook& book = *sync.book();
  if (!book.relandChecked) {
    if (book.state.landPending && pendingRelayoutReposition) {
      // The reader is still placing the saved position (its layout goes on from there): look again then.
      book.retryAtMs = millis() + kRetryMs;
      return;
    }
    book.relandChecked = true;
    // The pull waits until that jump has landed (bookFusionLoop()); this open starts on the landed page.
    if (bookFusionReland()) return;
  }
  if (book.openSpine < 0) {
    book.openSpine = currentSpineIndex;
    book.openPage = section ? section->currentPage : 0;
  }
  if (consumeHeapRestart(book.pathHash)) {
    // Reopened by the heap restart (bookFusionHeapRestart()): this book's pull and highlights ran seconds ago,
    // and running them again could split the heap again. Closing and sleeping still deliver.
    heapRestartUsed = true;
    book.pullChecked = true;
    const bookfusion::net::HeapSample heap = bookfusion::net::sampleHeap();
    bookfusion::synclog::append(bookfusion::jobKindName(JobKind::OpenPull), book.bookId, 0, "skip:heap_restart", heap,
                                heap);
    return;
  }
  Gate gate = Gate::Skipped;
  if (book.identity == bookfusion::sidecar::ReadStatus::Missing) {
    gate = sync.startTitleLink(*epub, false);
  } else if (book.identity == bookfusion::sidecar::ReadStatus::Linked && book.stateReady &&
             BOOKFUSION_STORE.autoPullEnabled()) {
    bool mapReady = false;
    {
      RenderLock lock(*this);
      mapReady = sync.ensureMap(*epub);
    }
    if (mapReady) gate = sync.startOpenPull(nowEpoch());
  }
  if (gate == Gate::Busy) {
    book.retryAtMs = millis() + kRetryMs;
    return;
  }
  book.pullChecked = true;
  if (gate != Gate::Ok && gate != Gate::Skipped && gate != Gate::SignedOut) {
    const bookfusion::net::HeapSample heap = bookfusion::net::sampleHeap();
    char decision[24];
    snprintf(decision, sizeof(decision), "skip:%s", bookfusion::gateName(gate));
    bookfusion::synclog::append(bookfusion::jobKindName(JobKind::OpenPull), book.bookId, 0, decision, heap, heap);
  }
}

bool EpubReaderActivity::bookFusionLoop() {
  auto& sync = BFSYNC;
  if (!epub) return false;
  if (sync.toast()) {
    // A sticky "syncing..." toast lasts as long as its job; a job cancelled by
    // another radio owner never reports back, so check that too.
    const bool expired =
        sync.toastSticky() ? !sync.readerJobPending() : transientFeedbackDismissed(sync.toastShownAt());
    if (expired) {
      sync.clearToast();
      requestUpdate();
    }
  }
  if (pageShownAtMs == 0 || !section || activeFootnotePreview || keptOffer) return false;
  OpenBook* book = sync.book();
  if (!book) {
    if (!BOOKFUSION_STORE.isSignedIn()) return false;
    book = sync.beginBook(*epub);
    if (!book) return false;
  }
  if (book->promptOpen) return false;

  if (NetJob* job = sync.takeReaderJob()) {
    const bool manualJob = job->kind == JobKind::Manual;
    const bool followUp = job->keepRadio && bookfusion::net::wifiUsable(job->wifiResult) && !job->cancelled;
    const bool consumed = bookFusionHandleJob(*job);
    // A jump into a chapter that is not laid out yet: the render task lays it out next. The kept radio and
    // the highlight job's TLS session would take ~45 KB of internal heap from that layout, and a layout that
    // runs short of heap restarts the reader (EPUB_TEXT_LAYOUT_MIN_FREE) before the jump has landed. So the
    // radio goes off now and the follow-up starts once the jump has landed.
    bool deferFollowUp = followUp && book->jumpRefinePending;
#ifdef SIMULATOR
    if (simJumpKeepsRadio()) deferFollowUp = false;
#endif
    sync.finishJob(followUp && !deferFollowUp);
    if (deferFollowUp) {
      book->highlightsAfterLand = true;
      book->highlightsAfterLandManual = manualJob;
    } else if (followUp) {
      startHighlightsFollowUp(*epub, *book, manualJob);
    }
    if (consumed) return true;
  }
  // A-H1: reading comes first. A reconcile step (one chapter pass cannot be cut short) starts only when no key
  // press or page turn is waiting and the page has been up for a moment (hl::reconcileStepAllowed()), and only
  // if the render lock is free right now: the loop never waits for a page that is being drawn.
  const bool reconcileNow =
      bookfusion::hlsync::reconcileActive() &&
      bookfusion::hl::reconcileStepAllowed(mappedInput.hasPendingActivity() || pendingManualPageTurns.hasPending(),
                                           static_cast<uint32_t>(millis()), static_cast<uint32_t>(pageShownAtMs));
  if (reconcileNow) {
    // One chapter pass per loop; the clippings change only when no clipping jump is pending (m11).
    const char* message = nullptr;
    bool manual = false;
    bool changed = false;
    {
      RenderLock lock(*this, RenderLock::Mode::Try);
      if (lock.ownsLock()) {
        changed = bookfusion::hlsync::stepReconcile(*epub, *book, CLIPPINGS, pendingClippingIndex == UINT16_MAX,
                                                    message, manual);
      }
    }
    if (message) {
      bookFusionToast(message, false);
      if (manual) sync.setStatus(message);
    }
    if (changed || message) requestUpdate();
  }
  if (book->manualSyncNext) {
    // A manual sync that waited for its title link: the link job is released now.
    book->manualSyncNext = false;
    bookFusionManualSync();
  }
  if (book->jumpRefinePending || book->landPending) {
    bookFusionAfterJump();
    // Still settling: a deferred highlight follow-up, and the pull of an open that re-lands an earlier
    // jump (bookFusionReland()), wait until it has landed.
    if (book->jumpRefinePending || book->landPending) return false;
  }
  if (book->highlightsAfterLand) bookFusionStartDeferredHighlights();
  if (!book->pullChecked && reached(millis(), book->retryAtMs)) bookFusionStartOpen();
  return bookFusionHeapRestart();
}

// The safety net above (kHeapSplitHoldMs): true when the reader is restarting. The watch is armed by each radio
// session of this boot and looks every kHeapCheckMs, until the layout runs again after the session (it found
// its block: nothing to rescue) or the restart is spent. `section` only under RenderLock (render() replaces it).
bool EpubReaderActivity::bookFusionHeapRestart() {
  auto& watch = bookFusionHeapWatch;
  if (heapRestartUsed) return false;
  const uint32_t sessions = bookfusion::net::radioSessionsThisBoot();
  if (sessions == watch.settled) return false;
  const unsigned long now = millis();
  if (watch.checkAtMs != 0 && !reached(now, watch.checkAtMs)) return false;
  watch.checkAtMs = (now + kHeapCheckMs) | 1UL;
  auto& sync = BFSYNC;
  OpenBook* book = sync.book();
  // Everything BookFusion started is over (no job, no kept radio: the session is closed), and nothing waits
  // to start one.
  if (!book || !sync.idle() || bookfusion::hlsync::reconcileActive() || book->promptOpen || book->jumpRefinePending ||
      book->landPending || book->highlightsAfterLand || book->manualSyncNext || !book->pullChecked) {
    watch.splitSinceMs = 0;
    return false;
  }
  bool split = false;
  MemoryBudget::HeapSnapshot heap{};
  {
    RenderLock lock(*this, RenderLock::Mode::Try);
    if (!lock.ownsLock()) return false;  // the next look
    if (watch.armed != sessions) {
      // The first look after this session: the layout's flags below may still be from before it ended.
      watch.armed = sessions;
      watch.splitSinceMs = 0;
      return false;
    }
    if (!section || pageShownAtMs == 0) {
      watch.splitSinceMs = 0;
      return false;
    }
    // As loop() decides a layout tick: each one asks backgroundSectionBuildHasHeap() first.
    const bool layoutTicks = sectionBuildWantsTick() &&
                             (section->isPartial() || section->activeBuildHasCaughtReadablePages()) &&
                             backgroundBuildCanUsePageBuffer();
    if (layoutTicks && !backgroundBuildPausedForLowMemory) {
      // The layout runs after the session: it had its block, the session left the heap whole.
      watch.settled = sessions;
      watch.splitSinceMs = 0;
      return false;
    }
    // The layout of this chapter waits for heap (backgroundSectionBuildHasHeap() refused it).
    if ((section->isBuilding() || section->isPartial()) && backgroundBuildPausedForLowMemory &&
        !pendingRelayoutReposition && !activeFootnotePreview && footnoteDepth.load(std::memory_order_relaxed) == 0 &&
        !automaticPageTurnActive && !quickActionsPopup.isActive()) {
      heap = MemoryBudget::snapshot();
      // Split, not exhausted: the free heap would do, only the block is missing.
      split = heap.freeHeap >= MemoryBudget::EPUB_TEXT_LAYOUT_MIN_FREE && !BackgroundBuildMemoryGuard::hasHeap(heap);
    }
  }
  if (!split) {
    watch.splitSinceMs = 0;
    return false;
  }
  if (watch.splitSinceMs == 0) {
    watch.splitSinceMs = now | 1UL;
    return false;
  }
  if (static_cast<long>(now - watch.splitSinceMs) < static_cast<long>(kHeapSplitHoldMs)) return false;
  heapRestartUsed = true;
  watch.splitSinceMs = 0;
  LOG_ERR(TAG, "Internal heap split after a BookFusion radio session (free=%u, largest=%u): restarting at this page",
          static_cast<unsigned>(heap.freeHeap), static_cast<unsigned>(heap.maxAllocHeap));
  const bookfusion::net::HeapSample sample = bookfusion::net::sampleHeap();
  bookfusion::synclog::append("reader", book->bookId, 0, "heap_restart", sample, sample);
  {
    // As on exit: the pages laid out so far stay on SD (a partial) for the restarted reader.
    RenderLock lock(*this);
    if (section && section->isBuilding()) section->suspendBuild();
  }
  armHeapRestart(book->pathHash);
  if (!saveProgressBeforeRestart() || !silentRestartToReader()) {
    disarmHeapRestart();
    LOG_ERR(TAG, "Heap restart not done: progress not saved or restart refused");
    requestUpdate();
    return false;
  }
  return true;
}

bool EpubReaderActivity::bookFusionHandleJob(NetJob& job) {
  auto& sync = BFSYNC;
  OpenBook* book = sync.book();
  if (!book) return false;
  if (sync.toastSticky()) sync.clearToast();
  if (job.kind == JobKind::Highlights) {
    const char* message = nullptr;
    {
      // CONC-12: the clipping snapshot is taken with the render task held off, like every other step.
      std::optional<RenderLock> lock;
      if (!RenderLock::heldByCurrentTask()) lock.emplace(*this);
      message = bookfusion::hlsync::beginReaderReconcile(job, *epub, *book, CLIPPINGS);
    }
    if (message) {
      bookFusionToast(message, false);
      sync.setStatus(message);
      requestUpdate();
    }
    return false;
  }
  if (job.kind == JobKind::TitleLink) {
    // A search for a book whose reader closed before the job ended: not this book's.
    if (job.pathHash != book->pathHash) {
      sync.logJob(job, 0, job.searchStatus, "dropped");
      requestUpdate();
      return false;
    }
    return bookFusionHandleTitleLink(job);
  }
  const bool manual = job.kind == JobKind::Manual;
  if (job.itemCount == 0 || job.items[0].bookId != book->bookId) return false;
  const NetItem& item = job.items[0];

  if (wifiFailed(job)) {
    const char* message = manual ? wifiFailureMessage(job) : nullptr;
    if (message) {
      bookFusionToast(message, false);
      sync.setStatus(message);
    }
    requestUpdate();
    return false;
  }
  const auto pushOutcome = static_cast<PushOutcome>(item.pushOutcome);
  const char* message = nullptr;
  if (!item.attempted) {
    message = job.lowMemory ? tr(STR_BOOKFUSION_LOW_MEMORY) : tr(STR_BOOKFUSION_NETWORK_ERROR);
  } else if (pushOutcome == PushOutcome::NeedsRelink || item.getKind == api::ResultKind::Unauthorized) {
    sync.markNeedsRelink();
    message = tr(STR_BOOKFUSION_RELINK_NEEDED);
  } else if (pushOutcome == PushOutcome::Synced) {
    // The guard GET saw no foreign write before the POST: this position is
    // now the newest one, so the GET result is not a remote change.
    message = tr(STR_BOOKFUSION_SYNCED);
    sync.logItem(job, item, "pull:after_post");
  } else {
    return bookFusionDecidePull(job, item, manual);
  }
  if (manual) {
    bookFusionToast(message, false);
    sync.setStatus(message);
  }
  requestUpdate();
  return false;
}

bool EpubReaderActivity::bookFusionHandleTitleLink(NetJob& job) {
  auto& sync = BFSYNC;
  OpenBook& book = *sync.book();
  const bool manual = book.manualAfterLink;
  book.manualAfterLink = false;
  if (wifiFailed(job)) {
    if (manual) bookFusionToast(wifiFailureMessage(job), false);
    requestUpdate();
    return false;
  }
  if (job.searchKind != api::ResultKind::Ok || !job.candidates) {
    sync.logJob(job, 0, job.searchStatus, api::resultKindName(job.searchKind));
    if (manual) {
      const char* message = job.searchKind == api::ResultKind::Unauthorized ? tr(STR_BOOKFUSION_RELINK_NEEDED)
                            : job.lowMemory                                 ? tr(STR_BOOKFUSION_LOW_MEMORY)
                                                                            : tr(STR_BOOKFUSION_NETWORK_ERROR);
      bookFusionToast(message, false);
    }
    requestUpdate();
    return false;
  }
  uint64_t bookId = 0;
  const bookfusion::titlematch::LinkMatch match = bookfusion::titlematch::pickTitleLink(
      epub->getTitle().c_str(), epub->getAuthor().c_str(), job.candidates.get(), job.candidateCount, bookId);
  sync.logJob(job, bookId, job.searchStatus, bookfusion::titlematch::linkMatchName(match));
  if (match != bookfusion::titlematch::LinkMatch::Linked) {
    bookfusion::linklog::recordAttempt(book.pathHash, nowEpoch());
    sync.setStatus(tr(STR_BOOKFUSION_NOT_LINKED));
    if (manual) bookFusionToast(tr(STR_BOOKFUSION_NOT_LINKED), false);
    requestUpdate();
    return false;
  }
  const bookfusion::sidecar::WriteStatus written = bookfusion::sidecar::writeTitleLink(book.path.c_str(), bookId);
  if (written == bookfusion::sidecar::WriteStatus::AlreadyLinked) {
    // Another writer linked it meanwhile: its id wins.
    bookfusion::sidecar::Info info;
    if (bookfusion::sidecar::read(book.path.c_str(), info) == bookfusion::sidecar::ReadStatus::Linked) {
      bookId = info.bookId;
    }
  }
  if (written == bookfusion::sidecar::WriteStatus::Written ||
      written == bookfusion::sidecar::WriteStatus::AlreadyLinked) {
    bookfusion::linklog::forget(book.pathHash);
  } else {
    LOG_ERR(TAG, "Title link not saved: %s", bookfusion::sidecar::writeStatusName(written));
  }
  sync.linkBook(bookId);
  if (manual) {
    // This TitleLink job is still held until bookFusionLoop() releases it: the
    // manual sync starts from there (a job cannot start while one is held).
    book.manualSyncNext = true;
  } else {
    book.pullChecked = false;  // the pull of this open runs next
  }
  return false;
}

bool EpubReaderActivity::bookFusionDecidePull(const NetJob& job, const NetItem& item, const bool manual) {
  auto& sync = BFSYNC;
  OpenBook& book = *sync.book();
  const policy::PullAction action = policy::classifyPull(book.state, item.getKind, item.remote);
  if (action == policy::PullAction::Decode) return bookFusionDecideRemote(job, item, manual, false);
  if (action == policy::PullAction::Echo) {
    policy::applyEcho(book.state, item.remote);
    sync.saveBookState();
  }
  if (action == policy::PullAction::Unchanged || action == policy::PullAction::Echo) {
    // BookFusion has nothing new, but CrossInk lost its own position (the book
    // opened at its start, unread): go back to the agreed position.
    bool lost = false;
    {
      RenderLock lock(*this);
      if (section && bookFusionEncodeCurrent(book.encoded)) lost = bookFusionLocalLost(book.encoded.cfi);
    }
    if (lost) return bookFusionDecideRemote(job, item, manual, true);
  }
  sync.logItem(job, item, policy::pullActionName(action));

  const auto pushOutcome = static_cast<PushOutcome>(item.pushOutcome);
  const char* message = tr(STR_BOOKFUSION_UP_TO_DATE);
  switch (action) {
    case policy::PullAction::Echo:
      break;
    case policy::PullAction::NeedsRelink:
      sync.markNeedsRelink();
      message = tr(STR_BOOKFUSION_RELINK_NEEDED);
      break;
    case policy::PullAction::RetryLater:
      message = job.lowMemory ? tr(STR_BOOKFUSION_LOW_MEMORY) : tr(STR_BOOKFUSION_NETWORK_ERROR);
      break;
    case policy::PullAction::NoRemotePosition:
    case policy::PullAction::Unchanged:
    case policy::PullAction::Decode:
      break;
  }
  if (pushOutcome == PushOutcome::Rejected) message = tr(STR_BOOKFUSION_REJECTED);
  if (pushOutcome == PushOutcome::BookGone) message = tr(STR_BOOKFUSION_NOT_LINKED);
  if (pushOutcome == PushOutcome::RetryLater) message = tr(STR_BOOKFUSION_NETWORK_ERROR);
  if (pushOutcome == PushOutcome::Conflict) message = tr(STR_BOOKFUSION_CONFLICT);
  if (manual) {
    bookFusionToast(message, false);
    sync.setStatus(message);
  }
  requestUpdate();
  return false;
}

// DESIGN §4 Pull 4-6 for a changed remote position. With `restore`, the
// remote is unchanged but CrossInk lost its own position: the agreed position
// (syncedCfi) is decoded instead and the state is left as it is.
bool EpubReaderActivity::bookFusionDecideRemote(const NetJob& job, const NetItem& item, const bool manual,
                                                const bool restore) {
  auto& sync = BFSYNC;
  OpenBook& book = *sync.book();
  book.remote = item.remote;
  book.restoreAgreed = restore;
  const api::ReadingPosition& remote = book.remote;

  policy::RemoteChangeInputs in;
  in.trigger = manual ? policy::Trigger::Manual : policy::Trigger::Auto;
  in.onNewer = BOOKFUSION_STORE.askBeforeJumping() ? policy::OnNewer::Ask : policy::OnNewer::Jump;
  in.conflict = book.state.conflict;
  in.remoteHasPercentage = !restore && remote.hasPercentage;
  bool haveLocal = false;
  int targetPercent = 0;
  bookfusion::Status status = bookfusion::Status::BadCfi;
  {
    RenderLock lock(*this);
    if (!epub || !section) return false;
    in.userTurnedPage = currentSpineIndex != book.openSpine || section->currentPage != book.openPage;
    const char* targetCfi = restore ? book.state.syncedCfi : (remote.hasCfi ? remote.cfi : nullptr);
    if (!sync.ensureMap(*epub)) {
      status = bookfusion::Status::Unsupported;
    } else if (targetCfi) {
      status = sync.decode(*epub, targetCfi, book.decoded);
    }
    in.decode = bookfusion::SyncService::decodeOutcome(status);
    if (in.decode == policy::DecodeOutcome::Ok) {
      const bookfusion::DecodedPosition& target = book.decoded;
      // The agreed position was encoded against this edition (reconcileEdition() clears it otherwise).
      in.editionPlausible =
          restore || !remote.hasChapterIndex ||
          (target.chapterIndex == remote.chapterIndex &&
           (!remote.hasPagePosition ||
            bookfusion::remoteEditionPlausible(book.map, remote.chapterIndex, remote.pagePositionInBook)));
      if (target.spineIndex == currentSpineIndex && !section->isBuilding() && !section->isPartial()) {
        bool retry = false;
        const auto page = bookFusionFindPage(target.sourceOffset, target.layoutOffsetApprox, retry);
        in.targetIsCurrentPage = page && *page == section->currentPage;
      }
      targetPercent =
          static_cast<int>(epub->calculateProgress(target.spineIndex, target.layoutFraction) * 100.0f + 0.5f);
    }
    haveLocal = bookFusionEncodeCurrent(book.encoded);
    // A restore happens only when nothing was read here (localProgressLost()).
    in.localUnchangedSinceSync = restore || policy::localUnchangedSinceSync(
                                                book.state, haveLocal ? book.encoded.cfi : "", bookFusionAtBookStart());
  }
  const policy::RemoteChangeAction action = policy::decideRemoteChange(in);
  char decision[48];
  snprintf(decision, sizeof(decision), "%s%s/%s", restore ? "restore:" : "", policy::remoteChangeActionName(action),
           bookfusion::statusName(status));
  sync.logItem(job, item, decision);
  if (action != policy::RemoteChangeAction::Prompt && action != policy::RemoteChangeAction::PromptPercentage) {
    book.restoreAgreed = false;
  }

  switch (action) {
    case policy::RemoteChangeAction::JumpSilently: {
      if (!restore) policy::applyJump(book.state, remote, nullptr);
      bookFusionJumpTo(book.decoded);  // saves the state
      char text[64];
      snprintf(text, sizeof(text), tr(STR_BOOKFUSION_MOVED_FORMAT), targetPercent);
      bookFusionToast(text, false);
      sync.setStatus(text);
      return true;
    }
    case policy::RemoteChangeAction::AlreadyThere:
      if (restore) {
        // The agreed position is on this page after all: remember how this
        // device encodes it, so closing here pushes nothing.
        if (haveLocal) {
          strncpy(book.state.syncedLocalCfi, book.encoded.cfi, sizeof(book.state.syncedLocalCfi) - 1);
          book.state.syncedLocalCfi[sizeof(book.state.syncedLocalCfi) - 1] = '\0';
        }
      } else {
        policy::applyJump(book.state, remote, haveLocal ? book.encoded.cfi : nullptr);
      }
      sync.saveBookState();
      if (manual) {
        bookFusionToast(tr(STR_BOOKFUSION_UP_TO_DATE), false);
        sync.setStatus(tr(STR_BOOKFUSION_UP_TO_DATE));
      }
      return false;
    case policy::RemoteChangeAction::Prompt:
      return bookFusionPrompt(targetPercent, false);
    case policy::RemoteChangeAction::PromptPercentage:
      return bookFusionPrompt(static_cast<int>(remote.percentage + 0.5), true);
    case policy::RemoteChangeAction::RefuseDifferentCopy:
      if (restore) return false;  // the agreed position cannot be placed any more: leave it
      return bookFusionRefuse(haveLocal, manual);
    case policy::RemoteChangeAction::RetryLater:
      if (manual) bookFusionToast(tr(STR_BOOKFUSION_LOW_MEMORY), false);
      return false;
  }
  return false;
}

// Rule 4: a remote position this device cannot place. The status line only
// changes when the refusal is new (applyRefuse()). A refusal drops this
// device's unsent push (it must not overwrite the foreign write unseen): the
// reader says so even on an automatic open.
bool EpubReaderActivity::bookFusionRefuse(const bool haveLocal, const bool manual) {
  auto& sync = BFSYNC;
  OpenBook& book = *sync.book();
  const api::ReadingPosition& remote = book.remote;
  const bool hadPending = book.state.pending.present;
  bool droppedPush = false;
  if (haveLocal && policy::applyRefuse(book.state, remote, book.encoded.cfi)) {
    droppedPush = hadPending && !book.state.pending.present;
    sync.saveBookState();
    sync.setStatus(droppedPush ? tr(STR_BOOKFUSION_NOT_SENT_OTHER_COPY) : tr(STR_BOOKFUSION_DIFFERENT_COPY));
  }
  if (droppedPush) {
    bookFusionToast(tr(STR_BOOKFUSION_NOT_SENT_OTHER_COPY), false);
  } else if (manual) {
    bookFusionToast(tr(STR_BOOKFUSION_DIFFERENT_COPY), false);
  }
  return false;
}

// The kept-position dialog for a newer BookFusion position. %d is CrossInk's
// percentage of the decoded target (BookFusion's own percentage only for the
// manual percentage fallback).
bool EpubReaderActivity::bookFusionPrompt(const int percent, const bool percentageFallback) {
  auto& sync = BFSYNC;
  OpenBook& book = *sync.book();
  auto prompt = makeRemotePrompt(renderer, mappedInput, percent, book.remote.updatedAtEpoch);
  if (!prompt) {
    // Nothing recorded: the next pull asks again.
    LOG_ERR(TAG, "OOM: BookFusion position prompt");
    book.restoreAgreed = false;
    return false;
  }
  sync.clearToast();
  {
    RenderLock lock(*this);
    pauseReadingPaceTimer("bookfusion_prompt");
  }
  book.promptOpen = true;
  startActivityForResult(std::move(prompt), [this, percentageFallback](const ActivityResult& result) {
    auto& service = BFSYNC;
    OpenBook* open = service.book();
    if (!open || !epub) return;
    open->promptOpen = false;
    const bool restore = open->restoreAgreed;
    open->restoreAgreed = false;
    const auto* choice = std::get_if<OptionSelectionResult>(&result.data);
    const bool chosen = !result.isCancelled && choice;
    if (chosen && choice->index == BookFusionPromptActivity::kContinue) {
      if (percentageFallback) {
        policy::applyPercentageJump(open->state, open->remote);
        service.saveBookState();
        jumpToPercent(static_cast<float>(open->remote.percentage));
        requestUpdate();
      } else {
        // A restore goes back to the agreed position: nothing new to record.
        if (!restore) policy::applyJump(open->state, open->remote, nullptr);
        bookFusionJumpTo(open->decoded);  // saves the state
      }
      return;
    }
    if (chosen) {
      // "Stay here", tapped: the local position wins (DESIGN §4 Pull 6).
      policy::applyStayHere(open->state, open->remote);
      service.saveBookState();
    }
    // Dismissed (Back, a tap outside, the Home key): nothing is decided, so
    // nothing is recorded; the guard keeps the newer remote position safe and
    // the next open asks again.
    RenderLock lock(*this);
    resumeReadingPaceTimer("bookfusion_stay");
    requestUpdate();
  });
  return true;
}

void EpubReaderActivity::bookFusionJumpTo(const bookfusion::DecodedPosition& target) {
  OpenBook* book = BFSYNC.book();
  clearPendingManualPageTurns(/*requestRecoveryRedraw=*/false);
  RenderLock lock(*this);
  resumeReadingPaceTimer("bookfusion_jump");
  if (book) {
    // Saved before the render task can lay the target out: a jump cut short is not a reading position
    // (BookState::landPending).
    policy::noteJumpStarted(book->state);
    BFSYNC.saveBookState();
    book->jumpSpine = target.spineIndex;
    book->jumpSourceOffset = target.sourceOffset;
    book->jumpLayoutOffset = target.layoutOffsetApprox;
    book->jumpShownPage = -1;
    book->landPending = true;
  }
  if (section && currentSpineIndex == target.spineIndex && section->pageCount > 0) {
    if (!section->isBuilding() && !section->isPartial()) {
      bool retry = false;
      if (const auto page = bookFusionFindPage(target.sourceOffset, target.layoutOffsetApprox, retry)) {
        section->currentPage = *page;
        if (book) book->jumpRefinePending = false;
        LOG_INF(TAG, "Jump: spine=%d page=%d", currentSpineIndex, section->currentPage);
        armReadingPaceWarmup("bookfusion_jump");
        requestUpdate();
        return;
      }
    } else if (const auto page = section->getPageForVisibleTextOffset(target.layoutOffsetApprox, true)) {
      // This chapter is laid out that far already (still being built, or a partial cache): no new layout.
      // The refine follows the layout from here (bookFusionAfterJump()).
      section->currentPage = *page;
      if (book) book->jumpRefinePending = true;
      LOG_INF(TAG, "Jump: spine=%d page=%d of %u laid out", currentSpineIndex, section->currentPage,
              static_cast<unsigned>(section->pageCount));
      armReadingPaceWarmup("bookfusion_jump");
      requestUpdate();
      return;
    }
  }

  // Another chapter, or one not laid out that far: reopen there as a kept
  // position does. The resume path resolves the layout offset; the source
  // offset then refines the page (bookFusionAfterJump()).
  if (section && section->isBuilding()) section->releaseBuildFile();
  section.reset();
  const std::optional<uint32_t> offset = target.layoutOffsetApprox;
  if (EpubReaderUtils::saveProgress(*epub, target.spineIndex, 0, 1, offset)) {
    RecentBookProgress::saveCachedEpubPercent(*epub, target.spineIndex, 0, 1);
  } else {
    LOG_ERR(TAG, "Cannot save the jump target; the reader saves it on the next page turn");
  }
  clearFootnotePreviewState();
  pendingPercentJump = false;
  pendingPageJump.reset();
  pendingParagraphIndex = UINT16_MAX;
  pendingClippingIndex = UINT16_MAX;
  pendingAnchor.clear();
  currentSpineIndex = target.spineIndex;
  nextPageNumber = 0;
  cachedSpineIndex = currentSpineIndex;
  cachedChapterPageNumber = 0;
  cachedChapterTotalPageCount = 1;
  cachedVisibleTextOffset = offset;
  cachedPageParagraphIndex = UINT16_MAX;
  cachedPageParagraphOffset = 0;
  cachedPageParagraphSpan = 0;
  pendingRelayoutReposition = true;
  if (book) book->jumpRefinePending = true;
  LOG_INF(TAG, "Jump: reopen spine=%d", target.spineIndex);
  armReadingPaceWarmup("bookfusion_jump");
  requestUpdate();
}

// After a jump: refine the page by source offset as the chapter is laid out,
// then record this device's encoding of the page the jump settled on
// (BookState::syncedLocalCfi), so opening and closing the book there does not
// push. The refine window opens when the target is first on screen (a slow
// first layout of the chapter does not use it up) and stays open while the
// layout makes progress; a stalled layout settles the jump on the page shown.
// A page turn or another chapter first ends it with nothing recorded: the
// user reads on from there.
void EpubReaderActivity::bookFusionAfterJump() {
  auto& sync = BFSYNC;
  OpenBook* book = sync.book();
  if (!book || !section || pendingRelayoutReposition || pageShownAtMs == 0) return;
  RenderLock lock(*this, RenderLock::Mode::Try);
  if (!lock.ownsLock() || !section || pendingRelayoutReposition) return;
  const unsigned long now = millis();
  if (book->jumpShownPage < 0) {
    book->jumpShownPage = section->currentPage;
    book->jumpBuiltPages = section->pageCount;
    book->jumpIdleUntilMs = now + kRefineIdleMs;
    book->jumpCatchUpUntilMs = now + kRefineCatchUpMaxMs;
  }
  if (currentSpineIndex != book->jumpSpine || section->currentPage != book->jumpShownPage) {
    LOG_INF(TAG, "Jump left before it landed: spine=%d page=%d", currentSpineIndex, section->currentPage);
    bookFusionEndJump(nullptr);
    return;
  }
  if (book->jumpRefinePending) {
    bool retry = false;
    const auto page = bookFusionFindPage(book->jumpSourceOffset, book->jumpLayoutOffset, retry);
    if (!page && retry) {
      // The target lies in pages not laid out yet. A new page is progress; so is a rebuild catching up with
      // a partial cache, for a while.
      const bool catchingUp = section->isBuilding() && !section->activeBuildHasCaughtReadablePages() &&
                              !backgroundBuildPausedForLowMemory && !reached(now, book->jumpCatchUpUntilMs);
      if (section->pageCount != book->jumpBuiltPages || catchingUp) {
        book->jumpBuiltPages = section->pageCount;
        book->jumpIdleUntilMs = now + kRefineIdleMs;
      }
      if (!reached(now, book->jumpIdleUntilMs)) {
        if (!sectionBuildWantsTick() && section->currentPage + 1 < static_cast<int>(section->pageCount)) {
          // The layout only runs a few pages ahead of the page shown: show the last page laid out (the
          // target is there or later), so it goes on.
          section->currentPage = section->pageCount - 1;
          book->jumpShownPage = section->currentPage;
          requestUpdate();
        }
        return;
      }
      LOG_INF(TAG, "Jump refine stopped: the layout stalled at %u pages", static_cast<unsigned>(section->pageCount));
    } else if (page && *page != section->currentPage) {
      LOG_INF(TAG, "Jump refined: page %d -> %d", section->currentPage, *page);
      section->currentPage = *page;
      book->jumpShownPage = *page;
      book->jumpRefinePending = false;
      requestUpdate();
      return;  // recorded on the next pass
    }
    book->jumpRefinePending = false;
  }
  // The jump settled on the page shown.
  const bool encoded = bookFusionEncodeCurrent(book->encoded);
  LOG_INF(TAG, "Jump landed: spine=%d page=%d", currentSpineIndex, section->currentPage);
  bookFusionEndJump(encoded ? book->encoded.cfi : nullptr);
}

// Ends the jump in progress. `landedLocalCfi`: this device's encoding of the
// page it settled on (nullptr: nothing to record). Saves the state when the
// landing changed it.
void EpubReaderActivity::bookFusionEndJump(const char* landedLocalCfi) {
  auto& sync = BFSYNC;
  OpenBook* book = sync.book();
  if (!book) return;
  book->jumpRefinePending = false;
  book->landPending = false;
  book->jumpShownPage = -1;
  if (book->stateReady && policy::noteJumpLanded(book->state, landedLocalCfi)) sync.saveBookState();
}

// The previous session jumped to the agreed position (syncedCfi) but never
// recorded where it landed (BookState::landPending: a low-memory restart, a
// crash or a power loss cut the jump short). The page CrossInk reopened on is
// not the user's: go back to syncedCfi, without the network. True when that
// jump started (the open pull waits until it has landed).
bool EpubReaderActivity::bookFusionReland() {
  auto& sync = BFSYNC;
  OpenBook& book = *sync.book();
  if (book.identity != bookfusion::sidecar::ReadStatus::Linked || !book.stateReady || !book.state.landPending) {
    return false;
  }
  if (book.state.pending.present || book.state.syncedCfi[0] == '\0') {
    // Nothing agreed to go back to, or a push captured since: an ordinary open.
    if (policy::noteJumpLanded(book.state, nullptr)) sync.saveBookState();
    return false;
  }
  bookfusion::Status status = bookfusion::Status::Unsupported;
  {
    RenderLock lock(*this);
    if (!epub || !section) return false;
    if (sync.ensureMap(*epub)) status = sync.decode(*epub, book.state.syncedCfi, book.decoded);
  }
  if (status != bookfusion::Status::Ok) {
    // landPending stays: the page shown is still not pushed unless a page is turned (bookFusionCapture()).
    LOG_ERR(TAG, "Unlanded jump: the agreed position does not decode (%s)", bookfusion::statusName(status));
    return false;
  }
  LOG_INF(TAG, "Jump not landed before the last restart: back to spine=%d", book.decoded.spineIndex);
  bookFusionJumpTo(book.decoded);
  book.openSpine = -1;  // this open starts on the landed page (bookFusionStartOpen())
  return true;
}

// The highlight follow-up of a position job that jumped into a chapter not
// laid out yet, once the jump has landed (bookFusionLoop()). The radio went
// off for the layout, so the job connects again.
void EpubReaderActivity::bookFusionStartDeferredHighlights() {
  auto& sync = BFSYNC;
  OpenBook* book = sync.book();
  if (!book || !epub) return;
  {
    // The layout goes on a few pages past the landed page: the radio and the TLS session wait until it
    // pauses there, for the same heap reason as the jump's own layout. A layout that has waited for memory
    // for kLayoutWaitSettledMs is settled too: it gets no further until memory comes back, and the heap
    // restart (bookFusionHeapRestart()) that brings it back waits for this follow-up.
    RenderLock lock(*this, RenderLock::Mode::Try);
    if (!lock.ownsLock()) return;
    auto& watch = bookFusionHeapWatch;
    const bool wantsTick = sectionBuildWantsTick();
    const unsigned long now = millis();
    if (!wantsTick || !backgroundBuildPausedForLowMemory) {
      watch.layoutPausedSinceMs = 0;
    } else if (watch.layoutPausedSinceMs == 0) {
      watch.layoutPausedSinceMs = now | 1UL;
    }
    // Signed: a start stamped one past now (the | 1 above, on an even millisecond) reads as not yet waited.
    if (wantsTick && (watch.layoutPausedSinceMs == 0 ||
                      static_cast<long>(now - watch.layoutPausedSinceMs) < static_cast<long>(kLayoutWaitSettledMs))) {
      return;
    }
    if (wantsTick) {
      const bookfusion::net::HeapSample heap = bookfusion::net::sampleHeap();
      LOG_INF(TAG, "Deferred highlights: the layout waits for memory (free=%u, largest=%u)",
              static_cast<unsigned>(heap.internalFree), static_cast<unsigned>(heap.internalMaxAlloc));
    }
    watch.layoutPausedSinceMs = 0;
  }
  const bool manual = book->highlightsAfterLandManual;
  book->highlightsAfterLand = false;
  book->highlightsAfterLandManual = false;
  // Another reader job (a manual sync) has a follow-up of its own.
  if (!bookfusion::hlsync::wantsFollowUp(*book) || sync.readerJobPending()) return;
  const Gate gate = manual ? sync.manualGate() : sync.automaticGate();
  if (gate != Gate::Ok) {
    const bookfusion::net::HeapSample heap = bookfusion::net::sampleHeap();
    char decision[24];
    snprintf(decision, sizeof(decision), "skip:%s", bookfusion::gateName(gate));
    bookfusion::synclog::append(bookfusion::jobKindName(JobKind::Highlights), book->bookId, 0, decision, heap, heap);
    return;
  }
  startHighlightsFollowUp(*epub, *book, manual);
}

#endif  // CROSSINK_BOOKFUSION
