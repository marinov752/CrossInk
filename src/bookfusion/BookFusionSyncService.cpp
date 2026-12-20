#include "BookFusionSyncService.h"

#if CROSSINK_BOOKFUSION

#include <Arduino.h>
#include <BookFusionEpubSource.h>
#include <BookFusionStore.h>
#include <Epub.h>
#include <GfxRenderer.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Logging.h>
#include <TrustedTime.h>
#include <WiFi.h>

#include <algorithm>
#include <cstring>

#include "BookFusionHighlights.h"
#include "BookFusionSyncLog.h"
#include "activities/RenderLock.h"
#include "components/UITheme.h"
#include "util/TaskWatchdog.h"

namespace bookfusion {
namespace {

constexpr const char* TAG = "BFSYNC";
constexpr char kSpineMapFile[] = "/bfspine.bin";
// 8192 itemrefs x 16 bytes plus the header; anything larger is not ours.
constexpr size_t kMaxSpineMapFileBytes = 160 * 1024;
// Long enough for pluginhttp to notice the abort in its handshake and read
// loops. DNS and the TCP connect do not poll it: a job stuck there past this
// wait has its radio revoked instead (net::revokeRadio()).
constexpr uint32_t kCancelWaitMs = 5000;
constexpr uint32_t kResultPopupMs = 1500;
// A finished reader job keeps its radio this long for the reader to take it (a menu or prompt may be open).
constexpr uint32_t kKeptRadioMs = 3000;

template <typename T>
bool allocPreferPsram(HeapObject<T>& object) {
  return object.init(MemoryPool::Psram) || object.init(MemoryPool::None);
}

int64_t trustedEpoch() { return trustedtime::trustedNow(); }

void copyText(char* out, const size_t outSize, const char* text) {
  if (outSize == 0) return;
  strncpy(out, text ? text : "", outSize - 1);
  out[outSize - 1] = '\0';
}

// Cuts `text` to at most `maxBytes` bytes without splitting a UTF-8 sequence.
void copyUtf8Prefix(char* out, const size_t outSize, const std::string& text) {
  size_t length = std::min(text.size(), outSize - 1);
  while (length > 0 && length < text.size() && (static_cast<unsigned char>(text[length]) & 0xC0) == 0x80) --length;
  memcpy(out, text.data(), length);
  out[length] = '\0';
}

bool loadSpineMap(const std::string& path, SpineCfiMap& map) {
  if (!Storage.exists(path.c_str())) return false;
  HalFile file;
  if (!Storage.openFileForRead(TAG, path, file)) return false;
  const size_t size = file.size();
  bool ok = false;
  if (size > 0 && size <= kMaxSpineMapFileBytes) {
    auto data = makeUniqueNoThrow<uint8_t[]>(size);
    if (data && file.read(data.get(), size) == static_cast<int>(size)) {
      ok = map.deserialize(data.get(), size) == Status::Ok;
    }
  }
  file.close();
  return ok;
}

void saveSpineMap(const std::string& path, const SpineCfiMap& map) {
  const size_t size = map.serializedSize();
  if (size == 0 || size > kMaxSpineMapFileBytes) return;
  auto data = makeUniqueNoThrow<uint8_t[]>(size);
  if (!data || map.serialize(data.get(), size) != size) {
    LOG_ERR(TAG, "Cannot serialize the spine map");
    return;
  }
  HalFile file;
  if (!Storage.openFileForWrite(TAG, path, file)) return;
  if (file.write(data.get(), size) != size) {
    file.close();
    Storage.remove(path.c_str());
    LOG_ERR(TAG, "Spine map cache write failed");
    return;
  }
  file.close();
}

void showPopup(GfxRenderer& renderer, const char* text) {
  if (!text) return;
  RenderLock lock;
  GUI.drawPopup(renderer, text);
}

}  // namespace

const char* gateName(const Gate gate) {
  switch (gate) {
    case Gate::Ok:
      return "ok";
    case Gate::Skipped:
      return "skip";
    case Gate::SignedOut:
      return "signed_out";
    case Gate::NeedsRelink:
      return "needs_relink";
    case Gate::LowBattery:
      return "low_battery";
    case Gate::NoWifi:
      return "no_wifi";
    case Gate::LowMemory:
      return "low_memory";
    case Gate::WifiBackoff:
      return "wifi_backoff";
    case Gate::Busy:
      return "busy";
    case Gate::RadioBusy:
      return "radio_busy";
    case Gate::ServerBusy:
      return "server_busy";
  }
  return "?";
}

const char* gateMessage(const Gate gate) {
  switch (gate) {
    case Gate::SignedOut:
      return tr(STR_BOOKFUSION_SIGN_IN_FIRST);
    case Gate::NeedsRelink:
      return tr(STR_BOOKFUSION_RELINK_NEEDED);
    case Gate::NoWifi:
      return tr(STR_BOOKFUSION_NO_WIFI);
    case Gate::LowMemory:
      return tr(STR_BOOKFUSION_LOW_MEMORY);
    case Gate::WifiBackoff:
      return tr(STR_BOOKFUSION_WIFI_FAILED);
    case Gate::Busy:
      return tr(STR_BOOKFUSION_BUSY);
    case Gate::RadioBusy:
      return tr(STR_BOOKFUSION_RADIO_BUSY);
    case Gate::Ok:
    case Gate::Skipped:
    case Gate::LowBattery:
    case Gate::ServerBusy:  // automatic syncs only: nothing is shown
      return nullptr;
  }
  return nullptr;
}

const char* pushOutcomeName(const PushOutcome outcome) {
  switch (outcome) {
    case PushOutcome::None:
      return "none";
    case PushOutcome::Synced:
      return "synced";
    case PushOutcome::Conflict:
      return "conflict";
    case PushOutcome::NeedsRelink:
      return "needs_relink";
    case PushOutcome::RetryLater:
      return "retry_later";
    case PushOutcome::BookGone:
      return "book_gone";
    case PushOutcome::Rejected:
      return "rejected";
  }
  return "?";
}

SyncService& SyncService::instance() {
  static SyncService service;
  return service;
}

// ---- gates ----------------------------------------------------------------------

Gate SyncService::automaticGate() const {
  if (!BOOKFUSION_STORE.isSignedIn()) return Gate::SignedOut;
  if (BOOKFUSION_STORE.getNeedsRelink()) return Gate::NeedsRelink;
  if (powerManager.getBatteryPercentage() < kMinBatteryPercent) return Gate::LowBattery;
  if (worker().busy() || layoutActive()) return Gate::Busy;
  if (net::radioHeldByOther()) return Gate::RadioBusy;
  if (WiFi.status() != WL_CONNECTED && !net::hasSavedCredential()) return Gate::NoWifi;
  if (!net::heapAllowsTls()) return Gate::LowMemory;
  const int64_t now = trustedEpoch();
  const uint32_t failed = BOOKFUSION_STORE.getWifiFailEpoch();
  // Without trusted time the backoff is skipped (DESIGN §5.3).
  if (now > 0 && failed > 0 && now >= failed && now - failed < kWifiBackoffSeconds) return Gate::WifiBackoff;
  // BookFusion answered 429 / 503 to a highlight request and asked to be left alone for a while. Last, so the
  // SD card is read (once per boot) only when a sync would otherwise start.
  if (hlsync::serverBusy()) return Gate::ServerBusy;
  return Gate::Ok;
}

Gate SyncService::manualGate() const {
  if (!BOOKFUSION_STORE.isSignedIn()) return Gate::SignedOut;
  if (BOOKFUSION_STORE.getNeedsRelink()) return Gate::NeedsRelink;
  // A page is being laid out: the radio would take its memory.
  if (worker().busy() || layoutActive()) return Gate::Busy;
  // An ESP-NOW screen or the file-transfer hotspot: never switch it to a station.
  if (net::radioHeldByOther()) return Gate::RadioBusy;
  if (WiFi.status() != WL_CONNECTED && !net::hasSavedCredential()) return Gate::NoWifi;
  if (!net::heapAllowsTls()) return Gate::LowMemory;
  return Gate::Ok;
}

// ---- open book --------------------------------------------------------------------

OpenBook* SyncService::beginBook(const Epub& epub) {
  if (book_ && book_->path == epub.getPath()) return book_.get();
  if (book_) endBook();
  if (beginFailed_ || !BOOKFUSION_STORE.isSignedIn()) return nullptr;
  if (!allocPreferPsram(book_)) {
    LOG_ERR(TAG, "OOM: open book state");
    beginFailed_ = true;  // not again for this open
    return nullptr;
  }
  OpenBook& book = *book_.get();
  book.path = epub.getPath();
  book.pathHash = linklog::pathHash(book.path.c_str());
  sidecar::Info info;
  book.identity = sidecar::read(book.path.c_str(), info);
  if (book.identity == sidecar::ReadStatus::Linked) {
    linkBook(info.bookId);
  } else {
    LOG_DBG(TAG, "Book identity: %s", sidecar::readStatusName(book.identity));
  }
  return book_.get();
}

bool SyncService::linkBook(const uint64_t bookId) {
  OpenBook* book = this->book();
  if (!book || bookId == 0) return false;
  book->identity = sidecar::ReadStatus::Linked;
  book->bookId = bookId;
  const bookstate::LoadStatus status = bookstate::load(bookId, book->state);
  book->stateReady = status != bookstate::LoadStatus::Unavailable;
  if (!book->stateReady) {
    LOG_ERR(TAG, "Book state unavailable: %s", bookstate::loadStatusName(status));
    return false;
  }
  if (book->mapReady && policy::reconcileEdition(book->state, book->edition)) saveBookState();
  return true;
}

void SyncService::endBook() {
  book_.reset();
  beginFailed_ = false;
  clearToast();
}

bool SyncService::ensureMap(const Epub& epub) {
  OpenBook* book = this->book();
  if (!book) return false;
  if (book->mapTried) return book->mapReady;
  book->mapTried = true;
  EpubChapterSource source(epub);
  const std::string cachePath = epub.getCachePath() + kSpineMapFile;
  bool ready = loadSpineMap(cachePath, book->map) && checkSpineCfiMap(source, book->map) == Status::Ok;
  if (!ready) {
    book->map.clear();
    const Status status = buildSpineCfiMap(source, book->map);
    if (status != Status::Ok) {
      LOG_ERR(TAG, "Spine map unavailable: %s", statusName(status));
      return false;
    }
    if (Storage.exists(epub.getCachePath().c_str())) saveSpineMap(cachePath, book->map);
  }
  book->edition.itemrefCount = book->map.itemrefCount();
  book->edition.idrefHash = book->map.editionHash();
  book->mapReady = true;
  if (book->stateReady && policy::reconcileEdition(book->state, book->edition)) saveBookState();
  return true;
}

bool SyncService::saveBookState() {
  OpenBook* book = this->book();
  if (!book || !book->stateReady || book->bookId == 0) return false;
  if (!bookstate::save(book->state)) {
    LOG_ERR(TAG, "Book state not saved");
    return false;
  }
  return true;
}

Status SyncService::encode(const Epub& epub, const int spineIndex, const bool chapterStart, const uint32_t sourceOffset,
                           EncodedPosition& out) {
  if (!ensureMap(epub)) return Status::Unsupported;
  EpubChapterSource source(epub);
  return bookfusion::encode(source, book_->map, spineIndex, chapterStart, sourceOffset, out);
}

Status SyncService::decode(const Epub& epub, const char* cfi, DecodedPosition& out) {
  if (!ensureMap(epub)) return Status::Unsupported;
  EpubChapterSource source(epub);
  return bookfusion::decode(source, book_->map, cfi, out);
}

policy::DecodeOutcome SyncService::decodeOutcome(const Status status) {
  switch (status) {
    case Status::Ok:
      return policy::DecodeOutcome::Ok;
    case Status::ReadFailed:
    case Status::NoMemory:
      return policy::DecodeOutcome::Transient;
    default:
      return policy::DecodeOutcome::Incompatible;
  }
}

// ---- jobs -----------------------------------------------------------------------------

NetJob* SyncService::newJob(const JobKind kind) {
  if (worker().busy() || job_) return nullptr;
  if (!allocPreferPsram(job_)) {
    LOG_ERR(TAG, "OOM: sync job");
    return nullptr;
  }
  job_->kind = kind;
  readerJobReady_ = false;
  // A radio left on by a cut-off job goes off first, so this job connects (and tears down) its own.
  switchOffOrphanRadio();
  // The worker is idle: a revocation of an earlier job no longer applies.
  net::clearRadioRevoked();
  layoutYield_.store(false, std::memory_order_release);
  return job_.get();
}

bool SyncService::prepareCommon(NetJob& job) {
  job.accountId = BOOKFUSION_STORE.getAccountId();
  job.token = BOOKFUSION_STORE.getToken();
  if (job.token.empty()) return false;
  if (WiFi.status() != WL_CONNECTED && !net::copySavedCredential(job.wifi)) return false;
  return true;
}

bool SyncService::startJob(const JobKind kind) {
  jobKindInFlight_ = kind;
  if (!job_ || !worker().start(job_.get())) {
    LOG_ERR(TAG, "Sync job not started");
    finishJob();
    return false;
  }
  // A page layout began between the gate and this start (the render task found nothing to stop yet): the job
  // gives way at its first cancel check, and its work runs again later (as when a layout stops a running job).
  if (layoutActive()) {
    layoutYield_.store(true);
    worker().cancel();
  }
  return true;
}

Gate SyncService::startOpenPull(const int64_t now) {
  OpenBook* book = this->book();
  if (!book || book->bookId == 0 || !book->stateReady || !book->mapReady) return Gate::Skipped;
  if (!BOOKFUSION_STORE.autoPullEnabled()) return Gate::Skipped;
  const Gate gate = automaticGate();
  if (gate != Gate::Ok) return gate;
  if (!policy::autoPullAllowed(book->state, now)) return Gate::Skipped;
  NetJob* job = newJob(JobKind::OpenPull);
  if (!job) return Gate::LowMemory;
  NetItem& item = job->items[0];
  job->itemCount = 1;
  item.bookId = book->bookId;
  item.pull = true;
  item.push = BOOKFUSION_STORE.autoDeliveryEnabled() && policy::autoPushAllowed(book->state);
  item.trigger = policy::Trigger::Auto;
  item.state = book->state;
  job->keepRadio = hlsync::wantsFollowUp(*book);
  job->deadlineMs = policy::jobDeadline(millis(), policy::kAutoJobDeadlineMs);
  if (!prepareCommon(*job)) {
    finishJob();
    return Gate::NoWifi;
  }
  if (!startJob(JobKind::OpenPull)) return Gate::Busy;
  // Only a pull that started counts for the 20 s limit (a refused gate must not use it up).
  policy::notePullStarted(book->state, now);
  saveBookState();
  return Gate::Ok;
}

Gate SyncService::startManual() {
  OpenBook* book = this->book();
  if (!book || book->bookId == 0 || !book->stateReady) return Gate::Skipped;
  const Gate gate = manualGate();
  if (gate != Gate::Ok) return gate;
  NetJob* job = newJob(JobKind::Manual);
  if (!job) return Gate::LowMemory;
  NetItem& item = job->items[0];
  job->itemCount = 1;
  item.bookId = book->bookId;
  item.pull = true;
  item.push = book->state.pending.present;
  item.trigger = policy::Trigger::Manual;
  item.state = book->state;
  job->keepRadio = hlsync::wantsFollowUp(*book);
  job->deadlineMs = millis() + kManualDeadlineMs;
  if (!prepareCommon(*job)) {
    finishJob();
    return Gate::NoWifi;
  }
  return startJob(JobKind::Manual) ? Gate::Ok : Gate::Busy;
}

Gate SyncService::startTitleLink(const Epub& epub, const bool manual) {
  OpenBook* book = this->book();
  if (!book || book->identity != sidecar::ReadStatus::Missing) return Gate::Skipped;
  if (!manual && !BOOKFUSION_STORE.autoPullEnabled()) return Gate::Skipped;
  const Gate gate = manual ? manualGate() : automaticGate();
  if (gate != Gate::Ok) return gate;
  const int64_t now = trustedEpoch();
  if (!manual && !linklog::shouldAttempt(book->pathHash, now)) return Gate::Skipped;
  if (epub.getTitle().empty()) {
    linklog::recordAttempt(book->pathHash, now);
    return Gate::Skipped;
  }
  NetJob* job = newJob(JobKind::TitleLink);
  if (!job) return Gate::LowMemory;
  job->pathHash = book->pathHash;
  copyUtf8Prefix(job->query, sizeof(job->query), epub.getTitle());
  job->deadlineMs = policy::jobDeadline(millis(), manual ? kManualDeadlineMs : policy::kAutoJobDeadlineMs);
  if (!prepareCommon(*job)) {
    finishJob();
    return Gate::NoWifi;
  }
  return startJob(JobKind::TitleLink) ? Gate::Ok : Gate::Busy;
}

NetJob* SyncService::takeReaderJob() {
  if (!readerJobReady_) {
    if (jobKindInFlight_ == JobKind::Delivery || !worker().busy()) return nullptr;
    NetJob* job = worker().take();
    if (!job) return nullptr;
    noteCollected(*job);
    if (!jobAccountCurrent(*job)) {
      LOG_INF(TAG, "Dropped the result of a job for another sign-in");
      finishJob();
      return nullptr;
    }
    applyPushResults(*job);
    readerJobReady_ = true;
  }
  return job_.get();
}

bool SyncService::jobAccountCurrent(const NetJob& job) {
  return BOOKFUSION_STORE.isSignedIn() && BOOKFUSION_STORE.getAccountId() == job.accountId;
}

void SyncService::logSkip(const JobKind kind, const char* reason) {
  char decision[32];
  snprintf(decision, sizeof(decision), "skip:%s", reason ? reason : "?");
  const net::HeapSample heap = net::sampleHeap();
  synclog::append(jobKindName(kind), 0, 0, decision, heap, heap);
}

void SyncService::finishJob(const bool keepRadio) {
  readerJobReady_ = false;
  if (job_) {
    const bool kept = job_->radioKept;
    const JobKind kind = job_->kind;
    uint64_t bookId = job_->itemCount > 0 ? job_->items[0].bookId : 0;
    if (bookId == 0 && job_->hl && job_->hl->count > 0) bookId = job_->hl->books[0].bookId;
    job_->wipeSecrets();
    job_.reset();
    if (kept) {
      radioHeld_ = true;
      if (!keepRadio || net::radioRevoked()) releaseRadio();
    }
    // After the reset: the settled sample leaves out the job's own memory.
    logRadioSession(kind, bookId);
  }
}

void SyncService::releaseRadio() {
  if (!radioHeld_) return;
  radioHeld_ = false;
  // The claim is gone when a page layout had the worker switch the radio off already.
  if (net::takeKeptRadio()) net::tearDown();  // leaves a revoked radio alone
}

void SyncService::logRadioSession(const JobKind kind, const uint64_t bookId) {
  // The worker owns the session while it runs a job.
  if (worker().running()) return;
  const net::RadioSession session = net::radioSession();
  if (session.id == 0 || session.open || session.id == loggedRadioSession_) return;
  loggedRadioSession_ = session.id;
  synclog::appendSession(jobKindName(kind), bookId, session, net::sampleHeap());
}

Gate SyncService::startHighlights(std::unique_ptr<hlsync::NetWork> work, const bool manual) {
  const bool held = radioHeld_;
  bool inherited = held && !net::radioRevoked();
  radioHeld_ = false;
  // The claim: from here the kept radio is this function's (or its job's) to tear down. Gone when a page
  // layout had the worker switch it off already.
  const bool claimed = net::takeKeptRadio();
  if (!claimed) inherited = false;
  const bool takenByLayout = held && !claimed;
  if (inherited && net::radioHeldByOther()) {
    // CONC-1: the kept connection dropped (station on, not connected): off, so the job connects afresh.
    net::tearDown();
    inherited = false;
  }
  const auto release = [inherited]() {
    if (inherited) net::tearDown();
  };
  if (!work || work->count == 0 || !book_) {
    release();
    return Gate::Skipped;
  }
  if (layoutActive() || takenByLayout) {
    // A page is being laid out, or its layout took the kept radio: the reader starts the follow-up again
    // once the layout has stopped.
    release();
    return Gate::Busy;
  }
  NetJob* job = newJob(JobKind::Highlights);
  if (!job) {
    release();
    return Gate::LowMemory;
  }
  job->hl = std::move(work);
  job->inheritedRadio = inherited;
  job->manual = manual;
  job->deadlineMs = policy::jobDeadline(millis(), manual ? kHighlightsDeadlineMs : policy::kAutoJobDeadlineMs);
  if (!prepareCommon(*job)) {
    finishJob();
    release();
    return Gate::NoWifi;
  }
  if (!startJob(JobKind::Highlights)) {
    release();
    return Gate::Busy;
  }
  return Gate::Ok;
}

void SyncService::handleFinished(NetJob* job) {
  if (!job) return;
  noteCollected(*job);
  // A job of a signed-out (or another) account: drop it without touching the
  // per-book states or the log of the account signed in now.
  if (jobAccountCurrent(*job)) {
    applyPushResults(*job);
    if (job->kind == JobKind::TitleLink) logJob(*job, 0, job->searchStatus, "dropped");
    // The pull's answer is dropped here (its reader closed): the next open pulls again.
    dropPull(*job);
    // A delivery a page layout cut off (a book opened right after another closed): again on the next Home.
    if (job->kind == JobKind::Delivery && job->yieldedToLayout) {
      logSkip(JobKind::Delivery, "layout");
      exitDeliveryRequested_ = true;
    }
  }
  if (job->kind == JobKind::Delivery) noteDeliveryEnded(deliveryCutOff_ || job->yieldedToLayout);
  hlsync::dropLists(*job);
  finishJob();
}

void SyncService::noteDeliveryEnded(const bool cutOff) {
  deliveryCutOff_ = false;
  // Cut off: what it left is looked for again at once when Home is next in front.
  lastDeliveryMs_ = cutOff ? 0 : (millis() | 1U);
}

bool SyncService::unsentWorkWaits() {
  if (!BOOKFUSION_STORE.canSync() || !BOOKFUSION_STORE.autoDeliveryEnabled()) return false;
  if (hlsync::enabled() && hlsync::hasPending()) return true;
  uint64_t ids[NetJob::kMaxItems] = {};
  const size_t count = bookstate::listPending(ids, NetJob::kMaxItems);
  if (count == 0) return false;
  HeapObject<BookState> loaded;
  if (!allocPreferPsram(loaded)) return false;
  for (size_t i = 0; i < count; ++i) {
    if (bookstate::load(ids[i], *loaded.get()) != bookstate::LoadStatus::Loaded) continue;
    if (policy::homeResendWanted(*loaded.get())) return true;
  }
  return false;
}

void SyncService::noteCollected(NetJob& job) {
  const bool yielded = layoutYield_.exchange(false, std::memory_order_acq_rel);
  job.yieldedToLayout = yielded && job.cancelled;
}

void SyncService::dropPull(const NetJob& job) {
  if (job.kind != JobKind::OpenPull || job.itemCount == 0 || !job.items[0].pull) return;
  const uint64_t bookId = job.items[0].bookId;
  if (book_ && book_->stateReady && book_->bookId == bookId) {
    notePullDropped();
    return;
  }
  HeapObject<BookState> loaded;
  if (!allocPreferPsram(loaded)) return;
  if (bookstate::load(bookId, *loaded.get()) != bookstate::LoadStatus::Loaded) return;
  if (policy::notePullDropped(*loaded.get()) && !bookstate::save(*loaded.get())) {
    LOG_ERR(TAG, "Book state not saved after a dropped pull");
  }
}

void SyncService::notePullDropped() {
  OpenBook* book = this->book();
  if (book && book->stateReady && policy::notePullDropped(book->state)) saveBookState();
}

void SyncService::switchOffOrphanRadio() {
  if (!revokedOrphan_ || worker().busy()) return;
  revokedOrphan_ = false;
  if (!net::radioRevoked()) return;
  // The job it was revoked from has ended and nobody took the radio: without this Wi-Fi stayed on, and
  // later jobs (which find it connected) never switched it off.
  net::clearRadioRevoked();
  LOG_INF(TAG, "Radio of a cut-off sync job switched off");
  net::tearDown();
}

// ---- reading comes first --------------------------------------------------------------

uint32_t SyncService::radioStamp() {
  // A session open now reads as "since the stamp" too.
  return net::radioSessionsThisBoot() - (net::radioSessionOpen() ? 1U : 0U);
}

bool SyncService::takeRadioForLayout(const uint32_t maxMs) {
  if (!net::radioSessionOpen() && !worker().running()) return false;
  const uint32_t started = millis();
  LOG_INF(TAG, "Layout needs memory: BookFusion sync stopped (free=%u)", static_cast<unsigned>(ESP.getFreeHeap()));
  bool requested = false;
  while (net::radioSessionOpen() || worker().running()) {
    if (worker().running()) {
      // Every pass: a job the main task started a moment ago is stopped too.
      layoutYield_.store(true, std::memory_order_release);
      worker().cancel();
      requested = false;
    } else if (!requested) {
      // No job runs: a finished job kept the radio for its follow-up.
      worker().requestRadioOff();
      requested = true;
    }
    const uint32_t waited = millis() - started;
    if (maxMs != 0 ? waited >= maxMs : waited >= kLayoutYieldMaxMs) break;
    // Past the short wait only while a layout could not even start.
    if (maxMs == 0 && waited >= kLayoutYieldMs && ESP.getFreeHeap() >= kLayoutMinFreeBytes) break;
    resetTaskWatchdogIfSubscribed();
    delay(10);
  }
  const bool off = !net::radioSessionOpen();
  const unsigned waitedMs = static_cast<unsigned>(millis() - started);
  if (off) {
    LOG_INF(TAG, "Radio off for the layout after %u ms (free=%u)", waitedMs, static_cast<unsigned>(ESP.getFreeHeap()));
  } else {
    LOG_ERR(TAG, "Radio still on after %u ms (free=%u)", waitedMs, static_cast<unsigned>(ESP.getFreeHeap()));
  }
  return true;
}

void SyncService::beginLayout() {
  layoutDepth_.fetch_add(1);  // before the look at the worker: startJob() looks the other way round
  takeRadioForLayout(0);
}

void SyncService::endLayout() { layoutDepth_.fetch_sub(1, std::memory_order_acq_rel); }

bool SyncService::radioTookLayoutMemory(const uint32_t stamp) {
  if (!net::radioSessionOpen() && net::radioSessionsThisBoot() == stamp) return false;
  takeRadioForLayout(kLayoutYieldMaxMs);
  return !net::radioSessionOpen();
}

void SyncService::poll(const bool deliveryAllowed, const bool radioScreen) {
  // A radio kept for a highlight follow-up that did not start.
  if (radioHeld_ && !job_ && !worker().busy()) releaseRadio();
  // CONC-6: ... or by a finished reader job the reader has not taken yet: off after kKeptRadioMs (the
  // follow-up then connects again).
  // The worker task writes radioKept until it publishes the job as finished: read it only after that
  // (busy() && !running() loads the worker's atomics with acquire), never before.
  if (job_ && worker().busy() && !worker().running() && job_->radioKept) {
    if (keptRadioSince_ == 0) {
      keptRadioSince_ = millis() | 1;
    } else if (millis() - keptRadioSince_ >= kKeptRadioMs) {
      job_->radioKept = false;
      if (net::takeKeptRadio()) net::tearDown();
      keptRadioSince_ = 0;
    }
  } else {
    keptRadioSince_ = 0;
  }
  if (radioScreen && worker().running() && !net::radioRevoked()) {
    // An ESP-NOW or hotspot screen took the radio: the job must not touch it
    // again (no tear-down under it). Not waited for: poll() runs every loop.
    LOG_INF(TAG, "Radio taken by another screen: sync job revoked");
    if (jobKindInFlight_ == JobKind::Delivery) deliveryCutOff_ = true;
    net::revokeRadio();
    worker().cancel();
  }
  if (worker().busy() && !worker().running() && !readerJobReady_) {
    const bool readerJob = jobKindInFlight_ != JobKind::Delivery;
    if (!readerJob || !book_) {
      // A reader job finished after its reader closed: its sticky toast went with it.
      if (readerJob) clearToast();
      handleFinished(worker().take());
    }
  }
  // B-M1: a cut-off job that has ended left its (revoked) radio on.
  if (!radioScreen) switchOffOrphanRadio();
  // A-M1 / B-H3: the request to deliver lives in RAM only, so a delivery cut short left its work waiting for
  // the next sleep or the next book close (File Transfer restarts the device right after it cancelled the
  // job; a radio screen took the radio; the server did not answer). Home in front again, or for the first
  // time after a boot: unsent work is delivered. The gates of an automatic job apply as ever (battery,
  // memory, the Wi-Fi backoff).
  policy::HomeResend resend;
  resend.homeInFront = deliveryAllowed;
  resend.homeWasInFront = homeInFront_;
  resend.deliveryRequested = exitDeliveryRequested_;
  resend.deliveryRunning = worker().busy() && jobKindInFlight_ == JobKind::Delivery;
  resend.nowMs = millis();
  resend.lastDeliveryMs = lastDeliveryMs_;
  homeInFront_ = deliveryAllowed;
  if (policy::homeResendDue(resend) && !book_ && unsentWorkWaits()) {
    LOG_INF(TAG, "Home in front: unsent work is delivered");
    exitDeliveryRequested_ = true;
  }
  if (exitDeliveryRequested_ && deliveryAllowed && !book_ && !worker().busy() && !job_) {
    exitDeliveryRequested_ = false;
    startExitDelivery();
  }
  // A session closed outside finishJob() (a kept radio released here or by a follow-up that did not start).
  if (!job_ && !worker().busy()) logRadioSession(jobKindInFlight_, book_ ? book_->bookId : 0);
}

void SyncService::cancelAndWait(const bool callerTakesRadio) {
  // A caller that takes the radio owns it from here, also one revoked earlier.
  if (callerTakesRadio) revokedOrphan_ = false;
  if (worker().busy()) {
    const bool readerJob = jobKindInFlight_ != JobKind::Delivery;
    if (!readerJob) deliveryCutOff_ = true;
    worker().cancel();
    // Already cut off and still stuck: the radio is revoked, so there is nothing to wait for again (every
    // later step, the reader closing, sleep, a Wi-Fi screen, would wait its own 5 s).
    const bool cutOffBefore = net::radioRevoked() && worker().running();
    if (cutOffBefore) {
      LOG_INF(TAG, "Sync job already cut off: not waiting again");
      if (readerJob) clearToast();
      return;
    }
    if (!worker().waitIdle(kCancelWaitMs)) {
      // Stuck in DNS or a TCP connect (they do not poll the abort): the caller
      // takes the radio now, so the job must not touch it again.
      LOG_ERR(TAG, "Sync worker still busy after cancel: radio revoked");
      net::revokeRadio();
      if (!callerTakesRadio) revokedOrphan_ = true;
      logSkip(jobKindInFlight_, "cancel_timeout");
      if (readerJob) clearToast();
      return;
    }
    if (readerJob) clearToast();  // a sticky "syncing..." toast must not outlive its job
    handleFinished(worker().take());
    return;
  }
  if (readerJobReady_) finishJob();
}

size_t SyncService::fillPendingItems(NetJob& job, const policy::Trigger trigger, const bool honourAutoPush) {
  uint64_t ids[NetJob::kMaxItems] = {};
  const size_t count = bookstate::listPending(ids, NetJob::kMaxItems);
  job.itemCount = 0;
  for (size_t i = 0; i < count && job.itemCount < NetJob::kMaxItems; ++i) {
    NetItem& item = job.items[job.itemCount];
    if (bookstate::load(ids[i], item.state) != bookstate::LoadStatus::Loaded) continue;
    if (honourAutoPush ? !policy::autoPushAllowed(item.state) : !item.state.pending.present) continue;
    item.bookId = ids[i];
    item.push = true;
    item.pull = false;
    item.trigger = trigger;
    ++job.itemCount;
  }
  return job.itemCount;
}

// Called only after the reader captured a push (requestExitDelivery()) or Home
// found unsent work (unsentWorkWaits()), so a skip always leaves something
// undelivered: log it.
void SyncService::startExitDelivery() {
  if (!BOOKFUSION_STORE.autoDeliveryEnabled()) return;
  const Gate gate = automaticGate();
  if (gate != Gate::Ok) {
    if (gate != Gate::SignedOut) logSkip(JobKind::Delivery, gateName(gate));
    // Home looks for unsent work again in a minute at the earliest (one skip line, not one per visit).
    noteDeliveryEnded(false);
    return;
  }
  NetJob* job = newJob(JobKind::Delivery);
  if (!job) {
    logSkip(JobKind::Delivery, gateName(Gate::LowMemory));
    return;
  }
  const size_t positions = fillPendingItems(*job, policy::Trigger::Auto, true);
  if (positions + hlsync::attachPending(*job, false) == 0) {
    // Queued work an automatic delivery leaves out (a highlight book paused after its failures, or one whose
    // state cannot be read): as for a gate above, Home does not look again on every visit.
    finishJob();
    noteDeliveryEnded(false);
    return;
  }
  if (!prepareCommon(*job)) {
    finishJob();
    logSkip(JobKind::Delivery, "no_credential");
    noteDeliveryEnded(false);
    return;
  }
  job->deadlineMs = policy::jobDeadline(millis(), policy::kAutoJobDeadlineMs);
  deliveryCutOff_ = false;
  startJob(JobKind::Delivery);
}

void SyncService::deliverOnSleep() {
  const bool forced = forceSleepDelivery_;
  forceSleepDelivery_ = false;
  exitDeliveryRequested_ = false;
  cancelAndWait();
  if (!BOOKFUSION_STORE.canSync()) return;
  if (!forced && !BOOKFUSION_STORE.autoDeliveryEnabled()) return;
  // Log a skip only when a push is waiting (this runs on every sleep).
  uint64_t firstPending = 0;
  if (worker().busy() || job_) {
    if (bookstate::listPending(&firstPending, 1) > 0) logSkip(JobKind::Delivery, "busy_after_cancel");
    return;
  }
  // "Sync & sleep" is a manual sync: no battery floor and no Wi-Fi backoff.
  const Gate gate = forced ? manualGate() : automaticGate();
  if (gate != Gate::Ok) {
    if (bookstate::listPending(&firstPending, 1) > 0) logSkip(JobKind::Delivery, gateName(gate));
    if (forced) setStatus(gateMessage(gate));
    return;
  }
  NetJob* job = newJob(JobKind::Delivery);
  if (!job) {
    logSkip(JobKind::Delivery, gateName(Gate::LowMemory));
    return;
  }
  const size_t positions = fillPendingItems(*job, forced ? policy::Trigger::Manual : policy::Trigger::Auto, !forced);
  if (positions + hlsync::attachPending(*job, forced) == 0) {
    finishJob();
    return;
  }
  if (!prepareCommon(*job)) {
    finishJob();
    logSkip(JobKind::Delivery, "no_credential");
    return;
  }
  job->wifiTimeoutMs = kSleepWifiConnectMs;
  job->deadlineMs = millis() + kSleepDeadlineMs;
  if (job->deadlineMs == 0) job->deadlineMs = 1;
  jobKindInFlight_ = JobKind::Delivery;
  runNetJob(*job, nullptr);
  applyPushResults(*job);
  // "Sync & sleep" shows nothing on screen (the sleep screen is up): its
  // result goes to the Settings status line.
  if (forced) setStatus(deliveryMessage(*job));
  finishJob();
}

const char* SyncService::deliveryMessage(const NetJob& job) {
  if (job.wifiResult == net::WifiResult::RadioBusy) return tr(STR_BOOKFUSION_RADIO_BUSY);
  if (!net::wifiUsable(job.wifiResult)) return tr(STR_BOOKFUSION_WIFI_FAILED);
  // Highlights: a problem, or what they sent, is reported when the positions have nothing worse to say.
  const char* highlightText = hlsync::deliveryText(job);
  if (job.itemCount == 0) return highlightText ? highlightText : tr(STR_BOOKFUSION_SYNCED);
  // The most serious outcome of the items wins.
  enum Rank : uint8_t { Synced, Conflict, Failed, Rejected, Gone, Relink };
  Rank worst = Synced;
  for (uint8_t i = 0; i < job.itemCount && i < NetJob::kMaxItems; ++i) {
    Rank rank = Failed;  // not sent (deadline, low memory, transport)
    if (!job.items[i].attempted) {
      worst = std::max(worst, rank);
      continue;
    }
    switch (static_cast<PushOutcome>(job.items[i].pushOutcome)) {
      case PushOutcome::Synced:
      case PushOutcome::None:  // reached BookFusion, nothing left to send
        rank = Synced;
        break;
      case PushOutcome::Conflict:
        rank = Conflict;
        break;
      case PushOutcome::NeedsRelink:
        rank = Relink;
        break;
      case PushOutcome::Rejected:
        rank = Rejected;
        break;
      case PushOutcome::BookGone:
        rank = Gone;
        break;
      case PushOutcome::RetryLater:
        rank = Failed;
        break;
    }
    worst = std::max(worst, rank);
  }
  switch (worst) {
    case Synced:
      return highlightText ? highlightText : tr(STR_BOOKFUSION_SYNCED);
    case Conflict:
      // Held back: BookFusion has a newer position from another device.
      return tr(STR_BOOKFUSION_CONFLICT);
    case Failed:
      return job.lowMemory ? tr(STR_BOOKFUSION_LOW_MEMORY) : tr(STR_BOOKFUSION_NETWORK_ERROR);
    case Rejected:
      return tr(STR_BOOKFUSION_REJECTED);
    case Gone:
      // 404: the id is no longer in the account's library (DESIGN §4 Push 3).
      return tr(STR_BOOKFUSION_NOT_LINKED);
    case Relink:
      return tr(STR_BOOKFUSION_RELINK_NEEDED);
  }
  return tr(STR_BOOKFUSION_NETWORK_ERROR);
}

bool SyncService::syncOutsideReader(GfxRenderer& renderer) {
  const Gate gate = manualGate();
  if (gate != Gate::Ok) {
    showPopup(renderer, gateMessage(gate));
    delay(kResultPopupMs);
    return true;
  }
  NetJob* job = newJob(JobKind::Delivery);
  if (!job) {
    showPopup(renderer, tr(STR_BOOKFUSION_LOW_MEMORY));
    delay(kResultPopupMs);
    return true;
  }
  const size_t positions = fillPendingItems(*job, policy::Trigger::Manual, false);
  if (positions + hlsync::attachPending(*job, true) == 0) {
    finishJob();
    setStatus(tr(STR_BOOKFUSION_UP_TO_DATE));
    showPopup(renderer, tr(STR_BOOKFUSION_UP_TO_DATE));
    delay(kResultPopupMs);
    return true;
  }
  if (!prepareCommon(*job)) {
    finishJob();
    showPopup(renderer, tr(STR_BOOKFUSION_NO_WIFI));
    delay(kResultPopupMs);
    return true;
  }
  showPopup(renderer, tr(STR_BOOKFUSION_SYNCING));
  job->deadlineMs = millis() + kManualDeadlineMs;
  jobKindInFlight_ = JobKind::Delivery;
  runNetJob(*job, nullptr);
  applyPushResults(*job);
  const char* message = deliveryMessage(*job);
  finishJob();
  noteDeliveryEnded(false);
  setStatus(message);
  showPopup(renderer, message);
  delay(kResultPopupMs);
  return true;
}

// ---- results ------------------------------------------------------------------------

PushOutcome SyncService::applyPush(BookState& state, const NetItem& item) {
  if (!item.attempted) return PushOutcome::None;
  policy::applyRemoteSeen(state, item.getKind, item.remote);
  if (item.getKind == api::ResultKind::Unauthorized) {
    markNeedsRelink();
    return PushOutcome::NeedsRelink;
  }
  if (!item.push) return PushOutcome::None;
  switch (item.guard) {
    case policy::GuardAction::NothingPending:
      return PushOutcome::None;
    case policy::GuardAction::Conflict:
      policy::applyConflict(state);
      return PushOutcome::Conflict;
    case policy::GuardAction::NeedsRelink:
      markNeedsRelink();
      return PushOutcome::NeedsRelink;
    case policy::GuardAction::RetryLater:
      return PushOutcome::RetryLater;
    case policy::GuardAction::BookGone:
      return PushOutcome::BookGone;
    case policy::GuardAction::Post:
      break;
  }
  if (!item.postAttempted) {
    return item.postKind == api::ResultKind::Rejected ? PushOutcome::Rejected : PushOutcome::RetryLater;
  }
  switch (policy::applyPostResult(state, item.postKind, item.post, item.postedCfi)) {
    case policy::PostOutcome::Synced:
      return PushOutcome::Synced;
    case policy::PostOutcome::BookGone:
      return PushOutcome::BookGone;
    case policy::PostOutcome::NeedsRelink:
      markNeedsRelink();
      return PushOutcome::NeedsRelink;
    case policy::PostOutcome::RetryLater:
      return PushOutcome::RetryLater;
    case policy::PostOutcome::Rejected:
      return PushOutcome::Rejected;
  }
  return PushOutcome::RetryLater;
}

void SyncService::applyPushResults(NetJob& job) {
  if (job.wifiAttempted) {
    if (job.wifiResult == net::WifiResult::Failed) {
      noteWifiFailure(job);
    } else if (net::wifiUsable(job.wifiResult) && BOOKFUSION_STORE.getWifiFailEpoch() != 0) {
      BOOKFUSION_STORE.setWifiFailEpoch(0);
      BOOKFUSION_STORE.saveToFile();
    }
  }
  hlsync::applyNet(job);
  if (job.kind == JobKind::TitleLink) {
    if (job.searchKind == api::ResultKind::Unauthorized) markNeedsRelink();
    return;
  }
  if (!net::wifiUsable(job.wifiResult)) {
    logJob(job, job.itemCount ? job.items[0].bookId : 0, 0, net::wifiResultName(job.wifiResult));
    return;
  }
  HeapObject<BookState> loaded;
  // Automatic pushes show nothing on screen: an outcome the user has to act on
  // goes to the Settings status line (DESIGN §4 Push 3). Manual syncs set
  // their own status from the outcomes after this returns.
  bool autoGone = false;
  bool autoRejected = false;
  for (uint8_t i = 0; i < job.itemCount && i < NetJob::kMaxItems; ++i) {
    NetItem& item = job.items[i];
    if (!item.attempted) continue;
    BookState* state = nullptr;
    if (book_ && book_->stateReady && book_->bookId == item.bookId) {
      state = &book_->state;
    } else {
      if (!loaded && !allocPreferPsram(loaded)) {
        LOG_ERR(TAG, "OOM: delivery state");
        break;
      }
      if (bookstate::load(item.bookId, *loaded.get()) == bookstate::LoadStatus::Unavailable) continue;
      state = loaded.get();
    }
    const PushOutcome outcome = applyPush(*state, item);
    item.pushOutcome = static_cast<uint8_t>(outcome);
    // A push this delivery kept (conflict, retry, rejected) goes behind the
    // others in pending.json, so stuck books cannot starve older pushes.
    const bool keptPush = item.push && outcome != PushOutcome::Synced && outcome != PushOutcome::None;
    const auto order = keptPush ? bookstate::PendingOrder::Back : bookstate::PendingOrder::Front;
    if (!bookstate::save(*state, order)) LOG_ERR(TAG, "Book state not saved after a sync");
    // The reader logs the pull half of its own jobs.
    if (item.push) logItem(job, item, pushOutcomeName(outcome));
    if (item.push && item.trigger == policy::Trigger::Auto) {
      autoGone = autoGone || outcome == PushOutcome::BookGone;
      autoRejected = autoRejected || outcome == PushOutcome::Rejected;
    }
  }
  // Transient failures (network, 5xx, conflict) are retried or prompted on
  // their own and leave the line alone; the relink text is never replaced.
  const char* attention =
      autoGone ? tr(STR_BOOKFUSION_NOT_LINKED) : (autoRejected ? tr(STR_BOOKFUSION_REJECTED) : nullptr);
  if (attention && !BOOKFUSION_STORE.getNeedsRelink()) setStatus(attention);
}

void SyncService::noteWifiFailure(const NetJob& job) {
  (void)job;
  const int64_t now = trustedEpoch();
  if (now <= 0) return;
  BOOKFUSION_STORE.setWifiFailEpoch(static_cast<uint32_t>(now));
  BOOKFUSION_STORE.saveToFile();
}

void SyncService::markNeedsRelink() {
  if (!BOOKFUSION_STORE.isSignedIn() || BOOKFUSION_STORE.getNeedsRelink()) return;
  BOOKFUSION_STORE.setNeedsRelink(true);
  BOOKFUSION_STORE.setLastStatus(tr(STR_BOOKFUSION_RELINK_NEEDED),
                                 static_cast<uint32_t>(std::max<int64_t>(0, trustedEpoch())));
  BOOKFUSION_STORE.saveToFile();
}

void SyncService::setStatus(const char* text) {
  if (!text || !BOOKFUSION_STORE.isSignedIn()) return;
  BOOKFUSION_STORE.setLastStatus(text, static_cast<uint32_t>(std::max<int64_t>(0, trustedEpoch())));
  BOOKFUSION_STORE.saveToFile();
}

void SyncService::logItem(const NetJob& job, const NetItem& item, const char* decision) {
  synclog::append(jobKindName(job.kind), item.bookId, item.postAttempted ? item.postStatus : item.getStatus, decision,
                  job.heapStart, job.heapMin);
}

void SyncService::logJob(const NetJob& job, const uint64_t bookId, const int httpStatus, const char* decision) {
  synclog::append(jobKindName(job.kind), bookId, httpStatus, decision, job.heapStart, job.heapMin);
}

// ---- reader toast ---------------------------------------------------------------------------

void SyncService::setToastText(const char* text, const bool sticky) {
  copyText(toast_, sizeof(toast_), text);
  toastSticky_ = sticky;
  toastShownAt_ = millis();
  toastVisible_.store(toast_[0] != '\0', std::memory_order_release);
}

}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
