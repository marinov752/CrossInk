#include "BfhlList.h"

#include <ArduinoJson.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <cstddef>
#include <cstring>

#include "BfhlText.h"

namespace bookfusion {
namespace hl {
namespace {

constexpr size_t kChunk = 512;

// Buffered byte reader over a ByteSource; the chunk lives in the parser's heap buffer.
class Scan {
 public:
  void reset(ByteSource* source, char* chunk, const uint32_t start) {
    source_ = source;
    chunk_ = chunk;
    offset_ = start;
    len_ = pos_ = 0;
  }
  int next() {
    if (pos_ == len_) {
      len_ = source_ ? source_->read(reinterpret_cast<uint8_t*>(chunk_), kChunk) : 0;
      pos_ = 0;
      if (len_ == 0) return -1;
    }
    ++offset_;
    return static_cast<unsigned char>(chunk_[pos_++]);
  }
  int nextNonSpace() {
    int c;
    do {
      c = next();
    } while (c == ' ' || c == '\n' || c == '\r' || c == '\t');
    return c;
  }
  uint32_t offset() const { return offset_; }  // offset of the next byte

 private:
  ByteSource* source_ = nullptr;
  char* chunk_ = nullptr;
  size_t len_ = 0;
  size_t pos_ = 0;
  uint32_t offset_ = 0;
};

// Bump allocator for one element's JsonDocument: allocate() takes the next aligned block, deallocate() does
// nothing, reallocate() grows the newest block in place (ArduinoJson grows the string it is building). The
// owner clears the document, then reset()s the arena, between elements.
class Arena final : public ArduinoJson::Allocator {
 public:
  bool begin(const size_t bytes) {
    if (buf_ && cap_ == bytes) return true;
    buf_ = makeUniqueNoThrow<uint8_t[]>(bytes);
    cap_ = buf_ ? bytes : 0;
    reset();
    return buf_ != nullptr;
  }
  void reset() {
    used_ = 0;
    last_ = SIZE_MAX;
  }
  void* allocate(const size_t size) override {
    const size_t start = (used_ + kAlign - 1) & ~(kAlign - 1);
    if (!buf_ || start > cap_ || cap_ - start < kAlign || cap_ - start - kAlign < size) return nullptr;
    setSize(start, size);
    used_ = start + kAlign + size;
    last_ = start;
    return buf_.get() + start + kAlign;
  }
  void deallocate(void*) override {}
  void* reallocate(void* ptr, const size_t size) override {
    if (!ptr) return allocate(size);
    const size_t start = static_cast<size_t>(static_cast<uint8_t*>(ptr) - buf_.get()) - kAlign;
    const size_t old = sizeAt(start);
    if (start == last_) {
      if (cap_ - start - kAlign < size) return nullptr;
      setSize(start, size);
      used_ = start + kAlign + size;
      return ptr;
    }
    if (size <= old) {
      setSize(start, size);
      return ptr;
    }
    void* fresh = allocate(size);
    if (fresh) memcpy(fresh, ptr, old);
    return fresh;
  }

 private:
  // Each block starts with its size, padded so the data stays aligned.
  static constexpr size_t kAlign = alignof(std::max_align_t);
  static_assert(kAlign >= sizeof(size_t), "block header");
  void setSize(const size_t start, const size_t size) { memcpy(buf_.get() + start, &size, sizeof(size)); }
  size_t sizeAt(const size_t start) const {
    size_t size = 0;
    memcpy(&size, buf_.get() + start, sizeof(size));
    return size;
  }

