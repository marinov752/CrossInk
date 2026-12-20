// CrossInk fork: PSRAM-aware admission of PNG/GIF images on the X4 Pro (lib/Epub/Epub/BookFusionImageBudget.h).
// Built with FREEINK_DEVICE_X4PRO=1, so the header compiles its fork branch.
#include <InflateStream.h>
#include <MemoryBudget.h>
#include <gtest/gtest.h>

#include "lib/Epub/Epub/BookFusionImageBudget.h"

static_assert(CROSSINK_BOOKFUSION, "this test needs the X4 Pro branch of the image budget");
// The header cannot include MemoryBudget.h (the parser's host tests replace it): keep its copies in step.
static_assert(BookFusionImageBudget::kDecoderInternalHeadroom == MemoryBudget::IMAGE_DECODER_HEADROOM);
static_assert(BookFusionImageBudget::kInlineImageBlock == MemoryBudget::EPUB_INLINE_IMAGE_MIN_MAX_ALLOC);
static_assert(BookFusionImageBudget::kInlineImageInternalFree ==
              MemoryBudget::EPUB_INLINE_IMAGE_MIN_FREE - MemoryBudget::EPUB_INLINE_IMAGE_MIN_MAX_ALLOC);
// The block asked of PSRAM at layout time covers the inflate window with its state, and the PNG decoder.
static_assert(BookFusionImageBudget::kInlineImageBlock >= InflateStream::STREAMING_WINDOW_SIZE + 12U * 1024U);
static_assert(BookFusionImageBudget::kInlineImageBlock >= 44U * 1024U, "PNG_DECODER_APPROX_SIZE");

namespace {
using BookFusionImageBudget::decoderFitsPsram;
using BookFusionImageBudget::inlineImageFitsPsram;
constexpr size_t kPng = 44U * 1024U;
constexpr size_t kReserve = MemoryBudget::EPUB_PSRAM_RESERVE;
constexpr size_t kBlock = BookFusionImageBudget::kInlineImageBlock;

// The device after a BookFusion Wi-Fi session: ~124 KB free, largest internal block 31732 (sync.log).
void splitHeapAfterWifi() {
  fakeheap::reset(true);
  fakeheap::internal.free = 124172;
  fakeheap::internal.largest = 31732;
}
}  // namespace

// Upstream's check alone refuses every PNG/GIF with that heap: the bug.
TEST(BookFusionImageBudgetTest, UpstreamRefusesPngOnTheSplitHeap) {
  splitHeapAfterWifi();
  EXPECT_FALSE(MemoryBudget::hasHeapForEpubInlineImage("TST", "figure.png"));
  EXPECT_FALSE(MemoryBudget::hasHeapForEpubInlineImage("TST", "figure.gif"));
  EXPECT_FALSE(MemoryBudget::hasHeapForImageDecoder("TST", "PNG", kPng));
  // JPEG already has upstream's PSRAM rule.
  EXPECT_TRUE(MemoryBudget::hasHeapForEpubInlineImage("TST", "photo.jpg"));
  fakeheap::reset(true);
}

TEST(BookFusionImageBudgetTest, SplitHeapAfterWifiAdmitsPngWithPsram) {
  splitHeapAfterWifi();
  EXPECT_TRUE(inlineImageFitsPsram());
  EXPECT_TRUE(decoderFitsPsram(kPng));
  fakeheap::reset(true);
}

TEST(BookFusionImageBudgetTest, LayoutAdmissionNeedsTheInternalRemainderAndPsramRoom) {
  const ByteHeapSnapshot psram{8U << 20, kReserve + kBlock, kBlock};
  const size_t internalFree = BookFusionImageBudget::kInlineImageInternalFree;
  EXPECT_TRUE(inlineImageFitsPsram({1U << 20, internalFree, 4096}, psram));
  EXPECT_FALSE(inlineImageFitsPsram({1U << 20, internalFree - 1, internalFree - 1}, psram));
  // PSRAM at its reserve, or without a block of that size: no.
  EXPECT_FALSE(inlineImageFitsPsram({1U << 20, internalFree, 4096}, {8U << 20, kReserve + kBlock - 1, kBlock}));
  EXPECT_FALSE(inlineImageFitsPsram({1U << 20, internalFree, 4096}, {8U << 20, kReserve + kBlock, kBlock - 1}));
  // No PSRAM (other devices, the simulator): never, upstream decides.
  EXPECT_FALSE(inlineImageFitsPsram({1U << 20, 1U << 20, 1U << 20}, {0, 0, 0}));
}

TEST(BookFusionImageBudgetTest, DecoderAdmissionFollowsUpstreamsJpegRule) {
  const ByteHeapSnapshot internal{1U << 20, MemoryBudget::IMAGE_DECODER_HEADROOM, 2048};
  const ByteHeapSnapshot psram{8U << 20, kReserve + kPng, kPng};
  EXPECT_TRUE(decoderFitsPsram(kPng, internal, psram));
  // The same heaps admit upstream's JPEG decoder from PSRAM.
  EXPECT_EQ(MemoryBudget::jpegDecoderPoolForHeap(MemoryBudget::JPEG_DECODER_APPROX_BYTES, internal, psram),
            MemoryPool::Psram);
  EXPECT_FALSE(decoderFitsPsram(kPng, {1U << 20, MemoryBudget::IMAGE_DECODER_HEADROOM - 1, 2048}, psram));
  EXPECT_FALSE(decoderFitsPsram(kPng, internal, {8U << 20, kReserve + kPng - 1, kPng}));
  EXPECT_FALSE(decoderFitsPsram(kPng, internal, {8U << 20, kReserve + kPng, kPng - 1}));
  EXPECT_FALSE(decoderFitsPsram(kPng, internal, {0, 0, 0}));
  // A block malloc() keeps in internal RAM is not PSRAM's to admit.
  EXPECT_FALSE(decoderFitsPsram(BookFusionImageBudget::kPsramFirstMallocBytes, internal, psram));
  EXPECT_TRUE(decoderFitsPsram(BookFusionImageBudget::kPsramFirstMallocBytes + 1, internal, psram));
}

// What the layout admits, the page can draw: the layout rule is at least as strict as the decoder's.
TEST(BookFusionImageBudgetTest, AnAdmittedImageCanBeDecoded) {
  const ByteHeapSnapshot internal{1U << 20, BookFusionImageBudget::kInlineImageInternalFree, 2048};
  const ByteHeapSnapshot psram{8U << 20, kReserve + kBlock, kBlock};
  ASSERT_TRUE(inlineImageFitsPsram(internal, psram));
  EXPECT_TRUE(decoderFitsPsram(kPng, internal, psram));
}

TEST(BookFusionImageBudgetTest, NoPsramKeepsUpstreamsDecision) {
  fakeheap::reset(false);
  fakeheap::internal.free = 124172;
  fakeheap::internal.largest = 31732;
  EXPECT_FALSE(inlineImageFitsPsram());
  EXPECT_FALSE(decoderFitsPsram(kPng));
  fakeheap::reset(true);
}
