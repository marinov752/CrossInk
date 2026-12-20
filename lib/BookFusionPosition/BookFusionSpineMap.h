#pragma once

#include <Print.h>
#include <expat.h>

#include <cstddef>
#include <cstdint>
#include <memory>

#include "BookFusionSource.h"
#include "BookFusionStatus.h"

namespace bookfusion {

// One <itemref> of the package spine (ALL itemrefs, linear="no" included).
struct SpineCfiItem {
  uint32_t itemStep = 0;       // CFI step: 2 * ordinal among the <spine> element children
  uint32_t idrefHash = 0;      // FNV-1a 32 of the idref attribute
  uint32_t idHash = 0;         // FNV-1a 32 of the itemref's own id attribute (fnv1a32Empty() when absent)
  int16_t crossInkSpine = -1;  // CrossInk spine index; -1 when ContentOpfParser dropped it (idref not in manifest)
};

// The package-level half of a CFI: which <spine> step and which itemref steps this book has, and how
// itemref ordinals (BookFusion's chapter_index) map to CrossInk spine indices. CrossInk drops itemrefs
// whose idref is not in the manifest (ContentOpfParser.cpp:584-595), so the two can differ.
// One OPF pass builds it; serialize() gives a small blob to cache (about 14 bytes per itemref).
class SpineCfiMap {
 public:
  static constexpr uint16_t kMaxItemrefs = 8192;
  static constexpr uint8_t kFormatVersion = 1;

  SpineCfiMap() = default;
  SpineCfiMap(const SpineCfiMap&) = delete;
  SpineCfiMap& operator=(const SpineCfiMap&) = delete;
  SpineCfiMap(SpineCfiMap&&) = default;
  SpineCfiMap& operator=(SpineCfiMap&&) = default;

  // Streams the OPF from `source` and builds the map. ParseError when the OPF has no <package>/<spine>.
  Status build(ChapterSource& source);

  bool valid() const { return valid_; }
  void clear();

  uint32_t packageStep() const { return packageStep_; }  // 2 * ordinal of <spine> under <package> (6 normally)
  uint32_t spineIdHash() const { return spineIdHash_; }  // fnv1a32Empty() when <spine> has no id
  uint16_t itemrefCount() const { return itemrefCount_; }
  // Spine entries CrossInk creates from this OPF (all spines, nested itemrefs included). Must equal
  // Epub::getSpineItemsCount(), otherwise the cached map is stale for this book.
  uint16_t crossInkSpineCount() const { return crossInkSpineCount_; }
  const SpineCfiItem& item(uint16_t ordinal) const { return items_[ordinal]; }

  // Itemref ordinal (BookFusion chapter_index) for a CrossInk spine index, or -1.
  int itemrefForSpine(int crossInkSpineIndex) const;
  // Itemref ordinal whose CFI step is `itemStep`, or -1.
  int itemrefForStep(uint32_t itemStep) const;

  // Edition fingerprint: FNV-1a 32 over the package step, the itemref count and every idref in order.
  uint32_t editionHash() const { return editionHash_; }
  // (itemrefCount << 32) | editionHash: one value to store per linked book and compare later.
  uint64_t editionFingerprint() const { return (static_cast<uint64_t>(itemrefCount_) << 32) | editionHash_; }

  // Little-endian blob: "BFSM", version, flags, steps, counts, hashes, items, FNV-1a 32 checksum.
  size_t serializedSize() const;
  // Returns the bytes written, or 0 when invalid or `cap` is too small.
  size_t serialize(uint8_t* out, size_t cap) const;
  // ParseError on a bad magic/version/checksum/length; NoMemory on allocation failure.
  Status deserialize(const uint8_t* data, size_t len);

 private:
  friend class SpineCfiMapBuilder;
  std::unique_ptr<SpineCfiItem[]> items_;
  uint32_t packageStep_ = 0;
  uint32_t spineIdHash_ = 0;
  uint32_t editionHash_ = 0;
  uint16_t itemrefCount_ = 0;
  uint16_t crossInkSpineCount_ = 0;
  bool valid_ = false;
};

// Streaming OPF parser behind SpineCfiMap::build(). Public so it can also be fed directly (tests, tools).
// Uses a namespace-aware expat parser ('|' separator) exactly like ContentOpfParser, so "is this the OPF
// <spine>/<itemref>/<item>" is decided the same way. Holds heap state; do not put it on a task stack.
class SpineCfiMapBuilder final : public Print {
 public:
  SpineCfiMapBuilder() = default;
  ~SpineCfiMapBuilder() override;
  SpineCfiMapBuilder(const SpineCfiMapBuilder&) = delete;
  SpineCfiMapBuilder& operator=(const SpineCfiMapBuilder&) = delete;

  bool begin();
  size_t write(uint8_t value) override;
  size_t write(const uint8_t* buffer, size_t size) override;
  // Finishes parsing and moves the result into `out`.
  Status finish(SpineCfiMap& out);

 private:
  enum class State : uint8_t { Start, Package, Metadata, Manifest, Spine, Guide };

  static void XMLCALL onStart(void* userData, const XML_Char* name, const XML_Char** atts);
  static void XMLCALL onEnd(void* userData, const XML_Char* name);
  bool lookupManifestId(uint64_t idHash);
  bool appendManifestId(uint64_t idHash);
  bool appendItem(const SpineCfiItem& item);
  void fail(Status status);

  XML_Parser parser_ = nullptr;
  Status status_ = Status::Ok;
  State state_ = State::Start;
  uint32_t depth_ = 0;  // 32-bit: cannot wrap on crafted deep nesting
  uint32_t packageChildren_ = 0;
  uint32_t spineChildren_ = 0;
  uint32_t spineDepth_ = 0;  // depth of the first OPF <spine>, 0 until seen
  bool spineDone_ = false;
  bool rootIsPackage_ = false;
  uint32_t packageStep_ = 0;
  uint32_t spineIdHash_ = 0;
  uint32_t editionHash_ = 0;
  uint16_t crossInkSpineCount_ = 0;

  std::unique_ptr<SpineCfiItem[]> items_;
  uint16_t itemCount_ = 0;
  uint16_t itemCapacity_ = 0;

  std::unique_ptr<uint64_t[]> manifestIds_;  // FNV-1a 64 of manifest item ids, in document order
  uint32_t manifestCount_ = 0;
  uint32_t manifestCapacity_ = 0;
  uint32_t manifestSorted_ = 0;  // prefix of manifestIds_ that is sorted
};

}  // namespace bookfusion
