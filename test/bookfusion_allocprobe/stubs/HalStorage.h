#pragma once

// In-memory SD card for the allocation probe (after test/clipping_store/stubs/HalStorage.h). Every method
// runs under PROBE_MUTE: on the device these are SdFat calls on static buffers, not heap blocks, so the
// fake's own std::map / std::vector traffic must not show up as BookFusion allocations. listFiles() is the
// exception: the real one returns heap strings to its caller.

#include <AllocProbe.h>
#include <fcntl.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fake {

struct Node {
  bool directory = false;
  std::vector<uint8_t> bytes;
};

inline std::map<std::string, std::shared_ptr<Node>>& files() {
  static std::map<std::string, std::shared_ptr<Node>> map;
  return map;
}

inline void add(const std::string& path, const std::string& bytes = "", const bool directory = false) {
  PROBE_MUTE;
  auto node = std::make_shared<Node>();
  node->directory = directory;
  node->bytes.assign(bytes.begin(), bytes.end());
  files()[path] = node;
  std::string parent = path.substr(0, path.find_last_of('/'));
  if (parent.empty()) parent = "/";
  if (parent != path && !files().count(parent)) add(parent, "", true);
}

inline std::string get(const std::string& path) {
  PROBE_MUTE;
  const auto it = files().find(path);
  if (it == files().end()) return {};
  return std::string(it->second->bytes.begin(), it->second->bytes.end());
}

}  // namespace fake

class HalFile {
 public:
  std::shared_ptr<fake::Node> node;
  std::string path;
  size_t pos = 0;
  std::shared_ptr<std::vector<std::string>> children;

  HalFile() = default;
  HalFile(const HalFile& other) {
    PROBE_MUTE;
    node = other.node;
    path = other.path;
    pos = other.pos;
    children = other.children;
  }
  HalFile& operator=(const HalFile& other) {
    PROBE_MUTE;
    node = other.node;
    path = other.path;
    pos = other.pos;
    children = other.children;
    return *this;
  }
  HalFile(HalFile&& other) noexcept {
    PROBE_MUTE;
    node = std::move(other.node);
    path = std::move(other.path);
    pos = other.pos;
    children = std::move(other.children);
  }
  HalFile& operator=(HalFile&& other) noexcept {
    PROBE_MUTE;
    node = std::move(other.node);
    path = std::move(other.path);
    pos = other.pos;
    children = std::move(other.children);
    return *this;
  }
  ~HalFile() {
    PROBE_MUTE;
    node.reset();
    children.reset();
    std::string().swap(path);
  }

