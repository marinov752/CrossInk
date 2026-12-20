#pragma once

#include <Arduino.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>

// In-memory SD card for the BookFusion account tests: the subset of HalStorage
// that PersistableStore/AtomicFile and BookFusionStore use, plus directories
// so the recursive state wipe can be observed.
class HalFile {
 public:
  explicit HalFile(String content = {}) : content(std::move(content)) {}
  explicit HalFile(std::string* output) : output(output) {}
  int available() const {
    const size_t remaining = content.size() - std::min(position, content.size());
    return static_cast<int>(std::min(remaining, static_cast<size_t>(std::numeric_limits<int>::max())));
  }
  int read(void* out, size_t length) {
    const size_t count = std::min(length, content.size() - position);
    memcpy(out, content.data() + position, count);
    position += count;
    return static_cast<int>(count);
  }
  size_t write(const uint8_t* bytes, size_t length) {
    if (output) output->append(reinterpret_cast<const char*>(bytes), length);
    return length;
  }
  size_t write(uint8_t byte) { return write(&byte, 1); }
  bool sync() { return true; }
  bool close() {
    content.clear();
    position = 0;
    output = nullptr;
    return true;
  }

 private:
  std::string* output = nullptr;
  String content;
  size_t position = 0;
};

using FsFile = HalFile;

class HalStorage {
 public:
  void reset() {
    files.clear();
    dirs.clear();
    failRemoveDir = false;
    failRemoveDirOf.clear();
  }

  bool mkdir(const char* path, bool = true) {
    std::string p(path);
    while (!p.empty()) {
      dirs.insert(p);
      const size_t slash = p.rfind('/');
      if (slash == std::string::npos || slash == 0) break;
      p.erase(slash);
    }
    return true;
  }
  bool exists(const char* path) const {
    if (files.count(path) || dirs.count(path)) return true;
    const std::string prefix = std::string(path) + "/";
    return std::any_of(files.begin(), files.end(),
                       [&](const auto& entry) { return entry.first.compare(0, prefix.size(), prefix) == 0; });
  }
  bool remove(const char* path) { return files.erase(path) > 0; }
  bool rename(const char* from, const char* to) {
    const auto source = files.find(from);
    if (source == files.end() || files.count(to)) return false;
    files[to] = source->second;
    files.erase(source);
    return true;
  }
  // Recursive, like HalStorage::removeDir on the device.
  bool removeDir(const char* path) {
    if (failRemoveDir || failRemoveDirOf == path || !exists(path) || files.count(path)) return false;
    const std::string prefix = std::string(path) + "/";
    for (auto it = files.begin(); it != files.end();) {
      it = it->first.compare(0, prefix.size(), prefix) == 0 ? files.erase(it) : std::next(it);
    }
    for (auto it = dirs.begin(); it != dirs.end();) {
      it = (*it == path || it->compare(0, prefix.size(), prefix) == 0) ? dirs.erase(it) : std::next(it);
    }
    return true;
  }

  bool readFileToString(const char*, const std::string& path, size_t cap, std::string& out) {
    out.clear();
    const auto file = files.find(path);
    if (file == files.end() || file->second.size() > cap) return false;
    out = file->second;
    return true;
  }
  bool openFileForWrite(const char*, const char* path, HalFile& file) {
    files[path].clear();
    file = HalFile(&files[path]);
    return true;
  }

  // Test helpers.
  void put(const std::string& path, std::string content) { files[path] = std::move(content); }
  std::string get(const std::string& path) const {
    const auto file = files.find(path);
    return file == files.end() ? std::string() : file->second;
  }
  bool hasFile(const std::string& path) const { return files.count(path) > 0; }
  bool failRemoveDir = false;
  std::string failRemoveDirOf;  // only this folder cannot be removed

 private:
  std::map<std::string, std::string> files;
  std::set<std::string> dirs;
};

inline HalStorage& testStorage() {
  static HalStorage storage;
  return storage;
}
#define Storage testStorage()
