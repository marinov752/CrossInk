#pragma once

// Minimal read-only ZIP reader for tests and bfpos_cli (stored + deflate entries, no ZIP64, no encryption).

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace bfpos_test {

class ZipArchive {
 public:
  bool open(const std::string& path, std::string* error = nullptr);
  bool openBytes(std::string bytes, std::string* error = nullptr);
  const std::vector<std::string>& names() const { return names_; }
  bool read(const std::string& name, std::string& out, std::string* error = nullptr) const;
  // Every file entry (directories skipped).
  bool readAll(std::map<std::string, std::string>& files, std::string* error = nullptr) const;

 private:
  struct Entry {
    uint16_t method = 0;
    uint32_t compressedSize = 0;
    uint32_t size = 0;
    uint32_t localHeaderOffset = 0;
  };
  bool parseDirectory(std::string* error);

  std::string bytes_;
  std::vector<std::string> names_;
  std::map<std::string, Entry> entries_;
};

}  // namespace bfpos_test
