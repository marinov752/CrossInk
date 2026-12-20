#pragma once

// CrossInk fork (X4 Pro): PSRAM-aware admission of PNG/GIF images.
//
// Upstream admits a non-JPEG image only with a 48 KB block of internal heap (and its decoder with a block of
// the decoder size). After a BookFusion Wi-Fi session the largest internal block stays at ~31 KB until
// reboot, so every PNG/GIF was left out of the chapters laid out from then on, although those bytes never
// come from internal heap on this device:
//   - the block is the decoder object (PNGdec ~42 KB, AnimatedGIF), allocated with new, and the inflate
//     window used to read the image header from the EPUB;
//   - the X4 Pro SDK (esp32s3 dio_opi) has CONFIG_SPIRAM_USE_MALLOC with a 4 KB limit: malloc()/new of a
//     larger block takes PSRAM first (during a BookFusion radio session the limit is 0, PSRAM first for
//     every size). The device build checks that configuration below;
//   - InflateStream::init() places its 32 KB window in PSRAM explicitly.
// So when PSRAM admits the block with upstream's PSRAM reserve left, only the small internal remainder is
// asked of the internal heap: the rule upstream already applies to JPEG (MemoryBudget::jpegDecoderPoolForHeap).
// Without PSRAM (simulator, host tests) every function here says no and upstream's check decides.

#include <Memory.h>
#include <PoolBudget.h>

#include <cstddef>
#include <cstdint>

#include "BookFusionLayoutConfig.h"

#if CROSSINK_BOOKFUSION

#if defined(ARDUINO_ARCH_ESP32) && !defined(SIMULATOR) && !defined(CROSSINK_MEMORY_TEST)
#include <sdkconfig.h>
#endif

namespace BookFusionImageBudget {

// malloc()/new of more than this goes to PSRAM first on the X4 Pro.
constexpr size_t kPsramFirstMallocBytes = 4096;
#if defined(ARDUINO_ARCH_ESP32) && !defined(SIMULATOR) && !defined(CROSSINK_MEMORY_TEST)
#if !defined(CONFIG_SPIRAM_USE_MALLOC) || !CONFIG_SPIRAM_USE_MALLOC
#error "BookFusionImageBudget needs malloc() to use PSRAM (CONFIG_SPIRAM_USE_MALLOC)"
#endif
static_assert(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL <= kPsramFirstMallocBytes,
              "image decoders must be over the SDK limit below which malloc() stays internal");
#endif

// Internal heap left for row buffers, callbacks and the SD card while a decoder runs from PSRAM
// (MemoryBudget::IMAGE_DECODER_HEADROOM; the memory_policy test keeps the two equal).
constexpr size_t kDecoderInternalHeadroom = 16U * 1024U;
// The block upstream asks for at layout time (MemoryBudget::EPUB_INLINE_IMAGE_MIN_MAX_ALLOC) and what is left
// of its free-heap floor without that block (EPUB_INLINE_IMAGE_MIN_FREE - EPUB_INLINE_IMAGE_MIN_MAX_ALLOC).
constexpr size_t kInlineImageBlock = 48U * 1024U;
constexpr size_t kInlineImageInternalFree = 24U * 1024U;

// A decoder object of `bytes`, allocated with new/malloc: it lands in PSRAM.
inline bool decoderFitsPsram(const size_t bytes, const ByteHeapSnapshot& internal, const ByteHeapSnapshot& psram) {
  return bytes > kPsramFirstMallocBytes && psram.total != 0 &&
         MemoryBudget::admits(internal, {0, 0, kDecoderInternalHeadroom}) &&
         MemoryBudget::admits(psram, {bytes, bytes, MemoryBudget::EPUB_PSRAM_RESERVE});
}

inline bool decoderFitsPsram(const size_t bytes) {
  return decoderFitsPsram(bytes, byteHeapSnapshot(MemoryPool::Internal), byteHeapSnapshot(MemoryPool::Psram));
}

// Layout-time admission of an inline image (stricter than upstream's own PSRAM rule for JPEG, so it holds for
// every format).
inline bool inlineImageFitsPsram(const ByteHeapSnapshot& internal, const ByteHeapSnapshot& psram) {
  return psram.total != 0 && MemoryBudget::admits(internal, {0, 0, kInlineImageInternalFree}) &&
         MemoryBudget::admits(psram, {kInlineImageBlock, kInlineImageBlock, MemoryBudget::EPUB_PSRAM_RESERVE});
}

inline bool inlineImageFitsPsram() {
  return inlineImageFitsPsram(byteHeapSnapshot(MemoryPool::Internal), byteHeapSnapshot(MemoryPool::Psram));
}

}  // namespace BookFusionImageBudget

#endif  // CROSSINK_BOOKFUSION
