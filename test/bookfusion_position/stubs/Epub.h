#pragma once

// Test stand-in for lib/Epub/Epub.h: only the public API EpubChapterSource uses, backed by an in-memory
// map of zip-root paths to bytes. support/TestBook.h fills `spine` the way ContentOpfParser does.

#include <Print.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

class Epub {
 public:
  struct SpineEntry {
    std::string href;
  };

  std::map<std::string, std::string> files;
  std::vector<std::string> spine;  // CrossInk spine hrefs (zip-root paths)
  bool sourceSpineMap = false;
  bool sourceSpineMapRequired = false;
  mutable size_t bytesStreamed = 0;
  mutable size_t streamCalls = 0;

  bool getItemSize(const std::string& href, size_t* size) const {
    const auto it = files.find(href);
    if (it == files.end()) return false;
    *size = it->second.size();
    return true;
  }

  // Same contract as the real one: feeds `chunkSize` bytes at a time; a short write is a failure unless
  // allowEarlyStop, in which case reading stops and the call succeeds.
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
};
