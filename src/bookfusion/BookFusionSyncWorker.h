#pragma once

// BookFusion network jobs and the static worker task that runs them
// (DESIGN.md §5.3). A job carries everything the network half needs (token
// copy, Wi-Fi credential copy, BookState snapshots); the worker brings Wi-Fi
// up, sends the requests, parses the replies (pure JSON) and tears Wi-Fi down
// again. It never touches the Epub or the renderer, and the position jobs do
// not touch the SD card: the main task applies the results (policy apply*,
// bookstate::save, store updates). The highlights stage (hlsync::runNet) does
// use the SD card, only under /.crosspoint/bookfusion-hl: it streams the
// highlight list reply to the book's .lst file, reads it back while parsing,
// and removes it when the download failed or the list is not kept (never
// after a stop, when the main task may own the card).

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <BookFusionApi.h>
#include <BookFusionBookState.h>
#include <BookFusionSyncPolicy.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "BookFusionHighlights.h"
#include "BookFusionNet.h"

namespace bookfusion {

enum class JobKind : uint8_t {
  OpenPull,    // reader open/wake: [guard GET + POST of a pending push] then the pull result
  Manual,      // "BookFusion: sync now" in the reader (push then pull, Trigger::Manual)
  Delivery,    // pending pushes of up to 4 books (after exit, outside the reader, sleep)
  TitleLink,   // books/search for a book without a sidecar
  Highlights,  // highlight push and/or search of the open book, after its position job (stage 2)
};
const char* jobKindName(JobKind kind);

struct NetItem {
  uint64_t bookId = 0;
  bool push = false;  // guard GET, then POST state.pending when decideGuard() says Post
  bool pull = false;  // the caller wants the GET result
  policy::Trigger trigger = policy::Trigger::Auto;
  BookState state;  // snapshot taken when the job was built

  bool attempted = false;  // the GET was sent (or tried)
  int getStatus = 0;
  api::ResultKind getKind = api::ResultKind::Network;
  api::ReadingPosition remote;
  policy::GuardAction guard = policy::GuardAction::NothingPending;
  bool postAttempted = false;
  int postStatus = 0;
  api::ResultKind postKind = api::ResultKind::Network;
  api::PostResponse post;
  char postedCfi[api::kCfiBufferSize] = {};
  uint8_t pushOutcome = 0;  // set by the main task: bookfusion::PushOutcome
};

struct NetJob {
  static constexpr size_t kMaxItems = 4;

  JobKind kind = JobKind::OpenPull;
  int64_t accountId = 0;  // BookFusion account the job was built for (results of another are dropped)
  uint32_t pathHash = 0;  // TitleLink: linklog::pathHash() of the book it searches for
  uint8_t itemCount = 0;
  NetItem items[kMaxItems];
  std::string token;  // copy of the account token (never logged)
  net::WifiCredentialCopy wifi;
  uint32_t wifiTimeoutMs = net::kWifiConnectMs;
  uint32_t deadlineMs = 0;  // millis() deadline for the whole job, 0 = none

  // TitleLink
  char query[api::kMaxSearchQueryBytes + 1] = {};
  int searchStatus = 0;
  api::ResultKind searchKind = api::ResultKind::Network;
  size_t candidateCount = 0;
  std::unique_ptr<api::SearchCandidate[]> candidates;

  // Outcome
  bool wifiAttempted = false;
  net::WifiResult wifiResult = net::WifiResult::Failed;
  bool lowMemory = false;  // a request was not sent: heap below the TLS floor
  bool cancelled = false;
  bool yieldedToLayout = false;  // set by the main task: cancelled because a page layout needed the memory
  net::HeapSample heapStart;
  net::HeapSample heapMin;
  char body[api::kPositionBodyBufferSize] = {};  // request body scratch

  // Highlights (stage 2): the books' highlight work, run after the position items.
  std::unique_ptr<hlsync::NetWork> hl;
  bool keepRadio = false;       // leave a radio this job connected up for the highlight follow-up (M6)
  bool radioKept = false;       // ... and it did
  bool inheritedRadio = false;  // this job runs on a radio kept by the previous one: tear it down at the end
  bool manual = false;          // Highlights: the follow-up of a manual sync

  void wipeSecrets();
};

// Runs `job` on the calling task (the worker, or the main task for the
// synchronous sleep and Home paths). Never touches SD, Epub or renderer.
void runNetJob(NetJob& job, const net::AbortFn& abort);

// A static FreeRTOS task (10 KiB stack, core 0, priority 1), started on first
// use, that runs one NetJob at a time. Main task API.
class SyncWorker {
 public:
  static SyncWorker& instance();

  // Hands `job` to the worker. False when a job is still owned by the worker
  // or the task cannot be created. The caller keeps ownership of the memory and
  // must not touch the job until take() returns it.
  bool start(NetJob* job);
  // A job is owned by the worker (running or finished but not taken yet).
  bool busy() const { return job_.load(std::memory_order_acquire) != nullptr; }
  bool running() const { return busy() && !done_.load(std::memory_order_acquire); }
  // The finished job (back to the caller), or nullptr while none finished.
  NetJob* take();
  // Asks the running job to stop at its next abort check.
  void cancel() { cancel_.store(true, std::memory_order_release); }
  // Waits up to `timeoutMs` until no job is running. True when idle.
  bool waitIdle(uint32_t timeoutMs);
  // Any task: the worker switches off a radio a finished job kept (net::takeKeptRadio()). A
  // running job is not touched (cancel() it: a cancelled job keeps no radio).
  void requestRadioOff();

 private:
  // DEV-2: the deepest path (the search download: readFixed's 2 KB buffer, then a TLS read) uses about 7.2 KB
  // by a static estimate; 10 KB keeps more than the 1.5 KiB headroom the design asks for (the high water is
  // logged after each job).
  static constexpr size_t kStackBytes = 10240;
  static constexpr size_t kStackWords = (kStackBytes + sizeof(StackType_t) - 1) / sizeof(StackType_t);

  SyncWorker() = default;
  static void taskEntry(void* context);
  void run();

  StaticTask_t taskStorage_ = {};
  StackType_t stack_[kStackWords] = {};
  std::atomic<TaskHandle_t> taskHandle_{nullptr};
  std::atomic<bool> radioOff_{false};
  std::atomic<NetJob*> job_{nullptr};
  std::atomic<bool> done_{false};
  std::atomic<bool> cancel_{false};
};

// The single BookFusion network owner: true while a job (worker or a
// synchronous path) may hold the Wi-Fi radio.
bool networkOwned();
void setNetworkOwned(bool owned);

}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