  explicit operator bool() const { return bool(node); }
  bool isOpen() const { return bool(node); }
  bool close() {
    PROBE_MUTE;
    node.reset();
    return true;
  }
  bool isDirectory() const { return node && node->directory; }
  void rewindDirectory() {
    PROBE_MUTE;
    pos = 0;
    children.reset();
  }
  bool allocationFailed() const { return false; }
  bool iterationFailed() const { return false; }
  HalFile openNextFile() {
    PROBE_MUTE;
    if (!children) {
      children = std::make_shared<std::vector<std::string>>();
      for (const auto& [name, value] : fake::files()) {
        std::string parent = name.substr(0, name.find_last_of('/'));
        if (parent.empty()) parent = "/";
        if (name != path && parent == path) children->push_back(name);
      }
    }
    if (pos >= children->size()) return {};
    HalFile file;
    file.path = (*children)[pos++];
    file.node = fake::files()[file.path];
    return file;
  }
  size_t getName(char* out, const size_t size) {
    PROBE_MUTE;
    const std::string name = path.substr(path.find_last_of('/') + 1);
    if (size > 0) {
      std::strncpy(out, name.c_str(), size);
      out[size - 1] = '\0';
    }
    return name.size();
  }
  uint32_t modificationTime() const { return 1; }
  uint32_t creationTime() const { return 1; }
  uint64_t fileSize64() const { return node ? node->bytes.size() : 0; }
  size_t size() const { return fileSize(); }
  size_t fileSize() const { return static_cast<size_t>(fileSize64()); }
  bool seekCur(size_t offset) {
    pos += offset;
    return bool(node);
  }
  int available() const { return node ? static_cast<int>(node->bytes.size() - std::min(pos, node->bytes.size())) : 0; }
  size_t position() const { return pos; }
  size_t curPosition() const { return pos; }
  bool seekSet(const size_t offset) {
    if (!node || (!node->directory && offset > node->bytes.size())) return false;
    pos = offset;
    return true;
  }
  bool seek(const size_t offset) { return seekSet(offset); }
  int read(void* out, size_t size) {
    if (size == 0) return 0;
    if (!node) return -1;
    size = std::min(size, node->bytes.size() - std::min(pos, node->bytes.size()));
    std::memcpy(out, node->bytes.data() + std::min(pos, node->bytes.size()), size);
    pos += size;
    return static_cast<int>(size);
  }
  int read() {
    uint8_t b = 0;
    return read(&b, 1) == 1 ? b : -1;
  }
  size_t write(const uint8_t* data, const size_t size) {
    PROBE_MUTE;
    if (size == 0) return 0;
    if (!node) return 0;
    node->bytes.resize(std::max(node->bytes.size(), pos + size));
    std::memcpy(node->bytes.data() + pos, data, size);
    pos += size;
    return size;
  }
  size_t write(const void* data, const size_t size) { return write(static_cast<const uint8_t*>(data), size); }
  size_t write(const char* data, const size_t size) { return write(reinterpret_cast<const uint8_t*>(data), size); }
  size_t write(const uint8_t byte) { return write(&byte, 1); }
  bool sync() { return bool(node); }
  bool flush() { return bool(node); }
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage storage;
    return storage;
  }

  bool exists(const char* path) const {
    PROBE_MUTE;
    return std::strcmp(path, "/") == 0 || fake::files().count(path) != 0;
  }
  bool mkdir(const char* path, bool = true) {
    PROBE_MUTE;
    if (!exists(path)) fake::add(path, "", true);
    fake::files()[path]->directory = true;
    return true;
  }
  bool ensureDirectoryExists(const char* path) { return mkdir(path); }
  HalFile open(const char* path) {
    PROBE_MUTE;
    HalFile file;
    const auto found = fake::files().find(path);
    if (found != fake::files().end()) {
      file.node = found->second;
      file.path = path;
    }
    return file;
  }
  HalFile open(const char* path, const int oflag) {
    PROBE_MUTE;
    if ((oflag & O_CREAT) != 0 && !exists(path)) fake::add(path, "");
    HalFile file = open(path);
    if (file && (oflag & O_TRUNC) != 0) file.node->bytes.clear();
    if (file && (oflag & O_APPEND) != 0) file.pos = file.fileSize();
    return file;
  }
  bool openFileForRead(const char*, const char* path, HalFile& file) {
    PROBE_MUTE;
    file = open(path);
    return bool(file) && !file.isDirectory();
  }
  bool openFileForRead(const char* module, const std::string& path, HalFile& file) {
    return openFileForRead(module, path.c_str(), file);
  }
  bool openFileForWrite(const char*, const char* path, HalFile& file) {
    PROBE_MUTE;
    fake::add(path, "");
    file = open(path);
    return true;
  }
  bool openFileForWrite(const char* module, const std::string& path, HalFile& file) {
    return openFileForWrite(module, path.c_str(), file);
  }
  bool readFileToString(const char*, const std::string& path, const size_t cap, std::string& out) {
    std::string bytes;
    {
      PROBE_MUTE;
      if (!fake::files().count(path)) return false;
      bytes = fake::get(path);
    }
    if (bytes.size() > cap) return false;
    out.assign(bytes);  // the caller's string: a real allocation on the device too
    return true;
  }
  // As the firmware: the names come back as heap strings.
  std::vector<std::string> listFiles(const char* directory, size_t limit = SIZE_MAX) {
    std::vector<std::string> names;
    {
      PROBE_MUTE;
      const std::string prefix = std::string(directory) + "/";
      for (const auto& [path, node] : fake::files()) {
        if (path.rfind(prefix, 0) == 0 && path.find('/', prefix.size()) == std::string::npos && names.size() < limit) {
          names.push_back(path.substr(prefix.size()));
        }
      }
    }
    std::vector<std::string> out(names.begin(), names.end());
    return out;
  }
  bool remove(const char* path) {
    PROBE_MUTE;
    return fake::files().erase(path) != 0;
  }
  bool removeDir(const char* path) {
    PROBE_MUTE;
    if (!exists(path)) return false;
    const std::string prefix = std::string(path) + "/";
    for (auto it = fake::files().begin(); it != fake::files().end();) {
      if (it->first == path || it->first.rfind(prefix, 0) == 0)
        it = fake::files().erase(it);
      else
        ++it;
    }
    return true;
  }
  bool rename(const char* from, const char* to) {
    PROBE_MUTE;
    if (!exists(from) || exists(to)) return false;  // SdFat: the destination must not exist
    fake::files()[to] = fake::files()[from];
    fake::files().erase(from);
    return true;
  }
};

using FsFile = HalFile;

#define Storage HalStorage::getInstance()
