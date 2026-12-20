#pragma once

// BookFusion sync diagnostics (DESIGN.md §5.3): one line per network decision
// in /.crosspoint/bookfusion/sync.log, rotated to sync.log.1 at ~8 KiB.
// Fields: trusted epoch, job, book id, HTTP status, decision, internal heap
// free/largest block and PSRAM free at the job start, and the minimum seen.
// Never a token, header, device code, title or other personal field.
// Main task only (SD).

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <cstdint>

#include "BookFusionNet.h"

namespace bookfusion {
namespace synclog {

inline constexpr char kLogPath[] = "/.crosspoint/bookfusion/sync.log";
inline constexpr char kRotatedPath[] = "/.crosspoint/bookfusion/sync.log.1";
inline constexpr uint32_t kMaxLogBytes = 8 * 1024;

void append(const char* job, uint64_t bookId, int httpStatus, const char* decision, const net::HeapSample& start,
            const net::HeapSample& minimum);

// One line per radio session once it is off: "radio#<n> blk=<before>><after>><settled>
// free=<before>><after>><settled> low=<free>/<block>", the largest internal block
// and the internal free heap just before the radio came up, right after it went
// off, and once the job's own memory was freed (`settled`, main task); `low` is
// the lowest internal free heap and largest block while the radio was on (the
// margin to the TLS floor, BookFusionNet.h).
void appendSession(const char* job, uint64_t bookId, const net::RadioSession& session, const net::HeapSample& settled);

}  // namespace synclog
}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
