// BookFusion allocation-survivor test (and probe): runs the reader's BookFusion open sync with its highlight
// follow-up through the real firmware code (SyncService, the BFSync worker on its own thread, runNetJob,
// BookFusionNet (bringUp/tearDown and the radio session), hlsync main-task and worker halves, the list
// parser, the reconcile, ClippingStore and its BookFusion bridge, SyncFiles, BookState, sync.log) against an
// in-process mock of the BookFusion API, records every heap block, and classifies it where the X4 Pro
// would place it (AllocProbe.h: the malloc() policy BookFusionNet switches for a radio session).
//
//   allocprobe [highlights] [local clippings] [--no-highlights] [--old-policy] [--no-prep] [--session-prep]
//
// One process = one boot. Each "open" is one reader open of the same book (close in between):
//   r1 first sync (no map: every remote highlight is imported, local clippings are queued as creates)
//   r2 the queued creates are POSTed by the follow-up, then the list is fetched again and reconciled
//   r3 changes on both sides; r4 steady state (nothing changed on either side)
// The driver repeats what EpubReaderActivity::bookFusionLoop() does with a finished job (src/bookfusion/
// BookFusionReaderHooks.cpp: takeReaderJob, the pull decision "unchanged", finishJob(keepRadio),
// startHighlightsFollowUp, beginReaderReconcile, stepReconcile once per loop) and calls SyncService::poll()
// as the main loop does.
//
// The boot runs bookfusion::net::prepareRadio() as main.cpp setup() does (signed in): the objects the Wi-Fi
// driver, the PHY and the handshake's hardware crypto make lazily and never free (ProbeStubs.cpp), and the
// room of Arduino's network event list (stubs/WiFi.h). --session-prep skips that boot call (the first radio
// session prepares them, before the driver's init).
//
// Checks (exit status 1 when one fails):
//   - no block allocated while a radio session was open (radio_up, the driver's init .. radio_down) is still
//     alive in internal RAM when the radio goes off: such a block splits the largest internal block for the
//     rest of the boot;
//   - no internal block allocated by the highlights follow-up (its job, the reconcile) is alive at the end of
//     the run, except the documented ones (kDocumented);
//   - the session's driver init had static TX buffers and kSessionStaticRxBuffers static RX buffers, and the
//     session restored the malloc() policy and the buffer mode;
//   - the TLS gate in a session (PSRAM policy) passes a heavy reader's heap that met the internal floor before
//     the policy (the floor less the static TX buffers), and fails it outside a session, below it, or without
//     PSRAM;
//   - sync.log has one radio line per session, with the session's lowest heap (low=).
// --old-policy models the firmware before the session policy (heap_caps_malloc_extmem_enable() ignored) and
// --no-prep the firmware without prepareRadio() (the stubs ignore its calls); both check the opposite of the
// first check: session blocks do outlive the radio in internal RAM, so the model sees what they fix.

#include <AllocProbe.h>
#include <Arduino.h>
#include <BookFusionStore.h>
#include <Epub.h>
#include <HalStorage.h>
#include <TestBook.h>
#include <WiFi.h>

#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "ClippingStore.h"
#include "ProbeServer.h"
#include "bookfusion/BookFusionHighlights.h"
#include "bookfusion/BookFusionNet.h"
#include "bookfusion/BookFusionSyncService.h"
#include "bookfusion/BookFusionSyncWorker.h"

extern std::atomic<int64_t> probeNow;

