#pragma once

// In-memory HalStorage for the BookFusionSync tests. Mirrors the subset of
// lib/hal/HalStorage.h the library uses, with SD-like rules that matter here:
// a file can only be created in an existing directory, rename never replaces
// an existing target, and readFileToString refuses files above the cap.
// Directories are listed like SdFat: open(dir) then openNextFile()/getName().
// Fault injection: failing renames, failing sync, short writes, failing opens,
// a directory listing that fails part way.

#include <Arduino.h>

#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

class HalFile {
 public:
  struct Child {
    std::string name;
    bool isDirectory;
  };

  HalFile() = default;
  HalFile(std::string* target, bool shortWrite, bool syncOk)
      : target_(target), shortWrite_(shortWrite), syncOk_(syncOk) {}
  // A listed directory entry, or (with children) an open directory.
  HalFile(std::string name, bool isDirectory, std::vector<Child> children = {}, size_t failAfter = SIZE_MAX)
      : open_(true),
        isDirectory_(isDirectory),
        name_(std::move(name)),
        children_(std::move(children)),
        failAfter_(failAfter) {}
  HalFile(HalFile&&) = default;
  HalFile& operator=(HalFile&&) = default;
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;

  size_t write(const uint8_t* bytes, size_t length) {
    if (!target_) return 0;
    if (shortWrite_ && length > 0) --length;
    target_->append(reinterpret_cast<const char*>(bytes), length);
    return length;
  }
  size_t write(uint8_t byte) { return write(&byte, 1); }
  size_t write(const void* bytes, size_t length) { return write(static_cast<const uint8_t*>(bytes), length); }
  bool sync() { return target_ != nullptr && syncOk_; }
  bool close() {
    const bool wasOpen = target_ != nullptr || open_;
    target_ = nullptr;
    open_ = false;
    return wasOpen;
  }
  explicit operator bool() const { return target_ != nullptr || open_; }

  // ---- directory listing (SdFat semantics) ----------------------------------
  bool isDirectory() const { return open_ && isDirectory_; }
  HalFile openNextFile() {
    if (!open_ || !isDirectory_ || next_ >= children_.size()) return HalFile();
    if (next_ >= failAfter_) {
      iterationFailed_ = true;  // SdFat: an invalid child, distinguishable only by this flag
      return HalFile();
    }
    const Child& child = children_[next_++];
    return HalFile(child.name, child.isDirectory);
  }
  // Length of the name; 0 (and "") when it does not fit, like SdFat.
  size_t getName(char* name, size_t length) {
    if (!name || length == 0) return 0;
    if (!open_ || name_.size() + 1 > length) {
      name[0] = '\0';
      return 0;
    }
    std::memcpy(name, name_.c_str(), name_.size() + 1);
    return name_.size();
  }
  bool allocationFailed() const { return false; }
  bool iterationFailed() const { return iterationFailed_; }

 private:
  std::string* target_ = nullptr;
  bool shortWrite_ = false;
  bool syncOk_ = true;
  bool open_ = false;
  bool isDirectory_ = false;
  std::string name_;
  std::vector<Child> children_;
  size_t next_ = 0;
  size_t failAfter_ = SIZE_MAX;
  bool iterationFailed_ = false;
};

using FsFile = HalFile;

class HalStorage {
 public:
  void reset() {
    files_.clear();
    dirs_.clear();
    failRenameFrom_.clear();
    failRenameTo_.clear();
    failSync = shortWrite = failOpenForWrite = false;
    failListingAfter = SIZE_MAX;
    writeOpens = renames = directoryOpens = 0;
  }

