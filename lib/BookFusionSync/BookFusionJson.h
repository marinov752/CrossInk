#pragma once

// Internal helpers shared by the BookFusionSync sources. Not part of the
// public API: integration code should include BookFusionApi.h,
// BookFusionSyncPolicy.h, BookFusionBookState.h, BookFusionSidecar.h or
// BookFusionTitleMatch.h instead.

#include <ArduinoJson.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>

namespace bookfusion {
namespace json {

// Caps the total live heap one JsonDocument may use, so a hostile or
// unexpectedly large reply/file cannot exhaust the heap: ArduinoJson then
// reports NoMemory, which callers treat as a malformed input.
class BoundedAllocator final : public ArduinoJson::Allocator {
 public:
  explicit BoundedAllocator(size_t capacity) : capacity_(capacity) {}
  void* allocate(size_t size) override;
  void deallocate(void* ptr) override;
  void* reallocate(void* ptr, size_t newSize) override;
  size_t used() const { return used_; }

 private:
  struct alignas(std::max_align_t) Header {
    size_t size;
  };
  size_t capacity_;
  size_t used_ = 0;
};

// A bounded document kept off the stack. JsonDocument plus allocator is
// ~70 B on the ESP32; a function holding two of them next to a path buffer
// would pass the 256-byte frame budget. Costs one small extra heap block per
// call, and these calls are rare (book open/close, sleep, title link).
struct BoundedDoc {
  explicit BoundedDoc(size_t capacity) : allocator(capacity), doc(&allocator) {}
  BoundedDoc(const BoundedDoc&) = delete;
  BoundedDoc& operator=(const BoundedDoc&) = delete;
  BoundedAllocator allocator;  // declared first: `doc` uses it until destroyed
  JsonDocument doc;
};

// nullptr on allocation failure (logged under `module`).
std::unique_ptr<BoundedDoc> makeBoundedDoc(const char* module, size_t capacity);

// The only deserializeJson() instantiation of this library (one template
// instance keeps the flash cost flat). `filter` may be a document holding
// `true` to keep everything.
DeserializationError parse(JsonDocument& doc, const char* data, size_t length, const JsonDocument& filter);

// Reads a whole file of at most `cap` bytes. False when missing, too large
// or unreadable (logged by the HAL).
bool readFileBounded(const char* module, const char* path, size_t cap, std::string& out);

// Copies a JSON string into a fixed buffer. Returns false when the value is
// not a string. *truncated (optional) reports a value that did not fit; the
// copy is then cut at a UTF-8 boundary.
bool copyString(JsonVariantConst value, char* out, size_t outSize, bool* truncated = nullptr);

// Copies a C string into a fixed buffer. False when it does not fit (the
// buffer then holds an empty string).
bool copyExact(const char* value, char* out, size_t outSize);

// Book ids: a positive integer (JSON number, or a string of 1-15 ASCII digits;
// 15 digits stay exact as a double for other clients).
bool readBookId(JsonVariantConst value, uint64_t& out);

}  // namespace json
}  // namespace bookfusion
