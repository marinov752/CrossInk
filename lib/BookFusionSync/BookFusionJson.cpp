#include "BookFusionJson.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <cstring>

#include "BookFusionApi.h"

namespace bookfusion {
namespace json {

std::unique_ptr<BoundedDoc> makeBoundedDoc(const char* module, const size_t capacity) {
  auto scratch = makeUniqueNoThrow<BoundedDoc>(capacity);
  if (!scratch) LOG_ERR(module, "Out of memory for a JSON document");
  return scratch;
}

void* BoundedAllocator::allocate(size_t size) {
  if (size > capacity_ - used_ || sizeof(Header) > capacity_ - used_ - size) return nullptr;
  // ArduinoJson owns this block and returns it through deallocate().
  auto* header = static_cast<Header*>(std::malloc(sizeof(Header) + size));
  if (!header) return nullptr;
  header->size = sizeof(Header) + size;
  used_ += header->size;
  return header + 1;
}

void BoundedAllocator::deallocate(void* ptr) {
  if (!ptr) return;
  auto* header = static_cast<Header*>(ptr) - 1;
  used_ -= header->size;
  std::free(header);
}

void* BoundedAllocator::reallocate(void* ptr, size_t newSize) {
  if (!ptr) return allocate(newSize);
  if (newSize == 0) {
    deallocate(ptr);
    return nullptr;
  }
  auto* header = static_cast<Header*>(ptr) - 1;
  const size_t previous = header->size;
  const size_t remaining = capacity_ - (used_ - previous);
  if (newSize > remaining || sizeof(Header) > remaining - newSize) return nullptr;
  // On failure realloc leaves the original block intact and owned by ArduinoJson.
  auto* next = static_cast<Header*>(std::realloc(header, sizeof(Header) + newSize));
  if (!next) return nullptr;
  next->size = sizeof(Header) + newSize;
  used_ = used_ - previous + next->size;
  return next + 1;
}

DeserializationError parse(JsonDocument& doc, const char* data, size_t length, const JsonDocument& filter) {
  if (!data || length == 0) return DeserializationError::EmptyInput;
  return deserializeJson(doc, data, length, DeserializationOption::Filter(filter));
}

bool readFileBounded(const char* module, const char* path, size_t cap, std::string& out) {
  out.clear();
  if (!Storage.readFileToString(module, std::string(path), cap, out)) {
    out.clear();
    return false;
  }
  return true;
}

namespace {
// Length of the longest prefix of `text` (at most `limit` bytes) that ends on
// a UTF-8 code point boundary.
size_t utf8Prefix(const char* text, size_t limit) {
  size_t end = limit;
  // Step back over continuation bytes, then drop the lead byte if its
  // sequence is incomplete.
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
  return end;
}
}  // namespace

bool copyString(JsonVariantConst value, char* out, size_t outSize, bool* truncated) {
  if (truncated) *truncated = false;
  if (outSize == 0) return false;
  out[0] = '\0';
  if (!value.is<const char*>()) return false;
  const char* text = value.as<const char*>();
  if (!text) return false;
  const size_t length = std::strlen(text);
  if (length < outSize) {
    std::memcpy(out, text, length + 1);
    return true;
  }
  const size_t keep = utf8Prefix(text, outSize - 1);
  std::memcpy(out, text, keep);
  out[keep] = '\0';
  if (truncated) *truncated = true;
  return true;
}

bool copyExact(const char* value, char* out, size_t outSize) {
  if (outSize == 0) return false;
  if (!value) {
    out[0] = '\0';
    return true;
  }
  const size_t length = std::strlen(value);  // before touching `out`: value may alias it
  if (length >= outSize) {
    out[0] = '\0';
    return false;
  }
  std::memmove(out, value, length + 1);
  return true;
}

bool readBookId(JsonVariantConst value, uint64_t& out) {
  out = 0;
  if (value.is<const char*>()) return api::parseBookId(value.as<const char*>(), out);
  if (value.is<uint64_t>()) {
    const uint64_t id = value.as<uint64_t>();
    // Same 15-digit ceiling as the string form.
    if (id == 0 || id > 999999999999999ULL) return false;
    out = id;
    return true;
  }
  return false;
}

}  // namespace json
}  // namespace bookfusion