  // ---- API used by the library -------------------------------------------
  bool exists(const char* path) const { return files_.count(path) > 0 || dirs_.count(path) > 0 || isRoot(path); }
  bool mkdir(const char* path, bool = true) {
    std::string current;
    const std::string full = path;
    for (size_t i = 1; i <= full.size(); ++i) {
      if (i == full.size() || full[i] == '/') {
        current = full.substr(0, i);
        if (files_.count(current)) return false;
        dirs_.insert(current);
      }
    }
    return true;
  }
  bool remove(const char* path) { return files_.erase(path) > 0; }
  bool rename(const char* from, const char* to) {
    ++renames;
    if (!failRenameFrom_.empty() && failRenameFrom_ == from) {
      failRenameFrom_.clear();
      return false;
    }
    if (!failRenameTo_.empty() && failRenameTo_ == to) {
      failRenameTo_.clear();
      return false;
    }
    const auto source = files_.find(from);
    if (source == files_.end() || exists(to) || !parentExists(to)) return false;
    files_[to] = source->second;
    files_.erase(source);
    return true;
  }
  bool removeDir(const char* path) {
    const std::string prefix = std::string(path) + "/";
    if (!dirs_.count(path)) return false;
    for (auto it = files_.begin(); it != files_.end();) {
      it = it->first.rfind(prefix, 0) == 0 ? files_.erase(it) : std::next(it);
    }
    for (auto it = dirs_.begin(); it != dirs_.end();) {
      it = (it->rfind(prefix, 0) == 0 || *it == path) ? dirs_.erase(it) : std::next(it);
    }
    return true;
  }
  bool readFileToString(const char*, const std::string& path, size_t cap, std::string& out) {
    out.clear();
    const auto file = files_.find(path);
    if (file == files_.end() || file->second.size() > cap) return false;
    out = file->second;
    return true;
  }
  bool openFileForWrite(const char*, const char* path, HalFile& file) {
    ++writeOpens;
    if (failOpenForWrite || !parentExists(path) || dirs_.count(path)) return false;
    std::string& target = files_[path];
    target.clear();
    file = HalFile(&target, shortWrite, !failSync);
    return true;
  }
  bool openFileForWrite(const char* module, const std::string& path, HalFile& file) {
    return openFileForWrite(module, path.c_str(), file);
  }
  // Directories (listable) and files (name only); invalid when missing.
  HalFile open(const char* path) {
    const std::string full = path;
    const size_t slash = full.rfind('/');
    const std::string base = slash == std::string::npos ? full : full.substr(slash + 1);
    if (files_.count(full)) return HalFile(base, false);
    if (!dirs_.count(full) && !isRoot(path)) return HalFile();
    ++directoryOpens;
    const std::string prefix = isRoot(path) ? "/" : full + "/";
    std::vector<HalFile::Child> children;
    for (const auto& file : files_) {
      if (file.first.rfind(prefix, 0) == 0 && file.first.find('/', prefix.size()) == std::string::npos) {
        children.push_back({file.first.substr(prefix.size()), false});
      }
    }
    for (const auto& dir : dirs_) {
      if (dir.rfind(prefix, 0) == 0 && dir.size() > prefix.size() &&
          dir.find('/', prefix.size()) == std::string::npos) {
        children.push_back({dir.substr(prefix.size()), true});
      }
    }
    return HalFile(base, true, std::move(children), failListingAfter);
  }

  // ---- test helpers --------------------------------------------------------
  void put(const std::string& path, const std::string& content) {
    const size_t slash = path.rfind('/');
    if (slash != std::string::npos && slash > 0) mkdir(path.substr(0, slash).c_str());
    files_[path] = content;
  }
  bool has(const std::string& path) const { return files_.count(path) > 0; }
  std::string get(const std::string& path) const {
    const auto file = files_.find(path);
    return file == files_.end() ? std::string() : file->second;
  }
  bool hasDir(const std::string& path) const { return dirs_.count(path) > 0; }
  std::vector<std::string> filesUnder(const std::string& dir) const {
    std::vector<std::string> names;
    for (const auto& entry : files_) {
      if (entry.first.rfind(dir + "/", 0) == 0) names.push_back(entry.first);
    }
    return names;
  }
  void failNextRenameFrom(const std::string& path) { failRenameFrom_ = path; }
  void failNextRenameTo(const std::string& path) { failRenameTo_ = path; }

  bool failSync = false;
  bool shortWrite = false;
  bool failOpenForWrite = false;
  size_t failListingAfter = SIZE_MAX;  // directory listings fail after this many entries
  size_t writeOpens = 0;
  size_t renames = 0;
  size_t directoryOpens = 0;

 private:
  static bool isRoot(const char* path) { return std::strcmp(path, "/") == 0; }
  bool parentExists(const char* path) const {
    const std::string full = path;
    const size_t slash = full.rfind('/');
    if (slash == std::string::npos) return false;
    if (slash == 0) return true;
    return dirs_.count(full.substr(0, slash)) > 0;
  }

  std::map<std::string, std::string> files_;
  std::set<std::string> dirs_;
  std::string failRenameFrom_;
  std::string failRenameTo_;
};

inline HalStorage Storage;
