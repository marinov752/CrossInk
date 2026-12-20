#pragma once

// The sync.log decision of one book's highlight delivery: counts only, never text.
//   hl:push c<created> a<adopted> p<patched> d<deleted> s<skipped> x<rejected> f<failed> w<waiting>[ partial | list_too_large]

#include <cstddef>
#include <cstdio>

#include "BfhlPush.h"

namespace bookfusion {
namespace hl {

// Longest line: "hl:push" + 8 x " c65535" + " list_too_large" = 78 characters plus the terminator. (A 64-byte
// buffer cut the line short once the counts grew.)
inline constexpr size_t kPushDecisionSize = 80;

// Writes the line into `out` (always terminated). Returns the length the full line needs, as snprintf does:
// a value >= `size` means it was cut. `tooLarge` (a list over the device's limits) is named instead of "partial".
inline int formatPushDecision(char* out, const size_t size, const PushCounts& counts, const bool partial,
                              const bool tooLarge = false) {
  return snprintf(out, size, "hl:push c%u a%u p%u d%u s%u x%u f%u w%u%s", counts.created, counts.adopted,
                  counts.patched, counts.deleted, counts.skipped, counts.rejected, counts.failed, counts.pending,
                  tooLarge ? " list_too_large" : (partial ? " partial" : ""));
}

}  // namespace hl
}  // namespace bookfusion
