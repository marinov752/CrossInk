#pragma once

#include <MemoryBudget.h>

#include "../../bookfusion/BookFusionConfig.h"

// One reclaim attempt per continuous pressure episode, not once per idle tick.
// A healthy observation on a later tick re-arms the guard; a successful reclaim
// itself must not re-arm it, since the next build may immediately consume it.
class BackgroundBuildMemoryGuard {
 public:
  static bool hasHeap(const MemoryBudget::HeapSnapshot heap) {
#if CROSSINK_BOOKFUSION
    return MemoryBudget::hasHeap(heap, MemoryBudget::EPUB_TEXT_LAYOUT_MIN_FREE, minLargestBlock());
#else
    return MemoryBudget::hasHeap(heap, MemoryBudget::EPUB_TEXT_LAYOUT_MIN_FREE,
                                 MemoryBudget::EPUB_TEXT_LAYOUT_MIN_MAX_ALLOC);
#endif
  }

#if CROSSINK_BOOKFUSION
  // CrossInk fork (X4 Pro): the largest internal block the background layout waits for. Upstream's 32 KB is
  // room for the chapter inflate's 32 KB window; with PSRAM that window is placed there (InflateStream::init),
  // and the rest of a layout tick allocates small internal blocks (anything over 4 KB goes to PSRAM). A Wi-Fi
  // session leaves the internal heap split at ~31 KB until reboot, and the 32 KB floor then paused the
  // background layout for the rest of the boot: every page past the laid-out ones was built on the page turn,
  // behind the Indexing popup, by the blocking path, which never asks for the block at all.
  static constexpr uint32_t kPsramLayoutMinMaxAlloc = 20U * 1024U;
  static constexpr size_t kInflateWindowBytes = 32U * 1024U;

  static uint32_t minLargestBlock() {
    if (psramHeapAvailable() && MemoryBudget::canAllocatePsram(kInflateWindowBytes)) return kPsramLayoutMinMaxAlloc;
    return MemoryBudget::EPUB_TEXT_LAYOUT_MIN_MAX_ALLOC;
  }
#endif

  bool shouldReclaim(const MemoryBudget::HeapSnapshot heap) {
    if (hasHeap(heap)) {
      reclaimAttempted = false;
      return false;
    }
    if (reclaimAttempted) return false;
    reclaimAttempted = true;
    return true;
  }

 private:
  bool reclaimAttempted = false;
};
