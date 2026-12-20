#pragma once

#include <Print.h>

namespace bookfusion {

// Where the position code reads book bytes from. Keeps the converters testable without an Epub:
// tests feed memory buffers, the firmware uses EpubChapterSource (BookFusionEpubSource.h).
class ChapterSource {
 public:
  virtual ~ChapterSource() = default;

  // Number of CrossInk spine items (Epub::getSpineItemsCount()).
  virtual int spineItemCount() const = 0;

  // Streams the package document (OPF) into `sink`. Returns false when it cannot be read.
  virtual bool streamPackage(Print& sink) = 0;

  // Streams the XHTML of CrossInk spine item `spineIndex` into `sink`. A short write from `sink` means
  // "stop, I have what I need": the source must then stop and still return true. Returns false only when
  // the item cannot be read.
  virtual bool streamSpineItem(int spineIndex, Print& sink) = 0;

  // True for web-optimizer split books (a source spine map is present or required). Their itemref ordinals
  // and element steps differ from the original book, so positions are not converted (Status::Unsupported).
  virtual bool isSplitBook() const = 0;
};

}  // namespace bookfusion
