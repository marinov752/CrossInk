#pragma once

// Epub for the probe: the in-memory book of test/bookfusion_position/stubs/Epub.h (what EpubChapterSource
// reads) plus the identity and TOC accessors the sync code uses. getTocItem() returns its entry by value
// with heap strings, as the firmware (which reads it from the book cache) does.

#include <Print.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace BookMetadataCache {
struct TocEntry {
  std::string title;
  std::string href;
  std::string anchor;
  uint8_t level = 0;
  int16_t spineIndex = -1;
};
}  // namespace BookMetadataCache

class Epub {
 public:
  struct SpineEntry {
    std::string href;
  };

  std::map<std::string, std::string> files;
  std::vector<std::string> spine;  // CrossInk spine hrefs (zip-root paths)
  std::vector<std::string> tocTitles;
  std::string path = "/Books/Probe Fixture Book.epub";
  std::string cachePath = "/.crosspoint/epub_1234567890";
  std::string title = "Probe Fixture Book";
  bool sourceSpineMap = false;
  bool sourceSpineMapRequired = false;
  mutable size_t bytesStreamed = 0;
  mutable size_t streamCalls = 0;

  const std::string& getPath() const { return path; }
  const std::string& getCachePath() const { return cachePath; }
  const std::string& getTitle() const { return title; }

  bool getItemSize(const std::string& href, size_t* size) const {
    const auto it = files.find(href);
    if (it == files.end()) return false;
    *size = it->second.size();
    return true;
  }
  bool readItemContentsToStream(const std::string& href, Print& out, size_t chunkSize,
                                bool allowEarlyStop = false) const {
    ++streamCalls;
    const auto it = files.find(href);
    if (it == files.end() || chunkSize == 0) return false;
    const std::string& data = it->second;
    for (size_t offset = 0; offset < data.size(); offset += chunkSize) {
      const size_t n = std::min(chunkSize, data.size() - offset);
      const size_t written = out.write(reinterpret_cast<const uint8_t*>(data.data() + offset), n);
      bytesStreamed += n;
      if (written != n) return allowEarlyStop;
    }
    return true;
  }
  SpineEntry getSpineItem(int index) const {
    if (index < 0 || index >= getSpineItemsCount()) return {};
    return {spine[static_cast<size_t>(index)]};
  }
  int getSpineItemsCount() const { return static_cast<int>(spine.size()); }
  bool hasSourceSpineMap() const { return sourceSpineMap; }
  bool requiresSourceSpineMap() const { return sourceSpineMapRequired && !sourceSpineMap; }

  int getTocIndexForSpineIndex(const int spineIndex) const {
    return spineIndex >= 0 && spineIndex < static_cast<int>(tocTitles.size()) ? spineIndex : -1;
  }
  BookMetadataCache::TocEntry getTocItem(const int tocIndex) const {
    BookMetadataCache::TocEntry entry;
    if (tocIndex < 0 || tocIndex >= static_cast<int>(tocTitles.size())) return entry;
    entry.title = tocTitles[static_cast<size_t>(tocIndex)];
    entry.href = spine[static_cast<size_t>(tocIndex)];
    entry.spineIndex = static_cast<int16_t>(tocIndex);
    return entry;
  }
};