namespace {

constexpr uint64_t kBookId = 4100101;
char runPrefix[16] = "boot";
int radioUps = 0;
int radioDowns = 0;
int failures = 0;
size_t sessionSurvivorsTotal = 0;

// The TLS gate (bookfusion::net::heapAllowsTls()) with a heavy reader's heap: the internal free heap and
// largest block that met the floor while Arduino's dynamic TX buffers were in use now hold the session's static
// TX buffers too; PSRAM has room. Checked by probeConnected() (the worker, in the session) and after the run.
namespace bfnet = bookfusion::net;
constexpr ProbeHeapFigures kHeavyReader{bfnet::kMinFreeHeapForTls - bfnet::kSessionStaticTxBytes,
                                        bfnet::kMinMaxAllocForTls - bfnet::kSessionStaticTxBytes, 3000000, 2000000};
constexpr ProbeHeapFigures kBelowFloor{bfnet::kMinFreeHeapForTls - bfnet::kSessionStaticTxBytes - 1,
                                       bfnet::kMinMaxAllocForTls, 3000000, 2000000};
constexpr ProbeHeapFigures kNoPsramRoom{kHeavyReader.freeHeap, kHeavyReader.maxAllocHeap, 30000, 16000};
std::atomic<int> gateChecks{0};
std::atomic<int> gateFailures{0};

bool gateWith(const ProbeHeapFigures& figures) {
  probeHeapFigures = &figures;
  const bool allowed = bfnet::heapAllowsTls();
  probeHeapFigures = nullptr;
  return allowed;
}

// Internal blocks the highlights follow-up may leave behind (made after the radio went off, so never inside
// the Wi-Fi buffers): the clipping store's record array grows by the highlights imported for the open book,
// and the store's last status text (SyncService::setStatus() -> BookFusionStore::setLastStatus(), one string
// replaced by the next status) grows when the reconcile's summary is longer than any status before it (with
// hundreds of highlights its counts have more digits). Only repo frames are matched (the store is a stub here).
const char* const kDocumented[] = {"ClippingStore::bookFusionApply", "SyncService::setStatus"};

void fail(const char* run, const char* what) {
  ++failures;
  std::printf("FAIL %s: %s\n", run, what);
}

// ---- fixture: invented text only ------------------------------------------------------------------------
uint32_t rngState = 0x1234567u;
uint32_t rnd() {
  rngState = rngState * 1664525u + 1013904223u;
  return rngState >> 8;
}

std::string word() {
  static const char* syl[] = {"ka",  "lo", "mi", "ra",  "ten", "dor", "vi",   "su", "ne",  "pa",  "ri", "gol",
                              "fen", "tu", "sa", "mor", "li",  "ven", "ostr", "be", "qua", "zim", "ul", "het"};
  std::string w;
  const int n = 1 + static_cast<int>(rnd() % 3);
  for (int i = 0; i < n; ++i) w += syl[rnd() % (sizeof(syl) / sizeof(syl[0]))];
  return w;
}

std::string sentence() {
  std::string s;
  const int n = 8 + static_cast<int>(rnd() % 9);
  for (int i = 0; i < n; ++i) {
    std::string w = word();
    if (i == 0) w[0] = static_cast<char>(w[0] - 'a' + 'A');
    s += (i ? " " : "") + w;
  }
  return s + ".";
}

struct Chapter {
  std::string title;
  std::vector<std::string> paragraphs;
  std::string text;  // title + paragraphs, the text the offsets count in
  std::vector<size_t> paragraphStart;
};

std::vector<Chapter> chapters;

std::string chapterXhtml(const Chapter& c) {
  std::string body = "<h2>" + c.title + "</h2>";
  for (const std::string& p : c.paragraphs) body += "<p>" + p + "</p>";
  return bfpos_test::chapter(body);
}

Epub makeBook(const int chapterCount) {
  std::vector<std::string> docs;
  for (int ci = 0; ci < chapterCount; ++ci) {
    Chapter c;
    c.title = "Chapter " + std::to_string(ci + 1) + ": " + word() + " " + word() + " " + word();
    c.text = c.title;
    const int paragraphs = 30 + static_cast<int>(rnd() % 20);
    for (int p = 0; p < paragraphs; ++p) {
      std::string para;
      const int sentences = 3 + static_cast<int>(rnd() % 4);
      for (int s = 0; s < sentences; ++s) para += (s ? " " : "") + sentence();
      c.paragraphStart.push_back(c.text.size());
      c.text += para;
      c.paragraphs.push_back(para);
    }
    docs.push_back(chapterXhtml(c));
    chapters.push_back(std::move(c));
  }
  Epub epub = bfpos_test::simpleBook(docs);
  for (const Chapter& c : chapters) epub.tocTitles.push_back(c.title);
  return epub;
}

std::string noteText(const int i) {
  std::string n;
  const int sentences = 1 + i % 4;
  for (int s = 0; s < sentences; ++s) n += (s ? (i % 10 == 0 ? "\n" : " ") : "") + sentence();
  return n;
}

// Quote = a run of whole words of one paragraph; offsets in that chapter's text (ASCII: UTF-16 == bytes).
void addRemoteHighlights(const int count) {
  auto& s = probeserver::state();
  for (int i = 0; i < count; ++i) {
    const int ci = i % static_cast<int>(chapters.size());
    const Chapter& c = chapters[static_cast<size_t>(ci)];
    const size_t pi = static_cast<size_t>((i * 7 + 3) % static_cast<int>(c.paragraphs.size()));
    const std::string& para = c.paragraphs[pi];
    size_t from = para.find(' ', para.size() / 4);
    from = from == std::string::npos ? 0 : from + 1;
    size_t to = from;
    const int words = 6 + (i * 5) % 30;
    for (int w = 0; w < words; ++w) {
      const size_t next = para.find(' ', to + 1);
      if (next == std::string::npos) break;
      to = next;
    }
    if (to <= from) to = para.size();
    probeserver::Highlight h;
    h.id = 70000 + static_cast<uint32_t>(i);
    h.bookId = kBookId;
    h.chapter = ci;
    h.chapterTitle = c.title;
    h.quote = para.substr(from, to - from);
    const size_t abs = c.paragraphStart[pi] + from;
    h.start = static_cast<uint32_t>(abs);
    h.end = static_cast<uint32_t>(abs + h.quote.size());
    h.prefix = c.text.substr(abs >= 32 ? abs - 32 : 0, abs >= 32 ? 32 : abs);
    h.suffix = c.text.substr(abs + h.quote.size(), 32);
    if (i % 3 == 0) h.note = noteText(i);
    h.color = i % 4 == 0 ? "#ff8080" : "#ffff33";
    h.addedAt = "2026-11-" + std::to_string(10 + i % 18) + "T08:00:00.000Z";
    h.updatedAt = h.addedAt;
    s.highlights.push_back(h);
  }
}

void addLocalClippings(const int count) {
  for (int i = 0; i < count; ++i) {
    const size_t ci = static_cast<size_t>((i * 3 + 1) % static_cast<int>(chapters.size()));
    const Chapter& c = chapters[ci];
    const size_t pi = c.paragraphs.size() - 1 - static_cast<size_t>(i % 5);
    const std::string& para = c.paragraphs[pi];
    const size_t end = para.find('.', 0);
    const std::string text = para.substr(0, end == std::string::npos ? para.size() : end + 1);
    char title[CLIPPING_CHAPTER_TITLE_MAX];
    std::snprintf(title, sizeof(title), "%s", c.title.c_str());
    const auto result =
        CLIPPINGS.addClipping(static_cast<uint16_t>(ci), 3, 3, 12, 0, 9, 10, title, UINT16_MAX, text, UINT16_MAX, 0);
    if (result != ClippingStore::AddResult::Added) std::fprintf(stderr, "local clipping %d not added\n", i);
  }
}

// ---- the reader loop ---------------------------------------------------------------------------------------
using bookfusion::JobKind;
using bookfusion::NetJob;
using bookfusion::OpenBook;
namespace hlsync = bookfusion::hlsync;

void markRun(const char* what) {
  char name[40];
  std::snprintf(name, sizeof(name), "%s:%s", runPrefix, what);
  probe::mark(name);
}

// BookFusionReaderHooks.cpp startHighlightsFollowUp()
void startHighlightsFollowUp(const Epub& epub, OpenBook& book, const bool manual) {
  auto& sync = BFSYNC;
  std::unique_ptr<hlsync::NetWork> work;
  if (!BOOKFUSION_STORE.getNeedsRelink() && hlsync::enabled() && !book.promptOpen) {
    work = hlsync::buildReaderWork(epub, book, CLIPPINGS, manual, manual || BOOKFUSION_STORE.autoDeliveryEnabled());
  }
  markRun("followup_built");
  const bookfusion::Gate gate = sync.startHighlights(std::move(work), manual);
  if (gate != bookfusion::Gate::Ok)
    std::fprintf(stderr, "%s: highlight follow-up gate %s\n", runPrefix, bookfusion::gateName(gate));
}

bool openAndSync(const Epub& epub) {
  auto& sync = BFSYNC;
  markRun("open");
  OpenBook* book = sync.beginBook(epub);
  if (!book) return false;
  sync.linkBook(kBookId);
  sync.ensureMap(epub);
  markRun("open_ready");
  const bookfusion::Gate gate = sync.startOpenPull(probeNow.load());
  if (gate != bookfusion::Gate::Ok) {
    std::fprintf(stderr, "%s: open pull gate %s\n", runPrefix, bookfusion::gateName(gate));
    return false;
  }
  bool openTaken = false;
  bool hlTaken = false;
  const auto started = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - started < std::chrono::seconds(30)) {
    sync.poll(false, false);
    if (NetJob* job = sync.takeReaderJob()) {
      const bool manualJob = job->kind == JobKind::Manual;
      const bool followUp = job->keepRadio && bookfusion::net::wifiUsable(job->wifiResult) && !job->cancelled;
      if (job->kind == JobKind::Highlights) {
        markRun("hl_taken");
        const char* message = hlsync::beginReaderReconcile(*job, epub, *book, CLIPPINGS);
        if (message) sync.setStatus(message);
        hlTaken = true;
      } else {
        markRun("open_taken");
        sync.logItem(*job, job->items[0], "pull:unchanged");  // bookFusionDecidePull(), nothing new
        openTaken = true;
      }
      sync.finishJob(followUp);
      markRun(hlTaken && !followUp ? "hl_released" : "open_released");
      if (followUp) startHighlightsFollowUp(epub, *book, manualJob);
    }
    if (hlsync::reconcileActive()) {
      const char* message = nullptr;
      bool manual = false;
      hlsync::stepReconcile(epub, *book, CLIPPINGS, true, message, manual);
      if (message && manual) sync.setStatus(message);
    }
    const bool wantHl = BOOKFUSION_STORE.getSyncHighlights();
    if (openTaken && (!wantHl || hlTaken) && !hlsync::reconcileActive() && !sync.readerJobPending()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  sync.poll(false, false);
  markRun("sync_done");
  return openTaken;
}

void closeBook() {
  markRun("close");
  BFSYNC.endBook();
  hlsync::endSession();
}

void printRequests(const char* run, size_t& seen) {
  PROBE_MUTE;
  const auto& r = probeserver::state().requests;
  std::printf("-- %s requests:", run);
  for (; seen < r.size(); ++seen) std::printf(" [%s]", r[seen].c_str());
  std::printf("\n");
}

}  // namespace

void probeRadio(const bool up) {
  char name[40];
  std::snprintf(name, sizeof(name), "%s:%s", runPrefix, up ? "radio_up" : "radio_down");
  probe::mark(name);
  (up ? radioUps : radioDowns)++;
}

void probeConnected() {
  ++gateChecks;
  const auto expect = [](const ProbeHeapFigures& figures, const bool allowed, const char* what) {
    if (gateWith(figures) == allowed) return;
    ++gateFailures;
    std::printf("FAIL %s: TLS gate in the session %s\n", runPrefix, what);
  };
  expect(kHeavyReader, true, "refuses a heavy reader's heap that met the floor before the PSRAM policy");
  expect(kBelowFloor, false, "passes an internal heap below the floor less the static TX buffers");
  expect(kNoPsramRoom, false, "passes without room in PSRAM");
}

int main(int argc, char** argv) {
  int remote = 20;
  int locals = 3;
  bool highlights = true;
  bool oldPolicy = false;
  bool noPrep = false;
  bool sessionPrep = false;
  int positional = 0;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--no-highlights") == 0) {
      highlights = false;
    } else if (std::strcmp(argv[i], "--old-policy") == 0) {
      oldPolicy = true;
    } else if (std::strcmp(argv[i], "--no-prep") == 0) {
      noPrep = true;
    } else if (std::strcmp(argv[i], "--session-prep") == 0) {
      sessionPrep = true;
    } else if (positional == 0) {
      remote = std::atoi(argv[i]);
      ++positional;
    } else {
      locals = std::atoi(argv[i]);
      ++positional;
    }
  }
  std::setvbuf(stdout, nullptr, _IOLBF, 0);

  // ---- boot (not recorded) ----
  Epub epub = makeBook(8);
  Storage.mkdir("/.crosspoint");
  Storage.mkdir(epub.getCachePath().c_str());
  BOOKFUSION_STORE.token = "probe-test-token-0123456789abcdefghijklmnopqrstuv";  // test value, 48 chars
  BOOKFUSION_STORE.accountId = 777001;
  BOOKFUSION_STORE.username = "probe-user";
  BOOKFUSION_STORE.syncHighlights = highlights;
  BOOKFUSION_STORE.lastStatus = "BookFusion: up to date";
  addRemoteHighlights(remote);
  if (!CLIPPINGS.loadForBook(epub.getPath(), epub.getTitle(), "Probe Author", "epub")) {
    std::fprintf(stderr, "clipping store not loaded\n");
    return 1;
  }
  addLocalClippings(locals);
  std::printf(
      "fixture: %zu chapters, %d remote highlights (every 3rd with a note), %d local clippings, highlights %s\n",
      chapters.size(), remote, locals, highlights ? "on" : "off");

  // main.cpp setup(), signed in: bookfusion::prepareAtBoot().
  probeIgnoreWarmup(noPrep);
  if (!sessionPrep) bookfusion::net::prepareRadio();
  // Session blocks that outlive the radio in internal RAM are the bug these model (the first check inverted).
  const bool expectSurvivors = oldPolicy || noPrep;

  probe::setIgnorePolicySwitch(oldPolicy);
  probe::start();
  probe::mark("boot");
  const probe::Counts atBoot = probe::live();
  size_t seenRequests = 0;
  const char* runs[] = {"r1", "r2", "r3", "r4"};
  for (const char* run : runs) {
    std::snprintf(runPrefix, sizeof(runPrefix), "%s", run);
    probeNow += 3600;
    if (std::strcmp(run, "r3") == 0 && highlights) {
      // Changes on both sides before r3 (r4 is the steady state again): on the server two highlights are
      // deleted, one note is edited and two new ones (with notes) appear; on the device one clipping is
      // deleted (a tombstone, pushed as a DELETE) and one is added (pushed as a create).
      PROBE_MUTE;
      auto& hs = probeserver::state().highlights;
      if (hs.size() > 4) {
        hs.erase(hs.begin() + 1);
        hs.erase(hs.begin() + 2);
        hs[0].note = noteText(7);
        hs[0].updatedAt = "2026-12-19T09:00:00.000Z";
      }
      const size_t before = hs.size();
      addRemoteHighlights(2);
      for (size_t i = before; i < hs.size(); ++i) {
        hs[i].id = 90000 + static_cast<uint32_t>(i);
        hs[i].note = noteText(static_cast<int>(i));
      }
    }
    if (std::strcmp(run, "r3") == 0 && highlights && CLIPPINGS.clippingCount() > 3) {
      CLIPPINGS.removeClippingAt(CLIPPINGS.clippingCount() - 2);
      addLocalClippings(1);
    }
    // Reader open: the clipping store is loaded for the book (as EpubReaderActivity::onEnter does).
    if (!CLIPPINGS.bookFusionReady()) CLIPPINGS.loadForBook(epub.getPath(), epub.getTitle(), "Probe Author", "epub");
    const bool ok = openAndSync(epub);
    printRequests(run, seenRequests);
    const probe::Counts now = probe::live();
    std::printf("-- %s: sync %s, clippings %zu, live recorded blocks %zu (internal %zu / %zu B)\n", run,
                ok ? "ran" : "FAILED", CLIPPINGS.clippingCount(), now.liveBlocks, now.liveInternalBlocks,
                now.liveInternalBytes);
    char from[40], to[40], title[96];
    std::snprintf(from, sizeof(from), "%s:radio_up", run);
    std::snprintf(to, sizeof(to), "%s:radio_down", run);
    std::snprintf(title, sizeof(title), "%s: blocks allocated while the radio was up that outlive radio_down", run);
    probe::reportSpanning(stdout, title, from, to);
    std::snprintf(title, sizeof(title), "%s radio window traffic", run);
    probe::reportWindowTraffic(stdout, title, from, to);

    // Check 1: nothing of the session survives it in internal RAM.
    std::snprintf(title, sizeof(title), "%s CHECK session blocks alive in internal RAM at radio_down", run);
    const size_t sessionSurvivors = probe::reportSurvivors(stdout, title, from, to, false, nullptr, 0);
    if (sessionSurvivors == SIZE_MAX) fail(run, "session marks missing or record table full");
    sessionSurvivorsTotal += sessionSurvivors == SIZE_MAX ? 0 : sessionSurvivors;
    if (!expectSurvivors && sessionSurvivors != 0) fail(run, "session blocks outlive the radio in internal RAM");
    // Check 2: the highlights follow-up leaves nothing internal behind but the documented blocks.
    if (highlights && ok) {
      char hlFrom[40], hlTo[40];
      std::snprintf(hlFrom, sizeof(hlFrom), "%s:followup_built", run);
      std::snprintf(hlTo, sizeof(hlTo), "%s:sync_done", run);
      std::snprintf(title, sizeof(title), "%s CHECK highlights follow-up blocks alive in internal RAM now", run);
      const size_t hlSurvivors = probe::reportSurvivors(stdout, title, hlFrom, hlTo, true, kDocumented,
                                                        sizeof(kDocumented) / sizeof(kDocumented[0]));
      if (hlSurvivors == SIZE_MAX) fail(run, "highlights marks missing or record table full");
      if (!expectSurvivors && hlSurvivors != 0) fail(run, "highlights follow-up blocks survive in internal RAM");
    }
    // Check 3: the session policy was in force and is undone.
    const wifi_init_config_t& driver = probeWifiDriverConfig();
    if (driver.tx_buf_type != 0 || driver.static_tx_buf_num == 0) fail(run, "Wi-Fi started without static TX buffers");
    if (driver.static_rx_buf_num != bfnet::kSessionStaticRxBuffers) fail(run, "Wi-Fi started with another RX config");
    // Check 5: the TLS gate (probeConnected() checked it in the session).
    if (gateWith(kHeavyReader)) fail(run, "TLS gate passes a heap below the internal floor outside a radio session");
    if (WiFiGenericClass::useStaticBuffers()) fail(run, "Wi-Fi static buffer mode not restored");
    if (probe::internalLimit() != probe::kInternalLimit) fail(run, "malloc() policy not restored");
    if (radioUps != radioDowns) fail(run, "radio still up after the sync");
    if (std::strcmp(run, "r4") != 0) closeBook();
  }
  probe::mark("end");
  probe::reportAlive(stdout, "end of boot (book still open after r4): recorded blocks still alive", "boot");
  (void)atBoot;
  probe::stop();

  {
    PROBE_MUTE;
    const std::string log = fake::get("/.crosspoint/bookfusion/sync.log");
    std::printf("\n-- sync.log:\n%s\n", log.c_str());
    std::printf("-- radio up %d, down %d\n", radioUps, radioDowns);
    // Check 4: one radio line per session, numbered in order, with the largest block before > after > settled.
    int radioLines = 0;
    for (size_t at = log.find(" radio#"); at != std::string::npos; at = log.find(" radio#", at + 1)) {
      ++radioLines;
      if (std::atoi(log.c_str() + at + 7) != radioLines) fail("log", "radio lines out of order");
      const size_t field = log.find(' ', at + 1);
      if (field == std::string::npos || log.compare(field + 1, 4, "blk=") != 0) fail("log", "radio line without blk=");
      const size_t end = log.find('\n', at);
      const size_t low = log.find(" low=", at);
      if (low == std::string::npos || low > end) fail("log", "radio line without low=");
    }
    if (radioLines != radioUps) fail("log", "not one radio line per session");
  }
  if (gateChecks.load() == 0) fail("gate", "the TLS gate was never checked in a session");
  failures += gateFailures.load();
  if (expectSurvivors) {
    // The model must see the bug the policy and prepareRadio() fix, or check 1 proves nothing.
    std::printf("-- %s: %zu session blocks outlived the radio in internal RAM\n", oldPolicy ? "old policy" : "no prep",
                sessionSurvivorsTotal);
    if (sessionSurvivorsTotal == 0) fail("model", "no session block outlived the radio: the model is blind");
  }
  std::printf("-- %s: %d failed check(s)\n",
              oldPolicy ? "old policy" : (noPrep ? "no prep" : (sessionPrep ? "session prep" : "session policy")),
              failures);
  std::fflush(stdout);
  std::_Exit(failures == 0 ? 0 : 1);  // the worker thread waits forever on its notification
}
