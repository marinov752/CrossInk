#include "BookFusionEpubSource.h"

#include <Epub.h>
#include <Epub/parsers/ContainerParser.h>
#include <Logging.h>
#include <Memory.h>

namespace bookfusion {

namespace {
constexpr char kContainerPath[] = "META-INF/container.xml";
}

int EpubChapterSource::spineItemCount() const { return epub_.getSpineItemsCount(); }

bool EpubChapterSource::isSplitBook() const { return epub_.hasSourceSpineMap() || epub_.requiresSourceSpineMap(); }

bool EpubChapterSource::streamPackage(Print& sink) {
  size_t containerSize = 0;
  if (!epub_.getItemSize(kContainerPath, &containerSize)) {
    LOG_ERR("BFP", "No META-INF/container.xml");
    return false;
  }
  // ContainerParser keeps its expat parser on the heap; the object itself is small but holds a std::string.
  auto container = makeUniqueNoThrow<ContainerParser>(containerSize);
  if (!container || !container->setup()) {
    LOG_ERR("BFP", "No memory for the container parser");
    return false;
  }
  if (!epub_.readItemContentsToStream(kContainerPath, *container, 512) || container->fullPath.empty()) {
    LOG_ERR("BFP", "container.xml has no rootfile");
    return false;
  }
  return epub_.readItemContentsToStream(container->fullPath, sink, chunkSize_, true);
}

bool EpubChapterSource::streamSpineItem(const int spineIndex, Print& sink) {
  if (spineIndex < 0 || spineIndex >= epub_.getSpineItemsCount()) return false;
  const auto entry = epub_.getSpineItem(spineIndex);
  if (entry.href.empty()) {
    LOG_ERR("BFP", "Spine item %d has no href", spineIndex);
    return false;
  }
  return epub_.readItemContentsToStream(entry.href, sink, chunkSize_, true);
}

}  // namespace bookfusion
