#pragma once

// Streaming reader for the reply of POST /api/user/highlights/search (a top-level JSON array), kept on
// SD as the book's list file. Each element is located by a string-aware bracket scan and parsed on its own
// with an ArduinoJson filter, so memory is bounded by one element, not by the list. An element larger than
// the element buffer (one very long note or quote) is read a second time as a stream that keeps only what
// tells the highlight apart and shows an edit: id, book, chapter, offsets, colour, times and the note hash
// (RemoteRec with kRemoteOversize, no quote). One such highlight so no longer makes the whole list partial.
//
// Memory (R8, design 6.2): begin() allocates everything once: the element buffer, the filters, and a bump
// arena that every element's JSON document lives in (reset per element, no malloc per highlight). Both are
// larger than 4 KiB, so on the X4 Pro they come from PSRAM and stay off the internal heap TLS needs.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "BfhlTypes.h"

namespace bookfusion {
namespace hl {

class ByteSource {
 public:
  virtual ~ByteSource() = default;
  // Bytes read (0 at the end or on error).
  virtual size_t read(uint8_t* buffer, size_t size) = 0;
  virtual bool seek(uint32_t offset) = 0;
};

// In-memory source (tests, small replies).
class MemorySource final : public ByteSource {
 public:
  MemorySource(const char* data, size_t size) : data_(data), size_(size) {}
  size_t read(uint8_t* buffer, size_t size) override;
  bool seek(uint32_t offset) override;

 private:
  const char* data_;
  size_t size_;
  size_t pos_ = 0;
};

struct ListStats {
  bool closed = false;     // the top-level array was read to its ']'
  uint32_t elements = 0;   // elements seen
  uint32_t kept = 0;       // elements handed to the callback
  uint32_t bad = 0;        // not an object, unparsable, bad id, other book
  uint32_t oversize = 0;   // larger than the element buffer and not readable as a stream either (not kept)
  uint32_t large = 0;      // larger than the element buffer, kept by their essentials (kRemoteOversize)
  uint32_t pdf = 0;        // PDF highlights (kept, flagged)
  bool truncated = false;  // more than kMaxRemote elements: reading stopped there
  bool stopped = false;    // the caller stopped the parse (deadline, cancel)
  // Complete: every element of the closed array was read and kept. Callers also require HTTP 2xx and a
  // total-count header that names exactly the number kept (listComplete()).
  bool complete() const { return closed && bad == 0 && oversize == 0 && !truncated && !stopped && kept == elements; }
};

// The value of the search reply's total-count header: decimal digits only (spaces around them allowed), at
// most nine. -1 for anything else (absent, empty, signed, a fraction, text after the number, two values).
long parseTotalCount(const char* text, size_t length);
// Whether a decision may rest on a highlight being ABSENT from this list (a remote deletion, a create that
// must not duplicate, a DELETE): the list was read to its end and BookFusion's own count says it is the whole
// list. An unknown count (no header, a second header, not a number) or one that differs from the number
// kept, either way, is not complete: BookFusion sends the full list with its count, so anything else is a
// reply that was cut, cached or is not the list.
inline bool listComplete(const ListStats& stats, const long totalCount) {
  return stats.complete() && totalCount >= 0 && static_cast<unsigned long>(totalCount) == stats.kept;
}
// "List too large": a reply this device cannot take whole. BookFusion sends a book's full list in one reply
// and has no second page (page=2 is an error), so there is nothing to fetch in parts: the list stays partial
// (imports and note changes still apply, nothing is created or deleted from it) and the log names the reason.
// The two limits: more highlights than `kMaxRemote` (ListStats::truncated), or a reply body larger than the
// list file may grow. `contentLength` is the reply's content-length header (null when absent or sent twice).
inline bool replyTooLarge(const char* contentLength, const size_t length, const size_t maxBytes) {
  const long bytes = parseTotalCount(contentLength, length);
  return bytes >= 0 && static_cast<unsigned long>(bytes) > maxBytes;
}

// Texts of one element, read again by file offset (imports and merges).
struct RemoteTexts {
  std::string quote;
  std::string note;
  uint32_t addedAt = 0;
  bool quoteCut = false;
  bool noteCut = false;
};

class ListParser {
 public:
  static constexpr size_t kDefaultElementCap = 24 * 1024;
  static constexpr size_t kArenaBytes = 40 * 1024;  // one element's document (its texts are at most its raw size)
  using RecordFn = void (*)(void* context, const RemoteRec& record);
  using StopFn = bool (*)(void* context);

  ListParser();
  ~ListParser();
  ListParser(const ListParser&) = delete;
  ListParser& operator=(const ListParser&) = delete;

  // Allocates the element buffer, the arena and the filters. False on OOM.
  bool begin(size_t elementCap = kDefaultElementCap);

  // Parses the whole list, calling `fn` for each valid element of book `bookId`. At most `maxKept`
  // elements are kept; one more sets ListStats::truncated and ends the parse. `stop` (optional) is polled
  // before every element; a stopped parse is incomplete.
  ListStats parse(ByteSource& source, uint64_t bookId, RecordFn fn, void* context, size_t maxKept = kMaxRemote,
                  StopFn stop = nullptr, void* stopContext = nullptr);

  // The same parse in slices (the reader parses a few elements per loop iteration). `source` must stay
  // valid and unused by anything else until step() returns false.
  bool start(ByteSource& source, uint64_t bookId, size_t maxKept = kMaxRemote);
  // Parses up to `maxElements` more elements. True while elements remain; stats() is final once false.
  bool step(RecordFn fn, void* context, size_t maxElements);
  const ListStats& stats() const { return stats_; }

  // Re-reads the element at `offset` (RemoteRec::fileOffset). Texts are cut to kMaxTextBytes on a codepoint
  // boundary and composed to NFC (utf8ComposeNfc), as CrossInk stores clipping texts.
  bool readTexts(ByteSource& source, uint32_t offset, RemoteTexts& out);

  // Extracts the "id" of a POST /api/user/highlights reply. 0 when absent or invalid (or before begin()).
  uint32_t parseCreatedId(const char* body, size_t length);

 private:
  struct State;  // arena, filters, the element document and the scan (heap)

  // One element at the scan position; false when the list is over.
  bool parseNext(RecordFn fn, void* context);
  bool parseElement(size_t length, uint64_t bookId, uint32_t offset, RemoteRec& out);
  // An element that did not fit the buffer, read again from `offset` as a stream. False when it is not a
  // highlight of this book (bad) or the scratch buffer could not be allocated (`noMemory`).
  bool parseLargeElement(uint64_t bookId, uint32_t offset, RemoteRec& out, bool& noMemory);
  void logStats() const;

  std::unique_ptr<char[]> buf_;
  size_t cap_ = 0;
  std::unique_ptr<State> state_;
  uint64_t bookId_ = 0;
  size_t maxKept_ = 0;
  int next_ = -1;  // first byte of the next element, -1 when the parse is over
  ListStats stats_;
};

}  // namespace hl
}  // namespace bookfusion
