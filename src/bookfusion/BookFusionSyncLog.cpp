#include "BookFusionSyncLog.h"

#if CROSSINK_BOOKFUSION

#include <BookFusionBookState.h>
#include <HalStorage.h>
#include <Logging.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cinttypes>
#include <cstdio>

namespace bookfusion {
namespace synclog {
namespace {

// Appends one formatted line, rotating the log above kMaxLogBytes. Separate
// from append() so the file handles and the line buffer use different frames.
__attribute__((noinline)) void writeLine(const char* line, const size_t bytes) {
  if (!Storage.ensureDirectoryExists(kStateDir)) return;
  HalFile file = Storage.open(kLogPath, O_WRONLY | O_CREAT | O_APPEND);
  if (!file) {
    LOG_ERR("BFSYNC", "Cannot open the sync log");
    return;
  }
  if (file.size() + bytes > kMaxLogBytes) {
    file.close();
    if (Storage.exists(kRotatedPath)) Storage.remove(kRotatedPath);
    if (!Storage.rename(kLogPath, kRotatedPath)) Storage.remove(kLogPath);
    file = Storage.open(kLogPath, O_WRONLY | O_CREAT | O_APPEND);
    if (!file) {
      LOG_ERR("BFSYNC", "Cannot reopen the sync log");
      return;
    }
  }
  if (file.write(reinterpret_cast<const uint8_t*>(line), bytes) != bytes) LOG_ERR("BFSYNC", "Sync log write failed");
  file.close();
}

// Formats one log line ending in '\n'; returns its length (0 on failure).
// The vararg call gets its own frame, apart from the caller's line buffer.
__attribute__((noinline)) size_t formatLine(char* out, const size_t outSize, const char* job, const uint64_t bookId,
                                            const int httpStatus, const char* decision, const net::HeapSample& start,
                                            const net::HeapSample& minimum) {
  const int length = snprintf(
      out, outSize, "%" PRId64 " %s book=%" PRIu64 " http=%d %s heap=%u/%u psram=%u min=%u/%u psram_min=%u\n",
      static_cast<int64_t>(trustedtime::trustedNow()), job ? job : "?", bookId, httpStatus, decision ? decision : "-",
      static_cast<unsigned>(start.internalFree), static_cast<unsigned>(start.internalMaxAlloc),
      static_cast<unsigned>(start.psramFree), static_cast<unsigned>(minimum.internalFree),
      static_cast<unsigned>(minimum.internalMaxAlloc), static_cast<unsigned>(minimum.psramFree));
  if (length <= 0) return 0;
  const size_t bytes = std::min(static_cast<size_t>(length), outSize - 1);
  out[bytes - 1] = '\n';  // a truncated entry still ends its line
  return bytes;
}

}  // namespace

void append(const char* job, const uint64_t bookId, const int httpStatus, const char* decision,
            const net::HeapSample& start, const net::HeapSample& minimum) {
  char line[176];  // longest entry ~170 bytes; formatLine() keeps a truncated one on its line
  const size_t bytes = formatLine(line, sizeof(line), job, bookId, httpStatus, decision, start, minimum);
  if (bytes == 0) return;
  LOG_INF("BFSYNC", "%.*s", static_cast<int>(bytes - 1), line);
  writeLine(line, bytes);
}

namespace {

// Same frame split as formatLine().
__attribute__((noinline)) size_t formatSessionLine(char* out, const size_t outSize, const char* job,
                                                   const uint64_t bookId, const net::RadioSession& session,
                                                   const net::HeapSample& settled) {
  const int length =
      snprintf(out, outSize, "%" PRId64 " %s book=%" PRIu64 " radio#%u blk=%u>%u>%u free=%u>%u>%u low=%u/%u psram=%u\n",
               static_cast<int64_t>(trustedtime::trustedNow()), job ? job : "?", bookId,
               static_cast<unsigned>(session.id), static_cast<unsigned>(session.before.internalMaxAlloc),
               static_cast<unsigned>(session.after.internalMaxAlloc), static_cast<unsigned>(settled.internalMaxAlloc),
               static_cast<unsigned>(session.before.internalFree), static_cast<unsigned>(session.after.internalFree),
               static_cast<unsigned>(settled.internalFree), static_cast<unsigned>(session.lowest.internalFree),
               static_cast<unsigned>(session.lowest.internalMaxAlloc), static_cast<unsigned>(settled.psramFree));
  if (length <= 0) return 0;
  const size_t bytes = std::min(static_cast<size_t>(length), outSize - 1);
  out[bytes - 1] = '\n';
  return bytes;
}

}  // namespace

void appendSession(const char* job, const uint64_t bookId, const net::RadioSession& session,
                   const net::HeapSample& settled) {
  char line[176];  // longest entry ~150 bytes
  const size_t bytes = formatSessionLine(line, sizeof(line), job, bookId, session, settled);
  if (bytes == 0) return;
  LOG_INF("BFSYNC", "%.*s", static_cast<int>(bytes - 1), line);
  writeLine(line, bytes);
}

}  // namespace synclog
}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
