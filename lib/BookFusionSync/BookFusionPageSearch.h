#pragma once

// Finds the page of a chapter that shows a BookFusion source offset (DESIGN.md
// §5.4 "Jump"). Pure and header-only so native tests cover it; the reader
// supplies each page's first known word source offset (TextBlock::SourceRange).
//
// The page showing `sourceOffset` is the last page whose first known word
// source offset is <= sourceOffset. The search starts at `center` (the page
// of the decoded layout offset), scans the pages within ±kSearchRadius, then
// binary-searches before or after that window. Pages without a known word
// (image-only pages, empty pages) take the next known page's value. When no
// page from the window on has a known offset, the answer is `center`: the
// layout estimate, never a page past it.

#include <algorithm>
#include <cstdint>

namespace bookfusion {
namespace pagesearch {

inline constexpr uint32_t kUnknownSource = UINT32_MAX;
inline constexpr int kSearchRadius = 8;

struct Result {
  int page = -1;       // the page, or -1 with retry or when the chapter has no pages
  bool retry = false;  // the answer may lie in pages that are not laid out yet
};

// `firstSource(int page) -> uint32_t`: smallest known word source offset on
// that page, or kUnknownSource. `complete` is false while the chapter is still
// being laid out (more pages may follow `pageCount`).
template <typename FirstSource>
Result findPage(const int pageCount, const bool complete, int center, const uint32_t sourceOffset,
                const FirstSource& firstSource) {
  Result result;
  if (pageCount <= 0) {
    result.retry = !complete;
    return result;
  }
  center = std::clamp(center, 0, pageCount - 1);
  const int windowStart = std::max(0, center - kSearchRadius);
  const int windowEnd = std::min(pageCount - 1, center + kSearchRadius);
  int lastAtOrBefore = -1;
  int firstAfter = -1;
  for (int page = windowStart; page <= windowEnd; ++page) {
    const uint32_t first = firstSource(page);
    if (first == kUnknownSource) continue;
    if (first <= sourceOffset) {
      lastAtOrBefore = page;
    } else {
      firstAfter = page;
      break;
    }
  }
  if (lastAtOrBefore >= 0 && firstAfter >= 0) {
    result.page = lastAtOrBefore;
    return result;
  }

  // Last page in [low, high] whose known first offset is <= sourceOffset
  // (pages without one take the next known page's value), or -1.
  const auto search = [&firstSource, sourceOffset](int low, int high) {
    int best = -1;
    while (low <= high) {
      const int mid = low + (high - low) / 2;
      int probe = mid;
      uint32_t first = kUnknownSource;
      while (probe <= high && (first = firstSource(probe)) == kUnknownSource) ++probe;
      if (probe > high) {
        high = mid - 1;
      } else if (first <= sourceOffset) {
        best = probe;
        low = probe + 1;
      } else {
        high = mid - 1;
      }
    }
    return best;
  };

  if (firstAfter >= 0) {
    // Everything known in the window is after the target: it lies before.
    const int found = windowStart > 0 ? search(0, windowStart - 1) : -1;
    result.page = found >= 0 ? found : std::max(0, firstAfter - 1);
    return result;
  }
  // Nothing after the target in the window: it lies at its end or later.
  const int found = windowEnd < pageCount - 1 ? search(windowEnd + 1, pageCount - 1) : -1;
  int page = found;
  if (page < 0) page = lastAtOrBefore >= 0 ? lastAtOrBefore : center;
  if (page == pageCount - 1 && !complete) {
    result.retry = true;
    return result;
  }
  result.page = page;
  return result;
}

}  // namespace pagesearch
}  // namespace bookfusion
