#pragma once

// Book identity from the Plugin Hub sidecar "<book path>.meta.json", a flat
// JSON object such as {"bookfusion_id":"10000001","source":"bookfusion"}
// written when the BookFusion plugin downloads a book. Other plugins may add
// their own fields; they are tolerated and preserved.

#include <cstddef>
#include <cstdint>
#include <string>

namespace bookfusion {
namespace sidecar {

inline constexpr char kSuffix[] = ".meta.json";
inline constexpr char kTitleLinkSource[] = "crossink-title-link";
inline constexpr size_t kMaxSidecarBytes = 4096;

// "<bookPath>.meta.json". False for an empty path.
bool pathFor(const char* bookPath, std::string& out);

enum class ReadStatus : uint8_t {
  Linked,          // valid bookfusion_id (1-15 digit string or a positive JSON integer)
  Missing,         // no sidecar
  NoBookFusionId,  // a JSON object whose bookfusion_id is absent, null or ""
  // Too large (> 4 KiB), I/O error, invalid JSON, not an object, or a
  // bookfusion_id in a form this firmware cannot use (16+ digits, letters, a
  // float...). Do not sync the book and do not title-link it.
  Unreadable,
};
const char* readStatusName(ReadStatus status);

struct Info {
  uint64_t bookId = 0;
  bool titleLink = false;  // written by CrossInk's title link (source "crossink-title-link")
};

ReadStatus read(const char* bookPath, Info& out);

enum class WriteStatus : uint8_t {
  Written,        // sidecar now holds the id (created, or merged into an id-less one)
  AlreadyLinked,  // a sidecar already names a BookFusion id: never overwritten
  Unreadable,     // an existing sidecar is Unreadable (see ReadStatus, incl. an unusable id): left untouched
  Failed,         // invalid arguments or the atomic write failed
};
const char* writeStatusName(WriteStatus status);

// Records a title link. Creates {"bookfusion_id":"<id>","source":"crossink-title-link"}
// atomically (<file>.tmp + <file>.bak via PersistableStoreBase). An existing
// sidecar whose bookfusion_id is absent, null or "" keeps all its fields: the
// id is set, and the link source goes to "source" when that is free, else to
// "bookfusion_source". Any other existing bookfusion_id is never replaced.
WriteStatus writeTitleLink(const char* bookPath, uint64_t bookId);

}  // namespace sidecar
}  // namespace bookfusion
