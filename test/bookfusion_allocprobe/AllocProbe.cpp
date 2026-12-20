// Process-wide malloc interposer for the BookFusion allocation probe (see AllocProbe.h).
//
// glibc lets the executable define malloc & co.; the real allocator is reached through __libc_*. operator
// new/delete of libstdc++ call malloc/free, so C++ allocations are seen too. Recording state lives in
// mmap'd tables (no allocation inside the hooks); the reports run with recording off.

#include "AllocProbe.h"

#include <cxxabi.h>
#include <dlfcn.h>
#include <esp_heap_caps.h>
#include <execinfo.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

extern "C" {
void* __libc_malloc(size_t size);
void __libc_free(void* ptr);
void* __libc_calloc(size_t count, size_t size);
void* __libc_realloc(void* ptr, size_t size);
void* __libc_memalign(size_t alignment, size_t size);
}

namespace probe {
namespace {

constexpr int kFrames = 28;
constexpr int kFreeFrames = 14;
constexpr size_t kMaxRecords = size_t{1} << 21;
constexpr size_t kTableBits = 23;
constexpr size_t kTableSize = size_t{1} << kTableBits;
constexpr uintptr_t kEmpty = 0;
constexpr uintptr_t kTomb = 1;
constexpr size_t kMaxMarks = 256;
constexpr size_t kMaxThreads = 16;

struct Record {
  void* ptr;
  size_t size;
  uint64_t allocSeq;
  uint64_t freeSeq;  // 0 while alive
  uint8_t thread;
  uint8_t freeThread;
  uint8_t frameCount;
  uint8_t freeFrameCount;
  uint8_t internal;  // placement model at allocation time
  void* frames[kFrames];
  void* freeFrames[kFreeFrames];
};

struct Slot {
  uintptr_t ptr;
  uint32_t index;
};

struct MarkEntry {
  char name[40];
  uint64_t seq;
};

Record* records = nullptr;
Slot* table = nullptr;
size_t recordCount = 0;
uint64_t seq = 0;
MarkEntry marks[kMaxMarks];
size_t markCount = 0;
char threadNames[kMaxThreads][16] = {"main"};
size_t threadNameCount = 1;
std::atomic<bool> enabled{false};
std::atomic<size_t> mallocInternalLimit{kInternalLimit};
std::atomic<bool> ignorePolicySwitch{false};
std::atomic_flag lock = ATOMIC_FLAG_INIT;
bool overflowed = false;

__thread int inHook = 0;
__thread int muteDepth = 0;
__thread int explicitInternalDepth = 0;
__thread int threadTag = 0;

struct Guard {
  Guard() {
    while (lock.test_and_set(std::memory_order_acquire)) {
    }
  }
  ~Guard() { lock.clear(std::memory_order_release); }
};

void* mapZeroed(const size_t bytes) {
  void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  return p == MAP_FAILED ? nullptr : p;
}

size_t hashPtr(const uintptr_t p) { return static_cast<size_t>((p >> 4) * 0x9E3779B97F4A7C15ULL) >> (64 - kTableBits); }

void tableInsert(const uintptr_t p, const uint32_t index) {
  size_t i = hashPtr(p);
  while (table[i].ptr != kEmpty && table[i].ptr != kTomb) i = (i + 1) & (kTableSize - 1);
  table[i].ptr = p;
  table[i].index = index;
}

bool tableTake(const uintptr_t p, uint32_t& index) {
  size_t i = hashPtr(p);
  while (table[i].ptr != kEmpty) {
    if (table[i].ptr == p) {
      index = table[i].index;
      table[i].ptr = kTomb;
      return true;
    }
    i = (i + 1) & (kTableSize - 1);
  }
  return false;
}

void onAlloc(void* p, const size_t size) {
  if (!p || !enabled.load(std::memory_order_relaxed) || inHook || muteDepth) return;
  inHook = 1;
  void* frames[kFrames + 2];
  const int n = backtrace(frames, kFrames + 2);
  {
    Guard g;
    if (recordCount < kMaxRecords) {
      Record& r = records[recordCount];
      r.ptr = p;
      r.size = size;
      r.allocSeq = ++seq;
      r.freeSeq = 0;
      r.thread = static_cast<uint8_t>(threadTag);
      r.freeThread = 0;
      r.internal = explicitInternalDepth > 0 || size <= mallocInternalLimit.load(std::memory_order_relaxed);
      const int keep = std::max(0, std::min(n - 2, kFrames));
      r.frameCount = static_cast<uint8_t>(keep);
      std::memcpy(r.frames, frames + 2, sizeof(void*) * keep);
      r.freeFrameCount = 0;
      tableInsert(reinterpret_cast<uintptr_t>(p), static_cast<uint32_t>(recordCount));
      ++recordCount;
    } else {
      overflowed = true;
    }
  }
  inHook = 0;
}

void onFree(void* p) {
  if (!p || !enabled.load(std::memory_order_relaxed) || inHook) return;
  inHook = 1;
  void* frames[kFreeFrames + 2];
  const int n = backtrace(frames, kFreeFrames + 2);
  {
    Guard g;
    uint32_t index = 0;
    if (tableTake(reinterpret_cast<uintptr_t>(p), index)) {
      Record& r = records[index];
      r.freeSeq = ++seq;
      r.freeThread = static_cast<uint8_t>(threadTag);
      const int keep = std::max(0, std::min(n - 2, kFreeFrames));
      r.freeFrameCount = static_cast<uint8_t>(keep);
      std::memcpy(r.freeFrames, frames + 2, sizeof(void*) * keep);
    }
  }
  inHook = 0;
}

// ---- symbolization ---------------------------------------------------------------------------------------

struct Loc {
  std::string func;
  std::string file;  // full path
  int line = 0;
};

enum class Kind { Repo, Harness, Json, Std, Other };

Kind kindOf(const Loc& loc) {
  const std::string& f = loc.file;
  if (f.find("/test/bookfusion_allocprobe/") != std::string::npos) return Kind::Harness;
  if (f.find("ArduinoJson") != std::string::npos) return Kind::Json;
  if (f.find("/include/c++/") != std::string::npos || f.empty() || f == "??") return Kind::Std;
  if (f.find("/test/bookfusion_position/support/") != std::string::npos) return Kind::Harness;
  if (f.find("/src/") != std::string::npos || f.find("/lib/") != std::string::npos) return Kind::Repo;
  return Kind::Other;
}

std::string shortFile(const std::string& path) {
  for (const char* root : {"/crossink-allocprobe/"}) {
    const size_t at = path.find(root);
    if (at != std::string::npos) return path.substr(at + std::strlen(root));
  }
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string shortFunc(std::string f) {
  // Drop argument lists and long namespaces for readability.
  const size_t paren = f.find('(');
  if (paren != std::string::npos) f.erase(paren);
  for (const char* ns : {"bookfusion::hlsync::", "bookfusion::hl::", "bookfusion::net::", "bookfusion::"}) {
    size_t at;
    while ((at = f.find(ns)) != std::string::npos) f.erase(at, std::strlen(ns));
  }
  if (f.size() > 60) f = f.substr(0, 57) + "...";
  return f;
}

std::map<void*, std::vector<Loc>> symbols;

std::string exePath() {
  char buf[4096];
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return {};
  buf[n] = '\0';
  return buf;
}

void symbolize(const std::set<void*>& addresses) {
  std::vector<void*> todo;
  for (void* a : addresses)
    if (!symbols.count(a)) todo.push_back(a);
  if (todo.empty()) return;
  char listPath[] = "/tmp/allocprobe-addrXXXXXX";
  const int fd = mkstemp(listPath);
  if (fd < 0) return;
  FILE* list = fdopen(fd, "w");
  // Return addresses point after the call: look up the call instruction (address - 1).
  for (void* a : todo) std::fprintf(list, "%p\n", static_cast<char*>(a) - 1);
  std::fclose(list);
  const std::string cmd = "addr2line -a -f -C -i -e '" + exePath() + "' < " + listPath;
  FILE* pipe = popen(cmd.c_str(), "r");
  if (!pipe) return;
  char line[8192];
  size_t at = 0;
  std::vector<Loc>* current = nullptr;
  std::string pendingFunc;
  bool haveFunc = false;
  while (std::fgets(line, sizeof(line), pipe)) {
    std::string s(line);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    if (s.rfind("0x", 0) == 0 && s.size() > 2 && s.find(' ') == std::string::npos && !haveFunc) {
      current = at < todo.size() ? &symbols[todo[at++]] : nullptr;
      continue;
    }
    if (!current) continue;
    if (!haveFunc) {
      pendingFunc = s;
      haveFunc = true;
    } else {
      Loc loc;
      loc.func = pendingFunc;
      const size_t colon = s.rfind(':');
      loc.file = colon == std::string::npos ? s : s.substr(0, colon);
      loc.line = colon == std::string::npos ? 0 : std::atoi(s.c_str() + colon + 1);
      const size_t disc = loc.file.find(" (discriminator");
      if (disc != std::string::npos) loc.file.erase(disc);
      current->push_back(loc);
      haveFunc = false;
    }
  }
  pclose(pipe);
  unlink(listPath);
  // Frames outside the executable (libstdc++, libc): name them with dladdr.
  for (void* a : todo) {
    std::vector<Loc>& locs = symbols[a];
    if (!locs.empty() && locs.front().func != "??") continue;
    Dl_info info;
    Loc loc;
    if (dladdr(a, &info) && info.dli_sname) {
      int status = 0;
      char* demangled = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &status);
      loc.func = status == 0 && demangled ? demangled : info.dli_sname;
      std::free(demangled);
    } else {
      loc.func = "??";
    }
    loc.file = "";
    locs.assign(1, loc);
  }
}

std::vector<Loc> expand(void* const* frames, const int count) {
  std::vector<Loc> out;
  for (int i = 0; i < count; ++i) {
    const auto it = symbols.find(frames[i]);
    if (it == symbols.end()) continue;
    for (const Loc& l : it->second) out.push_back(l);
  }
  return out;
}

// SyncService's allocPreferPsram() asks for MALLOC_CAP_SPIRAM first on the device (the host has no PSRAM
// and falls back to malloc): those blocks are PSRAM there whatever their size.
bool explicitPsram(const std::vector<Loc>& locs) {
  for (const Loc& l : locs) {
    if (l.func.find("allocPreferPsram") != std::string::npos) return true;
    if (l.line == 41 && l.file.size() >= 25 && l.file.compare(l.file.size() - 25, 25, "BookFusionSyncService.cpp") == 0)
      return true;
  }
  return false;
}

std::string frameText(const Loc& l) {
  return shortFile(l.file) + ":" + std::to_string(l.line) + " " + shortFunc(l.func);
}

// Up to `depth` repo frames (innermost first) and the first harness frame for context.
std::string chainOf(const std::vector<Loc>& locs, const size_t depth, std::string* harnessContext = nullptr) {
  std::string chain;
  size_t taken = 0;
  bool sawJson = false;
  for (const Loc& l : locs) {
    const Kind k = kindOf(l);
    if (k == Kind::Json) sawJson = true;
    if (k == Kind::Repo && taken < depth) {
      if (!chain.empty()) chain += "  <-  ";
      if (taken == 0 && sawJson) chain += "[ArduinoJson] ";
      chain += frameText(l);
      ++taken;
    }
    if (k == Kind::Harness && harnessContext && harnessContext->empty()) *harnessContext = frameText(l);
  }
  if (chain.empty()) {
    for (const Loc& l : locs) {
      if (kindOf(l) == Kind::Std) continue;
      chain = "(no repo frame) " + frameText(l);
      break;
    }
  }
  return chain;
}

const char* markBefore(const uint64_t s) {
  const char* name = "start";
  for (size_t i = 0; i < markCount; ++i) {
    if (marks[i].seq < s) name = marks[i].name;
  }
  return name;
}

bool findMark(const char* name, uint64_t& out) {
  for (size_t i = 0; i < markCount; ++i) {
    if (std::strcmp(marks[i].name, name) == 0) {
      out = marks[i].seq;
      return true;
    }
  }
  return false;
}

const char* threadName(const uint8_t t) { return t < threadNameCount ? threadNames[t] : "?"; }

struct Group {
  std::string chain;
  std::string context;
  size_t blocks = 0;
  size_t bytes = 0;
  size_t internalBlocks = 0;
  size_t internalBytes = 0;
  size_t minSize = SIZE_MAX;
  size_t maxSize = 0;
  std::set<std::string> threads;
  std::map<std::string, size_t> fates;  // fate text -> blocks
};

void printGroups(FILE* f, std::map<std::string, Group>& groups) {
  std::vector<Group*> order;
  for (auto& [k, g] : groups) order.push_back(&g);
  std::sort(order.begin(), order.end(), [](const Group* a, const Group* b) {
    if (a->internalBlocks != b->internalBlocks) return a->internalBlocks > b->internalBlocks;
    return a->bytes > b->bytes;
  });
  for (const Group* g : order) {
    std::string threads;
    for (const auto& t : g->threads) threads += (threads.empty() ? "" : ",") + t;
    std::fprintf(f, "  %4zu blk %7zu B (internal %zu blk %zu B) size %zu..%zu [%s]\n", g->blocks, g->bytes,
                 g->internalBlocks, g->internalBytes, g->minSize, g->maxSize, threads.c_str());
    std::fprintf(f, "       at  %s\n", g->chain.c_str());
    if (!g->context.empty()) std::fprintf(f, "       via %s\n", g->context.c_str());
    for (const auto& [fate, n] : g->fates) std::fprintf(f, "       %3zu x %s\n", n, fate.c_str());
  }
}

}  // namespace

void start() {
  if (!records) {
    inHook = 1;
    records = static_cast<Record*>(mapZeroed(sizeof(Record) * kMaxRecords));
    table = static_cast<Slot*>(mapZeroed(sizeof(Slot) * kTableSize));
    void* warm[4];
    backtrace(warm, 4);  // first use loads the unwinder (it allocates)
    inHook = 0;
    if (!records || !table) std::abort();
  }
  Guard g;
  std::memset(static_cast<void*>(table), 0, sizeof(Slot) * kTableSize);
  recordCount = 0;
  markCount = 0;
  overflowed = false;
  enabled.store(true);
}

void stop() { enabled.store(false); }

uint64_t mark(const char* name) {
  Guard g;
  const uint64_t s = ++seq;
  if (markCount < kMaxMarks) {
    std::snprintf(marks[markCount].name, sizeof(marks[markCount].name), "%s", name);
    marks[markCount].seq = s;
    ++markCount;
  }
  return s;
}

void setThreadName(const char* name) {
  Guard g;
  for (size_t i = 0; i < threadNameCount; ++i) {
    if (std::strcmp(threadNames[i], name) == 0) {
      threadTag = static_cast<int>(i);
      return;
    }
  }
  if (threadNameCount < kMaxThreads) {
    std::snprintf(threadNames[threadNameCount], sizeof(threadNames[0]), "%s", name);
    threadTag = static_cast<int>(threadNameCount++);
  }
}

Mute::Mute() { ++muteDepth; }
Mute::~Mute() { --muteDepth; }

ExplicitInternal::ExplicitInternal() { ++explicitInternalDepth; }
ExplicitInternal::~ExplicitInternal() { --explicitInternalDepth; }

size_t internalLimit() { return mallocInternalLimit.load(); }
void setIgnorePolicySwitch(const bool ignore) { ignorePolicySwitch.store(ignore); }

Counts live() {
  Counts c;
  Guard g;
  for (size_t i = 0; i < recordCount; ++i) {
    const Record& r = records[i];
    if (r.freeSeq) continue;
    ++c.liveBlocks;
    c.liveBytes += r.size;
    if (r.internal) {
      ++c.liveInternalBlocks;
      c.liveInternalBytes += r.size;
    }
  }
  return c;
}

void reportSpanning(void* out, const char* title, const char* fromMark, const char* toMark) {
  const bool was = enabled.exchange(false);
  FILE* f = static_cast<FILE*>(out);
  uint64_t from = 0, to = 0;
  if (!findMark(fromMark, from) || !findMark(toMark, to)) {
    std::fprintf(f, "\n== %s: marks %s/%s not found\n", title, fromMark, toMark);
    enabled.store(was);
    return;
  }
  std::vector<const Record*> picked;
  for (size_t i = 0; i < recordCount; ++i) {
    const Record& r = records[i];
    if (r.allocSeq > from && r.allocSeq < to && (r.freeSeq == 0 || r.freeSeq > to)) picked.push_back(&r);
  }
  std::set<void*> addrs;
  for (const Record* r : picked) {
    for (int i = 0; i < r->frameCount; ++i) addrs.insert(r->frames[i]);
    for (int i = 0; i < r->freeFrameCount; ++i) addrs.insert(r->freeFrames[i]);
  }
  symbolize(addrs);
  std::map<std::string, Group> groups;
  size_t internalBlocks = 0, internalBytes = 0, permanentInternal = 0, permanentInternalBytes = 0;
  for (const Record* r : picked) {
    std::string context;
    const std::vector<Loc> locs = expand(r->frames, r->frameCount);
    const std::string chain = chainOf(locs, 4, &context);
    Group& g = groups[chain];
    g.chain = chain;
    if (g.context.empty()) g.context = context;
    ++g.blocks;
    g.bytes += r->size;
    g.minSize = std::min(g.minSize, r->size);
    g.maxSize = std::max(g.maxSize, r->size);
    g.threads.insert(threadName(r->thread));
    const bool internal = r->internal && !explicitPsram(locs);
    if (internal) {
      ++g.internalBlocks;
      g.internalBytes += r->size;
      ++internalBlocks;
      internalBytes += r->size;
    }
    std::string fate;
    if (r->freeSeq == 0) {
      fate = "STILL ALIVE at end of recording";
      if (internal) {
        ++permanentInternal;
        permanentInternalBytes += r->size;
      }
    } else {
      fate = std::string("freed after mark '") + markBefore(r->freeSeq) + "' by " + threadName(r->freeThread) + " at " +
             chainOf(expand(r->freeFrames, r->freeFrameCount), 2);
    }
    g.fates[fate]++;
  }
  std::fprintf(f,
               "\n== %s\n   allocated between '%s' and '%s', still alive at '%s': %zu blocks; internal: "
               "%zu blocks / %zu B; of those still alive at the end: %zu blocks / %zu B\n",
               title, fromMark, toMark, toMark, picked.size(), internalBlocks, internalBytes, permanentInternal,
               permanentInternalBytes);
  printGroups(f, groups);
  if (overflowed) std::fprintf(f, "   (record table overflowed: results incomplete)\n");
  std::fflush(f);
  enabled.store(was);
}

void reportWindowTraffic(void* out, const char* title, const char* fromMark, const char* toMark) {
  const bool was = enabled.exchange(false);
  FILE* f = static_cast<FILE*>(out);
  uint64_t from = 0, to = 0;
  if (!findMark(fromMark, from) || !findMark(toMark, to)) {
    enabled.store(was);
    return;
  }
  size_t allocs[16] = {}, bytes[16] = {}, survived[16] = {}, peak = 0, live = 0;
  for (size_t i = 0; i < recordCount; ++i) {
    const Record& r = records[i];
    if (r.allocSeq <= from || r.allocSeq >= to) continue;
    const uint8_t t = r.thread < 16 ? r.thread : 15;
    ++allocs[t];
    bytes[t] += r.size;
    if (r.freeSeq == 0 || r.freeSeq > to) ++survived[t];
  }
  (void)peak;
  (void)live;
  std::fprintf(f, "-- %s:", title);
  for (uint8_t t = 0; t < 16; ++t) {
    if (allocs[t] == 0) continue;
    std::fprintf(f, " [%s: %zu allocations, %zu B, %zu outlive %s]", threadName(t), allocs[t], bytes[t], survived[t],
                 toMark);
  }
  std::fprintf(f, "\n");
  enabled.store(was);
}

void reportAlive(void* out, const char* title, const char* fromMark) {
  const bool was = enabled.exchange(false);
  FILE* f = static_cast<FILE*>(out);
  uint64_t from = 0;
  if (!findMark(fromMark, from)) {
    std::fprintf(f, "\n== %s: mark %s not found\n", title, fromMark);
    enabled.store(was);
    return;
  }
  std::vector<const Record*> picked;
  for (size_t i = 0; i < recordCount; ++i) {
    const Record& r = records[i];
    if (r.allocSeq > from && r.freeSeq == 0) picked.push_back(&r);
  }
  std::set<void*> addrs;
  for (const Record* r : picked)
    for (int i = 0; i < r->frameCount; ++i) addrs.insert(r->frames[i]);
  symbolize(addrs);
  std::map<std::string, Group> groups;
  size_t internalBlocks = 0, internalBytes = 0;
  for (const Record* r : picked) {
    std::string context;
    const std::vector<Loc> locs = expand(r->frames, r->frameCount);
    const std::string chain = chainOf(locs, 4, &context);
    Group& g = groups[chain];
    g.chain = chain;
    if (g.context.empty()) g.context = context;
    ++g.blocks;
    g.bytes += r->size;
    g.minSize = std::min(g.minSize, r->size);
    g.maxSize = std::max(g.maxSize, r->size);
    g.threads.insert(threadName(r->thread));
    if (r->internal && !explicitPsram(locs)) {
      ++g.internalBlocks;
      g.internalBytes += r->size;
      ++internalBlocks;
      internalBytes += r->size;
    }
    g.fates[std::string("allocated after mark '") + markBefore(r->allocSeq) + "'"]++;
  }
  std::fprintf(f, "\n== %s\n   allocated after '%s' and alive now: %zu blocks; internal: %zu blocks / %zu B\n", title,
               fromMark, picked.size(), internalBlocks, internalBytes);
  printGroups(f, groups);
  std::fflush(f);
  enabled.store(was);
}

size_t reportSurvivors(void* out, const char* title, const char* fromMark, const char* toMark, const bool aliveNow,
                       const char* const* allowed, const size_t allowedCount) {
  const bool was = enabled.exchange(false);
  FILE* f = static_cast<FILE*>(out);
  uint64_t from = 0, to = 0;
  if (!findMark(fromMark, from) || !findMark(toMark, to)) {
    std::fprintf(f, "\n== %s: marks %s/%s not found\n", title, fromMark, toMark);
    enabled.store(was);
    return SIZE_MAX;
  }
  std::vector<const Record*> candidates;
  for (size_t i = 0; i < recordCount; ++i) {
    const Record& r = records[i];
    if (r.allocSeq <= from || r.allocSeq >= to || !r.internal) continue;
    if (aliveNow ? r.freeSeq != 0 : (r.freeSeq != 0 && r.freeSeq < to)) continue;
    candidates.push_back(&r);
  }
  std::set<void*> addrs;
  for (const Record* r : candidates)
    for (int i = 0; i < r->frameCount; ++i) addrs.insert(r->frames[i]);
  symbolize(addrs);
  std::map<std::string, Group> groups;
  size_t count = 0, bytes = 0, allowedBlocks = 0;
  for (const Record* r : candidates) {
    const std::vector<Loc> locs = expand(r->frames, r->frameCount);
    if (explicitPsram(locs)) continue;
    std::string context;
    const std::string chain = chainOf(locs, 4, &context);
    const std::string full = chainOf(locs, 12);
    bool isAllowed = false;
    for (size_t i = 0; i < allowedCount && !isAllowed; ++i) isAllowed = full.find(allowed[i]) != std::string::npos;
    if (isAllowed) {
      ++allowedBlocks;
      continue;
    }
    Group& g = groups[chain];
    g.chain = chain;
    if (g.context.empty()) g.context = context;
    ++g.blocks;
    g.bytes += r->size;
    g.internalBlocks = g.blocks;
    g.internalBytes = g.bytes;
    g.minSize = std::min(g.minSize, r->size);
    g.maxSize = std::max(g.maxSize, r->size);
    g.threads.insert(threadName(r->thread));
    g.fates[r->freeSeq == 0 ? std::string("still alive")
                            : std::string("freed after mark '") + markBefore(r->freeSeq) + "'"]++;
    ++count;
    bytes += r->size;
  }
  std::fprintf(f,
               "\n== %s\n   internal blocks allocated between '%s' and '%s', alive %s: %zu / %zu B (%zu documented)\n",
               title, fromMark, toMark, aliveNow ? "now" : "there", count, bytes, allowedBlocks);
  printGroups(f, groups);
  if (overflowed) std::fprintf(f, "   (record table overflowed: results incomplete)\n");
  std::fflush(f);
  enabled.store(was);
  return overflowed ? SIZE_MAX : count;
}

}  // namespace probe

