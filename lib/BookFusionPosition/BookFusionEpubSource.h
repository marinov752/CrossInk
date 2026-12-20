#pragma once

#include <cstddef>

#include "BookFusionSource.h"

class Epub;

namespace bookfusion {

// ChapterSource over a loaded Epub. Reads through Epub's public API only:
// META-INF/container.xml via ContainerParser (as Epub::findContentOpfFile does), then the OPF and the spine
// items with readItemContentsToStream(..., allowEarlyStop = true), so a converter that has what it needs
// stops decompression early.
class EpubChapterSource final : public ChapterSource {
 public:
  explicit EpubChapterSource(const Epub& epub, size_t chunkSize = 1024) : epub_(epub), chunkSize_(chunkSize) {}

  int spineItemCount() const override;
  bool streamPackage(Print& sink) override;
  bool streamSpineItem(int spineIndex, Print& sink) override;
  bool isSplitBook() const override;

 private:
  const Epub& epub_;
  size_t chunkSize_;
};

}  // namespace bookfusion
