#include "ZipArchive.h"

#include <zlib.h>

#include <fstream>
#include <iterator>

namespace bfpos_test {

namespace {

uint16_t u16(const std::string& b, const size_t at) {
  return static_cast<uint16_t>(static_cast<uint8_t>(b[at]) | (static_cast<uint8_t>(b[at + 1]) << 8));
}
uint32_t u32(const std::string& b, const size_t at) {
  return static_cast<uint32_t>(u16(b, at)) | (static_cast<uint32_t>(u16(b, at + 2)) << 16);
}

bool setError(std::string* error, const std::string& message) {
  if (error) *error = message;
  return false;
}

}  // namespace

bool ZipArchive::open(const std::string& path, std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return setError(error, "cannot open " + path);
  std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return openBytes(std::move(bytes), error);
}

bool ZipArchive::openBytes(std::string bytes, std::string* error) {
  bytes_ = std::move(bytes);
  names_.clear();
  entries_.clear();
  return parseDirectory(error);
}

bool ZipArchive::parseDirectory(std::string* error) {
  if (bytes_.size() < 22) return setError(error, "not a zip file");
  // End of central directory: last signature within the final 64 KiB + 22 bytes.
  size_t eocd = std::string::npos;
  const size_t lowest = bytes_.size() > 65557 ? bytes_.size() - 65557 : 0;
  for (size_t at = bytes_.size() - 22;; --at) {
    if (u32(bytes_, at) == 0x06054b50) {
      eocd = at;
      break;
    }
    if (at == lowest) break;
  }
  if (eocd == std::string::npos) return setError(error, "no end of central directory");
  const uint16_t count = u16(bytes_, eocd + 10);
  size_t at = u32(bytes_, eocd + 16);
  for (uint16_t i = 0; i < count; ++i) {
    if (at + 46 > bytes_.size() || u32(bytes_, at) != 0x02014b50) return setError(error, "bad central directory");
    Entry entry;
    entry.method = u16(bytes_, at + 10);
    entry.compressedSize = u32(bytes_, at + 20);
    entry.size = u32(bytes_, at + 24);
    const uint16_t nameLen = u16(bytes_, at + 28);
    const uint16_t extraLen = u16(bytes_, at + 30);
    const uint16_t commentLen = u16(bytes_, at + 32);
    entry.localHeaderOffset = u32(bytes_, at + 42);
    if (at + 46 + nameLen > bytes_.size()) return setError(error, "bad entry name");
    std::string name = bytes_.substr(at + 46, nameLen);
    at += 46 + nameLen + extraLen + commentLen;
    if (name.empty() || name.back() == '/') continue;
    names_.push_back(name);
    entries_[name] = entry;
  }
  return true;
}

bool ZipArchive::read(const std::string& name, std::string& out, std::string* error) const {
  const auto it = entries_.find(name);
  if (it == entries_.end()) return setError(error, "no entry " + name);
  const Entry& entry = it->second;
  const size_t header = entry.localHeaderOffset;
  if (header + 30 > bytes_.size() || u32(bytes_, header) != 0x04034b50) return setError(error, "bad local header");
  const size_t data = header + 30 + u16(bytes_, header + 26) + u16(bytes_, header + 28);
  if (data + entry.compressedSize > bytes_.size()) return setError(error, "truncated entry " + name);
  if (entry.method == 0) {
    out.assign(bytes_, data, entry.compressedSize);
    return true;
  }
  if (entry.method != 8) return setError(error, "unsupported compression in " + name);
  out.assign(entry.size, '\0');
  z_stream stream{};
  if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) return setError(error, "inflateInit2 failed");
  stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes_.data() + data));
  stream.avail_in = entry.compressedSize;
  stream.next_out = reinterpret_cast<Bytef*>(out.data());
  stream.avail_out = entry.size;
  const int result = inflate(&stream, Z_FINISH);
  inflateEnd(&stream);
  if (result != Z_STREAM_END || stream.total_out != entry.size) return setError(error, "inflate failed for " + name);
  return true;
}

bool ZipArchive::readAll(std::map<std::string, std::string>& files, std::string* error) const {
  for (const auto& name : names_) {
    std::string content;
    if (!read(name, content, error)) return false;
    files[name] = std::move(content);
  }
  return true;
}

}  // namespace bfpos_test