// ---- the placement policy (stubs/esp_heap_caps.h) --------------------------------------------------------

void heap_caps_malloc_extmem_enable(const size_t limit) {
  if (!probe::ignorePolicySwitch.load()) probe::mallocInternalLimit.store(limit);
}

// ---- the interposed allocator --------------------------------------------------------------------------

extern "C" {

void* malloc(size_t size) {
  void* p = __libc_malloc(size);
  probe::onAlloc(p, size);
  return p;
}

void free(void* ptr) {
  if (!ptr) return;
  probe::onFree(ptr);
  __libc_free(ptr);
}

void* calloc(size_t count, size_t size) {
  void* p = __libc_calloc(count, size);
  probe::onAlloc(p, count * size);
  return p;
}

void* realloc(void* ptr, size_t size) {
  if (!ptr) return malloc(size);
  if (size == 0) {
    free(ptr);
    return nullptr;
  }
  probe::onFree(ptr);
  void* p = __libc_realloc(ptr, size);
  probe::onAlloc(p ? p : ptr, p ? size : 0);
  return p;
}

void* memalign(size_t alignment, size_t size) {
  void* p = __libc_memalign(alignment, size);
  probe::onAlloc(p, size);
  return p;
}

void* aligned_alloc(size_t alignment, size_t size) { return memalign(alignment, size); }

int posix_memalign(void** out, size_t alignment, size_t size) {
  void* p = memalign(alignment, size);
  if (!p) return 12;  // ENOMEM
  *out = p;
  return 0;
}

void* valloc(size_t size) { return memalign(static_cast<size_t>(sysconf(_SC_PAGESIZE)), size); }

}  // extern "C"
