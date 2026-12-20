#include "BookFusionSyncWorker.h"

#if CROSSINK_BOOKFUSION

#include <Arduino.h>
#include <Logging.h>
#include <Memory.h>
#include <SecureHttpClient.h>

#include <algorithm>
#include <cstring>

#include "util/TaskWatchdog.h"

namespace bookfusion {
namespace {

constexpr const char* TAG = "BFSYNC";
std::atomic<bool> networkOwnedFlag{false};

void wipeString(std::string& value) {
  std::fill(value.begin(), value.end(), '\0');
  value.clear();
}

bool deadlinePassed(const uint32_t deadlineMs) {
  return deadlineMs != 0 && static_cast<int32_t>(millis() - deadlineMs) >= 0;
}

void noteRequest(NetJob& job, const int status) {
  if (status == net::kLowMemory) job.lowMemory = true;
  if (status == net::kNotSent) job.cancelled = true;
  net::noteMinimum(job.heapMin, net::sampleHeap());
}

void runItem(NetJob& job, NetItem& item, freeink::SecureHttpClient* session, String& response,
             const net::AbortFn& abort) {
  if (!item.push && !item.pull) return;
  char path[api::kPathBufferSize];
  if (!api::readingPositionPath(item.bookId, path, sizeof(path))) {
    item.getKind = api::ResultKind::Rejected;
    return;
  }
  item.attempted = true;
  item.getStatus = net::send(session, "GET", path, nullptr, 0, job.token, response, abort, job.deadlineMs);
  noteRequest(job, item.getStatus);
  item.getKind = api::parseReadingPosition(item.getStatus, response.c_str(), response.length(), item.remote);
  response.remove(0);
  if (!item.push) return;

  item.guard = policy::decideGuard(item.state, item.getKind, item.remote, item.trigger);
  if (item.guard != policy::GuardAction::Post) return;
  api::PositionPayload payload;
  payload.cfi = item.state.pending.cfi;
  payload.chapterIndex = item.state.pending.chapterIndex;
  payload.pagePositionInBook = item.state.pending.pagePositionInBook;
  payload.percentage = item.state.pending.percentage;
  size_t length = 0;
  if (!api::buildReadingPositionBody(payload, job.body, sizeof(job.body), &length)) {
    item.postKind = api::ResultKind::Rejected;
    return;
  }
  strncpy(item.postedCfi, item.state.pending.cfi, sizeof(item.postedCfi) - 1);
  item.postedCfi[sizeof(item.postedCfi) - 1] = '\0';
  item.postAttempted = true;
  item.postStatus = net::send(session, "POST", path, job.body, length, job.token, response, abort, job.deadlineMs);
  noteRequest(job, item.postStatus);
  item.postKind = api::parsePostResponse(item.postStatus, response.c_str(), response.length(), item.post);
  response.remove(0);
}

void runSearch(NetJob& job, freeink::SecureHttpClient* session, String& response, const net::AbortFn& abort) {
  job.candidateCount = 0;
  job.candidates = makeUniqueNoThrow<api::SearchCandidate[]>(api::kMaxSearchCandidates);
  if (!job.candidates) {
    LOG_ERR(TAG, "OOM: search candidates");
    job.lowMemory = true;
    job.searchKind = api::ResultKind::Retryable;
    return;
  }
  size_t length = 0;
  if (!api::buildSearchBody(job.query, api::kDefaultSearchPerPage, 1, job.body, sizeof(job.body), &length)) {
    job.searchKind = api::ResultKind::Rejected;
    return;
  }
  job.searchStatus =
      net::send(session, "POST", api::kSearchPath, job.body, length, job.token, response, abort, job.deadlineMs);
  noteRequest(job, job.searchStatus);
  job.searchKind = api::parseSearchResults(job.searchStatus, response.c_str(), response.length(), job.candidates.get(),
                                           api::kMaxSearchCandidates, job.candidateCount);
  response.remove(0);
}

}  // namespace

const char* jobKindName(const JobKind kind) {
  switch (kind) {
    case JobKind::OpenPull:
      return "open";
    case JobKind::Manual:
      return "manual";
    case JobKind::Delivery:
      return "deliver";
    case JobKind::TitleLink:
      return "link";
    case JobKind::Highlights:
      return "highlights";
  }
  return "?";
}

void NetJob::wipeSecrets() {
  wipeString(token);
  wifi.wipe();
  memset(body, 0, sizeof(body));
}

void runNetJob(NetJob& job, const net::AbortFn& abort) {
  job.heapStart = net::sampleHeap();
  job.heapMin = job.heapStart;
  const net::AbortFn stop = [&job, &abort]() { return (abort && abort()) || deadlinePassed(job.deadlineMs); };

  setNetworkOwned(true);
  uint32_t wifiTimeout = job.wifiTimeoutMs;
  if (job.deadlineMs != 0) {
    const int32_t left = static_cast<int32_t>(job.deadlineMs - millis());
    wifiTimeout = left > 0 ? std::min<uint32_t>(wifiTimeout, static_cast<uint32_t>(left)) : 0;
  }
  job.wifiAttempted = true;
  job.wifiResult = net::bringUp(job.wifi, wifiTimeout, stop);
  job.wifi.wipe();
  net::noteMinimum(job.heapMin, net::sampleHeap());
  if (!net::wifiUsable(job.wifiResult)) {
    job.cancelled = job.wifiResult == net::WifiResult::Aborted;
    // CONC-1: a kept radio this job inherited is still on (RadioBusy: it dropped): it goes off here.
    if (job.inheritedRadio) net::tearDown();
    job.wipeSecrets();
    setNetworkOwned(false);
    return;
  }

  {
    // One TLS session for the whole job: keep-alive saves a handshake per request.
    // nullptr is fine too (pluginhttp then uses a per-request client).
    auto session = makeUniqueNoThrow<freeink::SecureHttpClient>();
    String response;
    if (job.kind == JobKind::TitleLink) {
      runSearch(job, session.get(), response, stop);
    } else {
      for (uint8_t i = 0; i < job.itemCount && i < NetJob::kMaxItems; ++i) {
        if (stop()) {
          job.cancelled = true;
          break;
        }
        runItem(job, job.items[i], session.get(), response, stop);
        resetTaskWatchdogIfSubscribed();
      }
      if (job.hl && !job.cancelled) {
        response = String();
        hlsync::runNet(*job.hl, session.get(), job.token, stop, job.deadlineMs);
        job.lowMemory = job.lowMemory || job.hl->lowMemory;
        job.cancelled = stop();
      }
    }
  }

  // Asked to stop while the last request was on its way (it then fails as a transport error): cancelled too,
  // so the radio is not kept and the main task knows the job was cut off.
  if (abort && abort()) job.cancelled = true;
  // tearDown() leaves a revoked radio alone (another owner took it meanwhile).
  const bool radioOurs = job.wifiResult == net::WifiResult::Connected ||
                         (job.inheritedRadio && job.wifiResult == net::WifiResult::AlreadyConnected);
  if (radioOurs && job.keepRadio && !job.cancelled && !net::radioRevoked()) {
    job.radioKept = true;  // the main task tears it down unless its follow-up job takes it
    net::noteRadioKept();
  } else if (radioOurs) {
    net::tearDown();
  }
  job.wipeSecrets();
  net::noteMinimum(job.heapMin, net::sampleHeap());
  setNetworkOwned(false);
}

SyncWorker& SyncWorker::instance() {
  static SyncWorker worker;
  return worker;
}

bool SyncWorker::start(NetJob* job) {
  if (!job || busy()) return false;
  TaskHandle_t task = taskHandle_.load(std::memory_order_acquire);
  if (task == nullptr) {
#ifdef SIMULATOR
    task = xTaskCreateStatic(taskEntry, "BFSync", kStackBytes, this, 1, stack_, &taskStorage_);
#else
    task = xTaskCreateStaticPinnedToCore(taskEntry, "BFSync", kStackBytes, this, 1, stack_, &taskStorage_, 0);
#endif
    if (task == nullptr) {
      LOG_ERR(TAG, "Could not start the BookFusion sync worker");
      return false;
    }
    taskHandle_.store(task, std::memory_order_release);
  }
  cancel_.store(false, std::memory_order_release);
  done_.store(false, std::memory_order_release);
  job_.store(job, std::memory_order_release);
  xTaskNotify(task, 1, eIncrement);
  return true;
}

void SyncWorker::requestRadioOff() {
  // No task yet: no job ran, so no radio was kept.
  const TaskHandle_t task = taskHandle_.load(std::memory_order_acquire);
  if (task == nullptr) return;
  radioOff_.store(true, std::memory_order_release);
  xTaskNotify(task, 1, eIncrement);
}

NetJob* SyncWorker::take() {
  NetJob* job = job_.load(std::memory_order_acquire);
  if (job == nullptr || !done_.load(std::memory_order_acquire)) return nullptr;
  done_.store(false, std::memory_order_release);
  cancel_.store(false, std::memory_order_release);
  job_.store(nullptr, std::memory_order_release);
  return job;
}

bool SyncWorker::waitIdle(const uint32_t timeoutMs) {
  const uint32_t started = millis();
  while (running()) {
    if (millis() - started >= timeoutMs) return false;
    resetTaskWatchdogIfSubscribed();
    delay(10);
  }
  return true;
}

void SyncWorker::taskEntry(void* context) { static_cast<SyncWorker*>(context)->run(); }

void SyncWorker::run() {
  while (true) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    NetJob* job = job_.load(std::memory_order_acquire);
    if (job != nullptr && !done_.load(std::memory_order_acquire)) {
      runNetJob(*job, [this]() { return cancel_.load(std::memory_order_acquire); });
      // Headroom left in the 10 KB stack after the TLS work (StackType_t units: bytes on ESP-IDF).
      LOG_INF(TAG, "Sync worker stack high water: %u", static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
      done_.store(true, std::memory_order_release);
    }
    // A page layout needs the memory of a radio the last job kept (requestRadioOff()): no job runs here, and
    // the claim keeps the main task from tearing it down or handing it to a follow-up job as well.
    if (radioOff_.exchange(false, std::memory_order_acq_rel) && net::takeKeptRadio()) {
      LOG_INF(TAG, "Kept radio switched off for a page layout");
      net::tearDown();
    }
  }
}

bool networkOwned() { return networkOwnedFlag.load(std::memory_order_acquire); }
void setNetworkOwned(const bool owned) { networkOwnedFlag.store(owned, std::memory_order_release); }

}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