  std::unique_ptr<uint8_t[]> buf_;
  size_t cap_ = 0;
  size_t used_ = 0;
  size_t last_ = SIZE_MAX;
};

// Consumes a JSON value whose first byte `c` was read, up to and including the delimiter after it at the
// same depth (',' or ']'), which is returned (-1 at the end of the stream). Objects/arrays/strings are
// skipped as a whole; `sink` (may be null) receives every byte of the value while it fits in `cap`.
int skipValue(Scan& scan, int c, char* sink, size_t cap, size_t& length, bool& overflow) {
  int depth = 0;
  bool inString = false;
  bool escape = false;
  length = 0;
  overflow = false;
  while (c >= 0) {
    if (depth == 0 && !inString && (c == ',' || c == ']') && length > 0) return c;
    if (sink) {
      if (length < cap) {
        sink[length] = static_cast<char>(c);
      } else {
        overflow = true;
      }
    }
    ++length;
    if (inString) {
      if (escape) {
        escape = false;
      } else if (c == '\\') {
        escape = true;
      } else if (c == '"') {
        inString = false;
      }
    } else if (c == '"') {
      inString = true;
    } else if (c == '{' || c == '[') {
      ++depth;
    } else if (c == '}' || c == ']') {
      if (depth > 0) --depth;
      if (depth == 0) {
        const int after = scan.nextNonSpace();
        return after;
      }
    }
    c = scan.next();
  }
  return -1;
}

// ---- an element larger than the element buffer, read as a stream -----------------------------------------

void appendUtf8(const uint32_t cp, char* out, const size_t cap, size_t& stored, size_t& total) {
  char bytes[4];
  size_t n = 0;
  if (cp < 0x80) {
    bytes[n++] = static_cast<char>(cp);
  } else if (cp < 0x800) {
    bytes[n++] = static_cast<char>(0xC0 | (cp >> 6));
    bytes[n++] = static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    bytes[n++] = static_cast<char>(0xE0 | (cp >> 12));
    bytes[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    bytes[n++] = static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    bytes[n++] = static_cast<char>(0xF0 | (cp >> 18));
    bytes[n++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    bytes[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    bytes[n++] = static_cast<char>(0x80 | (cp & 0x3F));
  }
  for (size_t i = 0; i < n; ++i) {
    if (out && stored < cap) out[stored++] = bytes[i];
  }
  total += n;
}

// The rest of a JSON string whose opening quote was read, decoded (escapes, \uXXXX with surrogate pairs) as
// ArduinoJson decodes it. The first `cap` bytes go to `out` (may be null); `total` counts all of them. False
// at the end of the stream or on an escape that is not JSON.
bool readJsonString(Scan& scan, char* out, const size_t cap, size_t& stored, size_t& total) {
  stored = 0;
  total = 0;
  uint32_t high = 0;  // a high surrogate waiting for its low half
  while (true) {
    int c = scan.next();
    if (c < 0) return false;
    if (c == '"') return true;
    if (c != '\\') {
      high = 0;
      if (out && stored < cap) out[stored++] = static_cast<char>(c);
      ++total;
      continue;
    }
    c = scan.next();
    uint32_t cp = 0;
    switch (c) {
      case '"':
      case '\\':
      case '/':
        cp = static_cast<uint32_t>(c);
        break;
      case 'b':
        cp = '\b';
        break;
      case 'f':
        cp = '\f';
        break;
      case 'n':
        cp = '\n';
        break;
      case 'r':
        cp = '\r';
        break;
      case 't':
        cp = '\t';
        break;
      case 'u': {
        for (int i = 0; i < 4; ++i) {
          const int h = scan.next();
          uint32_t digit = 0;
          if (h >= '0' && h <= '9') {
            digit = static_cast<uint32_t>(h - '0');
          } else if (h >= 'a' && h <= 'f') {
            digit = static_cast<uint32_t>(h - 'a' + 10);
          } else if (h >= 'A' && h <= 'F') {
            digit = static_cast<uint32_t>(h - 'A' + 10);
          } else {
            return false;
          }
          cp = (cp << 4) | digit;
        }
        if (cp >= 0xD800 && cp <= 0xDBFF) {
          high = cp;
          continue;
        }
        if (cp >= 0xDC00 && cp <= 0xDFFF && high != 0) cp = 0x10000 + ((high - 0xD800) << 10) + (cp - 0xDC00);
        break;
      }
      default:
        return false;
    }
    high = 0;
    appendUtf8(cp, out, cap, stored, total);
  }
}

// Skips the rest of an object or array whose opening bracket was read. False at the end of the stream.
bool skipNested(Scan& scan) {
  int depth = 1;
  bool inString = false;
  bool escape = false;
  while (depth > 0) {
    const int c = scan.next();
    if (c < 0) return false;
    if (inString) {
      if (escape) {
        escape = false;
      } else if (c == '\\') {
        escape = true;
      } else if (c == '"') {
        inString = false;
      }
    } else if (c == '"') {
      inString = true;
    } else if (c == '{' || c == '[') {
      ++depth;
    } else if (c == '}' || c == ']') {
      --depth;
    }
  }
  return true;
}

struct LargeNumber {
  bool set = false;
  uint64_t value = 0;
};

// What is kept of an element that does not fit the element buffer.
struct LargeFields {
  LargeNumber id, book, chapter, start, end;
  bool pdf = false;
  bool noteSet = false;
  size_t noteStored = 0;
  size_t noteTotal = 0;
  char colour[24] = {};
  size_t colourLen = 0;
  bool colourSet = false;
  char updated[40] = {};
  size_t updatedLen = 0;
  char added[40] = {};
  size_t addedLen = 0;
};

// Reads the members of one JSON object from its '{' to its '}', keeping the fields of LargeFields and the first
// `noteCap` bytes of the note in `note`. True when the object was read to its end.
bool scanLargeObject(Scan& scan, LargeFields& f, char* note, const size_t noteCap) {
  if (scan.nextNonSpace() != '{') return false;
  int c = scan.nextNonSpace();
  if (c == '}') return true;
  while (true) {
    if (c != '"') return false;
    char key[20];
    size_t stored = 0;
    size_t total = 0;
    if (!readJsonString(scan, key, sizeof(key) - 1, stored, total)) return false;
    key[total > stored ? 0 : stored] = '\0';  // a longer name is none of ours
    if (scan.nextNonSpace() != ':') return false;
    c = scan.nextNonSpace();
    const bool startX = strcmp(key, "start_x") == 0;
    int after = -1;
    if (c == '"') {
      if (strcmp(key, "note") == 0) {
        if (!readJsonString(scan, note, noteCap, f.noteStored, f.noteTotal)) return false;
        f.noteSet = true;
      } else if (strcmp(key, "color") == 0) {
        if (!readJsonString(scan, f.colour, sizeof(f.colour), f.colourLen, total)) return false;
        f.colourSet = true;
        if (total > f.colourLen) f.colourLen = sizeof(f.colour);  // too long for #rrggbb: a custom value
      } else if (strcmp(key, "updated_at") == 0) {
        if (!readJsonString(scan, f.updated, sizeof(f.updated), f.updatedLen, total)) return false;
        if (total > f.updatedLen) f.updatedLen = 0;
      } else if (strcmp(key, "added_at") == 0) {
        if (!readJsonString(scan, f.added, sizeof(f.added), f.addedLen, total)) return false;
        if (total > f.addedLen) f.addedLen = 0;
      } else {
        if (!readJsonString(scan, nullptr, 0, stored, total)) return false;
        if (startX) f.pdf = true;
      }
      after = scan.nextNonSpace();
    } else if (c == '{' || c == '[') {
      if (!skipNested(scan)) return false;
      if (startX) f.pdf = true;
      after = scan.nextNonSpace();
    } else {
      // A number, true, false or null.
      char literal[24];
      size_t n = 0;
      bool tooLong = false;
      while (c >= 0 && c != ',' && c != '}' && c != ' ' && c != '\n' && c != '\r' && c != '\t') {
        if (n < sizeof(literal) - 1) {
          literal[n++] = static_cast<char>(c);
        } else {
          tooLong = true;
        }
        c = scan.next();
      }
      if (c < 0 || n == 0) return false;
      literal[n] = '\0';
      after = (c == ',' || c == '}') ? c : scan.nextNonSpace();
      const bool null = strcmp(literal, "null") == 0;
      if (startX && !null) f.pdf = true;
      LargeNumber* number = nullptr;
      if (strcmp(key, "id") == 0) {
        number = &f.id;
      } else if (strcmp(key, "book_id") == 0) {
        number = &f.book;
      } else if (strcmp(key, "chapter_index") == 0) {
        number = &f.chapter;
      } else if (strcmp(key, "start_offset") == 0) {
        number = &f.start;
      } else if (strcmp(key, "end_offset") == 0) {
        number = &f.end;
      }
      if (number) {
        // Plain decimal digits only (as readU32() accepts a non-negative integer).
        uint64_t value = 0;
        bool ok = !tooLong && n <= 19;
        for (size_t i = 0; ok && i < n; ++i) {
          ok = literal[i] >= '0' && literal[i] <= '9';
          if (ok) value = value * 10 + static_cast<uint64_t>(literal[i] - '0');
        }
        number->set = ok;
        number->value = ok ? value : 0;
      }
    }
    if (after == '}') return true;
    if (after != ',') return false;
    c = scan.nextNonSpace();
  }
}

// The record of a large element: the same fields as extract(), without the quote and its context.
bool recordFromLarge(const LargeFields& f, const char* note, const uint64_t bookId, const uint32_t offset,
                     RemoteRec& out) {
  out = RemoteRec{};
  out.fileOffset = offset;
  out.flags |= kRemoteOversize;
  if (!f.id.set || f.id.value == 0 || f.id.value > UINT32_MAX) return false;
  if (!f.book.set || f.book.value != bookId) return false;
  out.id = static_cast<uint32_t>(f.id.value);
  if (f.chapter.set && f.chapter.value <= UINT16_MAX) {
    out.chapter = static_cast<uint16_t>(f.chapter.value);
    out.flags |= kRemoteHasChapter;
    if (f.start.set && f.end.set && f.start.value <= UINT32_MAX && f.end.value <= UINT32_MAX) {
      out.start = static_cast<uint32_t>(f.start.value);
      out.end = static_cast<uint32_t>(f.end.value);
      out.flags |= kRemoteHasOffsets;
    }
  }
  if (f.pdf) out.flags |= kRemotePdf;
  if (f.noteSet) {
    if (f.noteTotal > kMaxTextBytes) {
      out.flags |= kRemoteNoteLong;
      out.noteHash = noteHash(note, utf8Prefix(note, f.noteStored, kMaxTextBytes));
    } else {
      out.noteHash = noteHash(note, f.noteStored);
    }
  }
  out.colour = f.colourSet ? parseColour(f.colour, f.colourLen) : kColourNone;
  if (f.updatedLen) parseIsoUtc(f.updated, f.updatedLen, out.updatedAt);
  if (f.addedLen) parseIsoUtc(f.added, f.addedLen, out.addedAt);
  return true;
}

void fillFilter(JsonDocument& filter) {
  filter["id"] = true;
  filter["book_id"] = true;
  filter["chapter_index"] = true;
  filter["start_offset"] = true;
  filter["end_offset"] = true;
  filter["quote_text"] = true;
  filter["quote_prefix"] = true;
  filter["quote_suffix"] = true;
  filter["note"] = true;
  filter["color"] = true;
  filter["updated_at"] = true;
  filter["added_at"] = true;
  filter["start_x"] = true;
}

bool readU32(JsonVariantConst value, uint32_t& out) {
  if (!value.is<int64_t>() && !value.is<uint64_t>()) return false;
  if (value.is<int64_t>() && value.as<int64_t>() < 0) return false;
  const uint64_t v = value.as<uint64_t>();
  if (v > UINT32_MAX) return false;
  out = static_cast<uint32_t>(v);
  return true;
}

void cutText(const char* text, const size_t length, std::string& out, bool& cut) {
  const size_t keep = utf8Prefix(text, length, kMaxTextBytes);
  cut = keep < length;
  out.assign(text, keep);
}

uint32_t isoField(JsonVariantConst value) {
  const JsonString text = value.as<JsonString>();
  uint32_t epoch = 0;
  if (text.c_str()) parseIsoUtc(text.c_str(), text.size(), epoch);
  return epoch;
}

// The fields of one parsed element (the document is filtered).
bool extract(JsonVariantConst element, const uint64_t bookId, const uint32_t offset, RemoteRec& out) {
  out = RemoteRec{};
  out.fileOffset = offset;
  if (!readU32(element["id"], out.id) || out.id == 0) return false;
  const JsonVariantConst bookValue = element["book_id"];
  if (!bookValue.is<uint64_t>() && !bookValue.is<int64_t>()) return false;
  if (bookValue.as<uint64_t>() != bookId) return false;

  uint32_t chapter = 0;
  if (readU32(element["chapter_index"], chapter) && chapter <= UINT16_MAX) {
    out.chapter = static_cast<uint16_t>(chapter);
    out.flags |= kRemoteHasChapter;
    if (readU32(element["start_offset"], out.start) && readU32(element["end_offset"], out.end)) {
      out.flags |= kRemoteHasOffsets;
    }
  }
  if (!element["start_x"].isNull()) out.flags |= kRemotePdf;

  const JsonString quote = element["quote_text"].as<JsonString>();
  if (quote.c_str()) {
    if (quote.size() > kMaxTextBytes) out.flags |= kRemoteQuoteLong;
    const Digest digest = digestText(quote.c_str(), quote.size());
    out.quoteHash = digest.hash;
    out.headHash = digest.head;
    out.quoteCps = digest.cps16();
  }
  const JsonString prefix = element["quote_prefix"].as<JsonString>();
  if (prefix.c_str()) {
    const ContextDigest d = prefixDigest(prefix.c_str(), prefix.size());
    out.prefixHash = d.hash;
    out.prefixCps = d.cps;
  }
  const JsonString suffix = element["quote_suffix"].as<JsonString>();
  if (suffix.c_str()) {
    const ContextDigest d = suffixDigest(suffix.c_str(), suffix.size());
    out.suffixHash = d.hash;
    out.suffixCps = d.cps;
  }
  const JsonString note = element["note"].as<JsonString>();
  if (note.c_str()) {
    if (note.size() > kMaxTextBytes) {
      out.flags |= kRemoteNoteLong;
      out.noteHash = noteHash(note.c_str(), utf8Prefix(note.c_str(), note.size(), kMaxTextBytes));
    } else {
      out.noteHash = noteHash(note.c_str(), note.size());
    }
  }
  const JsonString colour = element["color"].as<JsonString>();
  out.colour = colour.c_str() ? parseColour(colour.c_str(), colour.size()) : kColourNone;
  out.updatedAt = isoField(element["updated_at"]);
  out.addedAt = isoField(element["added_at"]);
  return true;
}

}  // namespace

// Everything a parse needs besides the element buffer, built once by begin(). The filters use the default
// allocator (a few small blocks, once); the element document uses the arena.
struct ListParser::State {
  Arena arena;
  JsonDocument filter;
  JsonDocument textsFilter;
  JsonDocument idFilter;
  JsonDocument doc{&arena};
  Scan scan;
  ByteSource* source = nullptr;
  // The start of a note that does not fit the element buffer (allocated with the first such element).
  static constexpr size_t kLargeNoteBytes = kMaxTextBytes + 8;
  std::unique_ptr<char[]> largeNote;

  // Parses `length` bytes of `text` into `doc` with `with` as filter. The caller reads `doc`, then calls
  // release() before the next parse.
  bool load(const char* text, const size_t length, const JsonDocument& with) {
    arena.reset();
    return !deserializeJson(doc, text, length, DeserializationOption::Filter(with));
  }
  void release() {
    doc.clear();  // frees into the arena (no-op) while the arena still holds the pool list
    arena.reset();
  }
};

size_t MemorySource::read(uint8_t* buffer, const size_t size) {
  const size_t n = size < size_ - pos_ ? size : size_ - pos_;
  memcpy(buffer, data_ + pos_, n);
  pos_ += n;
  return n;
}

bool MemorySource::seek(const uint32_t offset) {
  if (offset > size_) return false;
  pos_ = offset;
  return true;
}

long parseTotalCount(const char* text, const size_t length) {
  if (!text) return -1;
  size_t at = 0;
  size_t end = length;
  while (at < end && (text[at] == ' ' || text[at] == '\t')) ++at;
  while (end > at && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
  if (at == end || end - at > 9) return -1;
  long value = 0;
  for (; at < end; ++at) {
    if (text[at] < '0' || text[at] > '9') return -1;
    value = value * 10 + (text[at] - '0');
  }
  return value;
}

ListParser::ListParser() = default;
ListParser::~ListParser() = default;

bool ListParser::begin(const size_t elementCap) {
  if (cap_ == elementCap && buf_ && state_) return true;
  buf_ = makeUniqueNoThrow<char[]>(elementCap + kChunk);
  if (!state_) state_ = makeUniqueNoThrow<State>();
  if (!buf_ || !state_ || !state_->arena.begin(kArenaBytes)) {
    buf_.reset();
    state_.reset();
    cap_ = 0;
    LOG_ERR("BFH", "List: no memory for a %u B element buffer", static_cast<unsigned>(elementCap));
    return false;
  }
  if (state_->filter.isNull()) {
    fillFilter(state_->filter);
    state_->textsFilter["quote_text"] = true;
    state_->textsFilter["note"] = true;
    state_->textsFilter["added_at"] = true;
    state_->idFilter["id"] = true;
    if (state_->filter.overflowed() || state_->textsFilter.overflowed() || state_->idFilter.overflowed()) {
      state_.reset();
      buf_.reset();
      cap_ = 0;
      LOG_ERR("BFH", "List: no memory for the filters");
      return false;
    }
  }
  cap_ = elementCap;
  return true;
}

bool ListParser::parseElement(const size_t length, const uint64_t bookId, const uint32_t offset, RemoteRec& out) {
  State& st = *state_;
  const bool ok = st.load(buf_.get(), length, st.filter) && st.doc.is<JsonObjectConst>() &&
                  extract(st.doc.as<JsonVariantConst>(), bookId, offset, out);
  st.release();
  return ok;
}

bool ListParser::parseLargeElement(const uint64_t bookId, const uint32_t offset, RemoteRec& out, bool& noMemory) {
  State& st = *state_;
  noMemory = false;
  if (!st.largeNote) st.largeNote = makeUniqueNoThrow<char[]>(State::kLargeNoteBytes);
  if (!st.largeNote) {
    noMemory = true;
    return false;
  }
  if (!st.source || !st.source->seek(offset)) return false;
  Scan scan;
  scan.reset(st.source, buf_.get() + cap_, offset);
  LargeFields fields;
  return scanLargeObject(scan, fields, st.largeNote.get(), State::kLargeNoteBytes) &&
         recordFromLarge(fields, st.largeNote.get(), bookId, offset, out);
}

bool ListParser::start(ByteSource& source, const uint64_t bookId, const size_t maxKept) {
  stats_ = ListStats{};
  next_ = -1;
  bookId_ = bookId;
  maxKept_ = maxKept;
  if (!buf_ || !state_ || !source.seek(0)) return false;
  State& st = *state_;
  st.source = &source;
  st.scan.reset(&source, buf_.get() + cap_, 0);
  if (st.scan.nextNonSpace() != '[') return false;
  const int c = st.scan.nextNonSpace();
  if (c == ']') {
    stats_.closed = true;
    return false;
  }
  next_ = c;
  return next_ >= 0;
}

bool ListParser::parseNext(const RecordFn fn, void* context) {
  if (next_ < 0) return false;
  State& st = *state_;
  if (stats_.kept >= maxKept_) {
    // One element past the cap: the list is partial whatever follows, so reading stops here (R8).
    ++stats_.elements;
    stats_.truncated = true;
    next_ = -1;
    return false;
  }
  const uint32_t start = st.scan.offset() - 1;
  size_t length = 0;
  bool overflow = false;
  const bool object = next_ == '{';
  const int delimiter = skipValue(st.scan, next_, object ? buf_.get() : nullptr, cap_, length, overflow);
  ++stats_.elements;
  RemoteRec rec;
  if (!object) {
    ++stats_.bad;
  } else if (overflow) {
    // B-M7: read once more as a stream for its id, offsets, times and note hash. The scan then goes back to
    // where the bracket scan left it (after the element and its delimiter), whatever the second read did.
    const uint32_t resume = st.scan.offset();
    bool noMemory = false;
    const bool kept = parseLargeElement(bookId_, start, rec, noMemory);
    const bool back = st.source && st.source->seek(resume);
    st.scan.reset(st.source, buf_.get() + cap_, resume);
    if (!back) {
      // The list cannot be read on from here: it stays open (not complete).
      ++stats_.oversize;
      next_ = -1;
      return false;
    }
    if (kept) {
      if (rec.has(kRemotePdf)) ++stats_.pdf;
      ++stats_.large;
      ++stats_.kept;
      if (fn) fn(context, rec);
    } else if (noMemory) {
      ++stats_.oversize;
    } else {
      ++stats_.bad;
    }
  } else if (!parseElement(length, bookId_, start, rec)) {
    ++stats_.bad;
  } else {
    if (rec.has(kRemotePdf)) ++stats_.pdf;
    ++stats_.kept;
    if (fn) fn(context, rec);
  }
  next_ = -1;
  if (delimiter == ']') {
    stats_.closed = true;
  } else if (delimiter == ',') {
    next_ = st.scan.nextNonSpace();
  }
  return next_ >= 0;
}

bool ListParser::step(const RecordFn fn, void* context, const size_t maxElements) {
  for (size_t i = 0; i < maxElements; ++i) {
    if (!parseNext(fn, context)) {
      logStats();
      return false;
    }
  }
  return true;
}

ListStats ListParser::parse(ByteSource& source, const uint64_t bookId, const RecordFn fn, void* context,
                            const size_t maxKept, const StopFn stop, void* stopContext) {
  if (start(source, bookId, maxKept)) {
    while (true) {
      if (stop && stop(stopContext)) {
        stats_.stopped = true;
        next_ = -1;
        break;
      }
      if (!parseNext(fn, context)) break;
    }
  }
  logStats();
  return stats_;
}

void ListParser::logStats() const {
  if (stats_.oversize || stats_.large || stats_.bad || stats_.truncated || stats_.stopped) {
    LOG_INF("BFH", "List: %u elements, %u kept (%u large), %u bad, %u oversize%s%s",
            static_cast<unsigned>(stats_.elements), static_cast<unsigned>(stats_.kept),
            static_cast<unsigned>(stats_.large), static_cast<unsigned>(stats_.bad),
            static_cast<unsigned>(stats_.oversize), stats_.truncated ? ", truncated" : "",
            stats_.stopped ? ", stopped" : "");
  }
}

bool ListParser::readTexts(ByteSource& source, const uint32_t offset, RemoteTexts& out) {
  out = RemoteTexts{};
  if (!buf_ || !state_ || !source.seek(offset)) return false;
  State& st = *state_;
  Scan scan;
  scan.reset(&source, buf_.get() + cap_, offset);
  const int c = scan.next();
  if (c != '{') return false;
  size_t length = 0;
  bool overflow = false;
  skipValue(scan, c, buf_.get(), cap_, length, overflow);
  if (overflow || !st.load(buf_.get(), length, st.textsFilter)) {
    st.release();
    return false;
  }
  const JsonString quote = st.doc["quote_text"].as<JsonString>();
  if (quote.c_str()) {
    std::string raw;
    cutText(quote.c_str(), quote.size(), raw, out.quoteCut);
    out.quote = utf8ComposeNfc(raw);
    if (out.quote.size() > kMaxTextBytes)
      out.quote.resize(utf8Prefix(out.quote.data(), out.quote.size(), kMaxTextBytes));
  }
  const JsonString note = st.doc["note"].as<JsonString>();
  if (note.c_str()) cutText(note.c_str(), note.size(), out.note, out.noteCut);
  out.addedAt = isoField(st.doc["added_at"]);
  st.release();
  return true;
}

uint32_t ListParser::parseCreatedId(const char* body, const size_t length) {
  if (!body || length == 0 || !state_) return 0;
  State& st = *state_;
  uint32_t id = 0;
  if (!st.load(body, length, st.idFilter) || !readU32(st.doc["id"], id)) id = 0;
  st.release();
  return id;
}

}  // namespace hl
}  // namespace bookfusion
