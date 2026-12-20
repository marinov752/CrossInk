#pragma once

// Paths and the SD-backed byte source shared by the main-task and worker halves of highlight sync.

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <BfhlList.h>
#include <HalStorage.h>

#include <cinttypes>
#include <cstdio>
#include <string>

#include "BookFusionHighlights.h"

namespace bookfusion {
namespace hlsync {
namespace io {

inline std::string statePath(const uint64_t bookId, const char* extension) {
  char path[64];
  snprintf(path, sizeof(path), "%s/b%" PRIu64 ".%s", kDir, bookId, extension);
  return path;
}

inline std::string pendingPath() { return std::string(kDir) + "/pending.bin"; }
inline std::string busyPath() { return std::string(kDir) + "/busy.bin"; }

class FileSource final : public hl::ByteSource {
 public:
  bool open(const std::string& path) {
    close();
    return Storage.openFileForRead("BFHL", path, file_);
  }
  void close() {
    if (file_) file_.close();
  }
  size_t read(uint8_t* buffer, const size_t size) override {
    const int got = file_ ? file_.read(buffer, size) : 0;
    return got > 0 ? static_cast<size_t>(got) : 0;
  }
  bool seek(const uint32_t offset) override { return file_ && file_.seek(offset); }
  size_t size() { return file_ ? file_.fileSize() : 0; }

 private:
  HalFile file_;
};

}  // namespace io
}  // namespace hlsync
}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
