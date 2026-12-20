#include "BookFusionApi.h"

#include <ArduinoJson.h>
#include <Logging.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "BookFusionJson.h"

namespace bookfusion {
namespace api {

namespace {
// Parse caps (live JSON memory, not wire bytes; upper bounds, nothing is
// reserved). ArduinoJson allocates variant slots in pools of 1 KiB on 32-bit
// targets (4 KiB on 64-bit hosts), so a cap must hold at least one pool plus
// the strings. A reading position is ~10 nodes; 20 filtered search hits keep
// ~6 KiB of titles/authors.
constexpr size_t kPositionParseCap = 8 * 1024;
constexpr size_t kSearchParseCap = 24 * 1024;

bool isDigit(const char c) { return c >= '0' && c <= '9'; }

bool readDigits(const char*& p, const int count, int& value) {
  value = 0;
  for (int i = 0; i < count; ++i) {
    if (!isDigit(p[i])) return false;
    value = value * 10 + (p[i] - '0');
  }
  p += count;
  return true;
}

bool isLeapYear(const int year) { return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0; }

int daysInMonth(const int year, const int month) {
  static const uint8_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return month == 2 && isLeapYear(year) ? 29 : kDays[month - 1];
}

// Days since 1970-01-01 for a proleptic Gregorian date (H. Hinnant's algorithm).
int64_t daysFromCivil(int year, const int month, const int day) {
  year -= month <= 2 ? 1 : 0;
  const int64_t era = (year >= 0 ? year : year - 399) / 400;
  const int64_t yoe = year - era * 400;
  const int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

// Bounded output buffer for request bodies; once a write fails, ok stays false.
struct BodyWriter {
  char* out;
  size_t capacity;
  size_t length = 0;
  bool ok = true;

  BodyWriter(char* buffer, const size_t size) : out(buffer), capacity(size) {
    if (capacity == 0) {
      ok = false;
    } else {
      out[0] = '\0';
    }
  }
  void raw(const char* text, const size_t count) {
    if (!ok) return;
    if (count >= capacity - length) {
      ok = false;
      return;
    }
    std::memcpy(out + length, text, count);
    length += count;
    out[length] = '\0';
  }
  void raw(const char* text) { raw(text, std::strlen(text)); }
  // JSON string literal of the first `count` bytes of text (UTF-8 passes through).
  void string(const char* text, const size_t count) {
    raw("\"", 1);
    for (size_t i = 0; i < count && ok; ++i) {
      const unsigned char c = static_cast<unsigned char>(text[i]);
      if (c == '"' || c == '\\') {
        const char escaped[2] = {'\\', static_cast<char>(c)};
        raw(escaped, 2);
      } else if (c < 0x20 || c == 0x7F) {
        char escaped[8];
        const int n = std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
        raw(escaped, static_cast<size_t>(n));
      } else {
        const char plain = static_cast<char>(c);
        raw(&plain, 1);
      }
    }
    raw("\"", 1);
  }
  // Fixed-point number with trailing zeros (and a bare '.') removed.
  void number(const double value, const int decimals) {
    char text[40];
    const int n = std::snprintf(text, sizeof(text), "%.*f", decimals, value);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(text)) {
      ok = false;
      return;
    }
    size_t end = static_cast<size_t>(n);
    if (std::memchr(text, '.', end)) {
      while (end > 0 && text[end - 1] == '0') --end;
      if (end > 0 && text[end - 1] == '.') --end;
    }
    raw(text, end);
  }
  void integer(const uint32_t value) {
    char text[16];
    const int n = std::snprintf(text, sizeof(text), "%lu", static_cast<unsigned long>(value));
    raw(text, static_cast<size_t>(n));
  }
};

// Longest prefix of text (<= limit bytes) ending on a UTF-8 boundary.
size_t utf8Cut(const char* text, const size_t length, const size_t limit) {
  if (length <= limit) return length;
  size_t end = limit;
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
  return end;
}

bool readNonNegativeInt(JsonVariantConst value, int32_t& out) {
  if (value.is<int64_t>()) {
    const int64_t v = value.as<int64_t>();
    if (v < 0 || v > INT32_MAX) return false;
    out = static_cast<int32_t>(v);
    return true;
  }
  if (value.is<double>()) {
    const double v = value.as<double>();
    if (!std::isfinite(v) || v < 0 || v > INT32_MAX || std::floor(v) != v) return false;
    out = static_cast<int32_t>(v);
    return true;
  }
  return false;
}

bool readFiniteInRange(JsonVariantConst value, const double low, const double high, double& out) {
  if (!value.is<double>()) return false;
  const double v = value.as<double>();
  if (!std::isfinite(v) || v < low || v > high) return false;
  out = v;
  return true;
}

// Reads updated_at into a verbatim copy plus epoch seconds.
bool readTimestamp(JsonVariantConst value, char* out, const size_t outSize, int64_t& epoch) {
  bool truncated = false;
  if (!json::copyString(value, out, outSize, &truncated) || truncated || !parseTimestamp(out, epoch)) {
    out[0] = '\0';
    epoch = 0;
    return false;
  }
  return true;
}

const char* skipWhitespace(const char* p, const char* end) {
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
  return p;
}

void appendAuthor(SearchCandidate& candidate, const char* name, size_t& used) {
  if (!name || name[0] == '\0') return;
  const size_t length = std::strlen(name);
  const size_t separator = candidate.authorCount > 0 ? 1 : 0;
  if (std::memchr(name, '\n', length) || separator + length >= sizeof(candidate.authors) - used) {
    candidate.authorsTruncated = true;
    return;
  }
  if (separator) candidate.authors[used++] = '\n';
  std::memcpy(candidate.authors + used, name, length);
  used += length;
  candidate.authors[used] = '\0';
  if (candidate.authorCount < UINT8_MAX) ++candidate.authorCount;
}

// Kept out of line (here and below) so callers stay inside the 256-byte frame budget.
[[gnu::noinline]] void readAuthors(JsonVariantConst authors, SearchCandidate& candidate) {
  size_t used = 0;
  candidate.authors[0] = '\0';
  const auto addOne = [&](JsonVariantConst entry) {
    if (entry.is<const char*>()) {
      appendAuthor(candidate, entry.as<const char*>(), used);
    } else if (entry["name"].is<const char*>()) {
      appendAuthor(candidate, entry["name"].as<const char*>(), used);
    }
  };
  if (authors.is<JsonArrayConst>()) {
    for (JsonVariantConst entry : authors.as<JsonArrayConst>()) addOne(entry);
  } else {
    addOne(authors);
  }
}
}  // namespace

const char* resultKindName(const ResultKind kind) {
  switch (kind) {
    case ResultKind::Ok:
      return "ok";
    case ResultKind::NotFound:
      return "not_found";
    case ResultKind::Unauthorized:
      return "unauthorized";
    case ResultKind::Retryable:
      return "retryable";
    case ResultKind::Network:
      return "network";
    case ResultKind::Rejected:
      return "rejected";
    case ResultKind::Malformed:
      return "malformed";
  }
  return "unknown";
}

ResultKind classifyHttpStatus(const int httpStatus) {
  if (httpStatus <= 0) return ResultKind::Network;
  if (httpStatus >= 200 && httpStatus < 300) return ResultKind::Ok;
  if (httpStatus == 401) return ResultKind::Unauthorized;
  if (httpStatus == 404) return ResultKind::NotFound;
  if (httpStatus == 408 || httpStatus == 429 || (httpStatus >= 500 && httpStatus < 600)) return ResultKind::Retryable;
  return ResultKind::Rejected;
}

bool isRetryable(const ResultKind kind) { return kind == ResultKind::Retryable || kind == ResultKind::Network; }

bool parseBookId(const char* text, uint64_t& out) {
  out = 0;
  if (!text) return false;
  uint64_t value = 0;
  size_t digits = 0;
  for (const char* p = text; *p; ++p) {
    if (!isDigit(*p) || ++digits > 15) return false;
    value = value * 10 + static_cast<uint64_t>(*p - '0');
  }
  if (digits == 0 || value == 0) return false;
  out = value;
  return true;
}

size_t formatBookId(const uint64_t bookId, char* out, const size_t outSize) {
  if (!out || outSize == 0) return 0;
  out[0] = '\0';
  if (bookId == 0) return 0;
  const int n = std::snprintf(out, outSize, "%llu", static_cast<unsigned long long>(bookId));
  if (n <= 0 || static_cast<size_t>(n) >= outSize) {
    out[0] = '\0';
    return 0;
  }
  return static_cast<size_t>(n);
}

bool readingPositionPath(const uint64_t bookId, char* out, const size_t outSize) {
  if (!out || outSize == 0) return false;
  out[0] = '\0';
  if (bookId == 0) return false;
  const int n =
      std::snprintf(out, outSize, "/api/user/books/%llu/reading_position", static_cast<unsigned long long>(bookId));
  if (n <= 0 || static_cast<size_t>(n) >= outSize) {
    out[0] = '\0';
    return false;
  }
  return true;
}

bool buildUrl(const char* path, char* out, const size_t outSize) {
  if (!out || outSize == 0) return false;
  out[0] = '\0';
  if (!path || path[0] != '/') return false;
  const int n = std::snprintf(out, outSize, "%s%s", kBaseUrl, path);
  if (n <= 0 || static_cast<size_t>(n) >= outSize) {
    out[0] = '\0';
    return false;
  }
  return true;
}

bool parseTimestamp(const char* text, int64_t& epochSeconds) {
  uint32_t nanoseconds = 0;
  return parseTimestamp(text, epochSeconds, nanoseconds);
}

bool parseTimestamp(const char* text, int64_t& epochSeconds, uint32_t& nanoseconds) {
  epochSeconds = 0;
  nanoseconds = 0;
  if (!text) return false;
  const char* p = text;
  int year, month, day, hour, minute, second;
  if (!readDigits(p, 4, year) || *p++ != '-' || !readDigits(p, 2, month) || *p++ != '-' || !readDigits(p, 2, day)) {
    return false;
  }
  if (*p != 'T' && *p != 't' && *p != ' ') return false;
  ++p;
  if (!readDigits(p, 2, hour) || *p++ != ':' || !readDigits(p, 2, minute) || *p++ != ':' || !readDigits(p, 2, second)) {
    return false;
  }
  if (month < 1 || month > 12 || day < 1 || day > daysInMonth(year, month) || hour > 23 || minute > 59 || second > 60) {
    return false;
  }
  uint32_t fraction = 0;
  if (*p == '.' || *p == ',') {
    ++p;
    if (!isDigit(*p)) return false;
    int digits = 0;
    for (; isDigit(*p); ++p) {
      if (digits == 9) continue;  // below a nanosecond: ignored
      fraction = fraction * 10 + static_cast<uint32_t>(*p - '0');
      ++digits;
    }
    for (; digits < 9; ++digits) fraction *= 10;
  }
  int offsetSeconds = 0;
  if (*p == 'Z' || *p == 'z') {
    ++p;
  } else if (*p == '+' || *p == '-') {
    const int sign = *p == '-' ? -1 : 1;
    ++p;
    int offsetHours = 0;
    int offsetMinutes = 0;
    if (!readDigits(p, 2, offsetHours)) return false;
    if (*p == ':') ++p;
    if (isDigit(*p) && !readDigits(p, 2, offsetMinutes)) return false;
    if (offsetHours > 23 || offsetMinutes > 59) return false;
    offsetSeconds = sign * (offsetHours * 3600 + offsetMinutes * 60);
  } else if (std::strcmp(p, " UTC") == 0) {
    p += 4;
  }
  if (*p != '\0') return false;
  epochSeconds = daysFromCivil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second - offsetSeconds;
  nanoseconds = fraction;
  return true;
}

bool sameTimestamp(const char* a, const char* b) {
  const char* left = a ? a : "";
  const char* right = b ? b : "";
  if (left[0] == '\0' || right[0] == '\0') return left[0] == right[0];
  int64_t leftEpoch = 0;
  int64_t rightEpoch = 0;
  uint32_t leftNanos = 0;
  uint32_t rightNanos = 0;
  if (parseTimestamp(left, leftEpoch, leftNanos) && parseTimestamp(right, rightEpoch, rightNanos)) {
    return leftEpoch == rightEpoch && leftNanos == rightNanos;
  }
  return std::strcmp(left, right) == 0;
}

bool isValidCfi(const char* cfi) {
  if (!cfi) return false;
  static constexpr char kPrefix[] = "epubcfi(";
  constexpr size_t kPrefixLength = sizeof(kPrefix) - 1;
  const size_t length = std::strlen(cfi);
  if (length <= kPrefixLength + 1 || length > kMaxCfiLength) return false;
  if (std::strncmp(cfi, kPrefix, kPrefixLength) != 0 || cfi[length - 1] != ')') return false;
  for (size_t i = 0; i < length; ++i) {
    const unsigned char c = static_cast<unsigned char>(cfi[i]);
    if (c < 0x20 || c == 0x7F) return false;
  }
  return true;
}

uint32_t cfiFingerprint(const char* cfi) {
  uint32_t hash = 2166136261u;
  for (const char* p = cfi ? cfi : ""; *p; ++p) {
    hash ^= static_cast<unsigned char>(*p);
    hash *= 16777619u;
  }
  return hash == 0 ? 1u : hash;
}

// Field by field so no ~600-byte temporary lands on the stack.
void ReadingPosition::clear() {
  present = false;
  hasCfi = false;
  cfiRejected = false;
  hasChapterIndex = false;
  hasPagePosition = false;
  hasPercentage = false;
  chapterIndex = 0;
  pagePositionInBook = 0.0;
  percentage = 0.0;
  updatedAtEpoch = 0;
  updatedAt[0] = '\0';
  cfi[0] = '\0';
}

void SearchCandidate::clear() {
  id = 0;
  titleTruncated = false;
  authorsTruncated = false;
  authorCount = 0;
  title[0] = '\0';
  authors[0] = '\0';
  format[0] = '\0';
}

void PostResponse::clear() {
  hasUpdatedAt = false;
  updatedAtEpoch = 0;
  updatedAt[0] = '\0';
  cfiHash = 0;
}

bool buildReadingPositionBody(const PositionPayload& payload, char* out, const size_t outSize, size_t* outLength) {
  if (outLength) *outLength = 0;
  if (!out || outSize == 0) return false;
  out[0] = '\0';
  if (!isValidCfi(payload.cfi)) {
    LOG_ERR("BFAPI", "Refusing to build a position body without a valid CFI");
    return false;
  }
  if (!std::isfinite(payload.percentage) || !std::isfinite(payload.pagePositionInBook)) {
    LOG_ERR("BFAPI", "Refusing to build a position body with non-finite numbers");
    return false;
  }
  double percentage = payload.percentage < 0.0 ? 0.0 : (payload.percentage > 100.0 ? 100.0 : payload.percentage);
  // Truncate to 4 decimals like KOReader; the epsilon keeps 11.2557 from
  // flooring to 11.2556 through binary representation error.
  percentage = std::floor(percentage * 10000.0 + 1e-6) / 10000.0;
  if (percentage > 100.0) percentage = 100.0;
  const double ppib =
      payload.pagePositionInBook < 0.0 ? 0.0 : (payload.pagePositionInBook > 1.0 ? 1.0 : payload.pagePositionInBook);

  BodyWriter writer(out, outSize);
  writer.raw("{\"percentage\":");
  writer.number(percentage, 4);
  writer.raw(",\"chapter_index\":");
  writer.integer(payload.chapterIndex);
  writer.raw(",\"page_position_in_book\":");
  writer.number(ppib, 9);
  writer.raw(",\"cfi\":");
  writer.string(payload.cfi, std::strlen(payload.cfi));
  writer.raw("}");
  if (!writer.ok) {
    out[0] = '\0';
    LOG_ERR("BFAPI", "Position body does not fit in %u bytes", static_cast<unsigned>(outSize));
    return false;
  }
  if (outLength) *outLength = writer.length;
  return true;
}

bool buildSearchBody(const char* query, uint16_t perPage, uint16_t page, char* out, const size_t outSize,
                     size_t* outLength) {
  if (outLength) *outLength = 0;
  if (!out || outSize == 0) return false;
  out[0] = '\0';
  const char* text = query ? query : "";
  if (perPage == 0) perPage = 1;
  if (perPage > kMaxSearchCandidates) perPage = static_cast<uint16_t>(kMaxSearchCandidates);
  if (page == 0) page = 1;
  const size_t length = utf8Cut(text, std::strlen(text), kMaxSearchQueryBytes);

  BodyWriter writer(out, outSize);
  writer.raw("{\"query\":");
  writer.string(text, length);
  writer.raw(",\"per_page\":");
  writer.integer(perPage);
  writer.raw(",\"page\":");
  writer.integer(page);
  writer.raw("}");
  if (!writer.ok) {
    out[0] = '\0';
    LOG_ERR("BFAPI", "Search body does not fit in %u bytes", static_cast<unsigned>(outSize));
    return false;
  }
  if (outLength) *outLength = writer.length;
  return true;
}

namespace {
// The fields of a parsed reading_position object (split out of
// parseReadingPosition to keep each stack frame small).
[[gnu::noinline]] ResultKind readPositionFields(const JsonObjectConst object, ReadingPosition& out) {
  out.present = readTimestamp(object["updated_at"], out.updatedAt, sizeof(out.updatedAt), out.updatedAtEpoch);
  if (!out.present) {
    const bool holdsPosition = !object["cfi"].isNull() || !object["chapter_index"].isNull() ||
                               !object["page_position_in_book"].isNull() || !object["percentage"].isNull();
    if (holdsPosition) {
      // A real position we cannot date: never report it as "no position"
      // (the push guard would then overwrite it unchecked).
      LOG_ERR("BFAPI", "reading_position: position without a usable updated_at");
      out.clear();
      return ResultKind::Malformed;
    }
    LOG_INF("BFAPI", "reading_position: no position fields");
    return ResultKind::Ok;
  }

  const JsonVariantConst cfi = object["cfi"];
  if (!cfi.isNull()) {
    bool truncated = false;
    if (json::copyString(cfi, out.cfi, sizeof(out.cfi), &truncated) && !truncated && isValidCfi(out.cfi)) {
      out.hasCfi = true;
    } else {
      out.cfi[0] = '\0';
      out.cfiRejected = true;
      LOG_ERR("BFAPI", "reading_position: unusable cfi");
    }
  }
  out.hasChapterIndex = readNonNegativeInt(object["chapter_index"], out.chapterIndex);
  // Values >= 1 other than exactly 1.0 are legacy page numbers (old KOReader plugin).
  out.hasPagePosition = readFiniteInRange(object["page_position_in_book"], 0.0, 1.0, out.pagePositionInBook);
  out.hasPercentage = readFiniteInRange(object["percentage"], 0.0, 100.0, out.percentage);
  if (!out.hasChapterIndex) out.chapterIndex = 0;
  if (!out.hasPagePosition) out.pagePositionInBook = 0.0;
  if (!out.hasPercentage) out.percentage = 0.0;
  return ResultKind::Ok;
}
}  // namespace

ResultKind parseReadingPosition(const int httpStatus, const char* body, const size_t bodyLength, ReadingPosition& out) {
  out.clear();
  const ResultKind kind = classifyHttpStatus(httpStatus);
  if (kind != ResultKind::Ok) return kind;

  JsonDocument filter;
  filter["chapter_index"] = true;
  filter["page_position_in_book"] = true;
  filter["percentage"] = true;
  filter["cfi"] = true;
  filter["updated_at"] = true;
  json::BoundedAllocator allocator(kPositionParseCap);
  JsonDocument doc(&allocator);
  const DeserializationError error = json::parse(doc, body, bodyLength, filter);
  if (error) {
    LOG_ERR("BFAPI", "reading_position: invalid JSON (%s)", error.c_str());
    return ResultKind::Malformed;
  }
  if (!doc.is<JsonObjectConst>()) {
    LOG_ERR("BFAPI", "reading_position: body is not an object");
    return ResultKind::Malformed;
  }
  return readPositionFields(doc.as<JsonObjectConst>(), out);
}

ResultKind parsePostResponse(const int httpStatus, const char* body, const size_t bodyLength, PostResponse& out) {
  out.clear();
  const ResultKind kind = classifyHttpStatus(httpStatus);
  if (kind != ResultKind::Ok) return kind;
  if (!body || bodyLength == 0) return ResultKind::Ok;

  JsonDocument filter;
  filter["updated_at"] = true;
  filter["cfi"] = true;
  json::BoundedAllocator allocator(kPositionParseCap);
  JsonDocument doc(&allocator);
  if (json::parse(doc, body, bodyLength, filter) || !doc.is<JsonObjectConst>()) {
    LOG_INF("BFAPI", "reading_position POST: 2xx without a JSON object body");
    return ResultKind::Ok;
  }
  out.hasUpdatedAt = readTimestamp(doc["updated_at"], out.updatedAt, sizeof(out.updatedAt), out.updatedAtEpoch);
  const JsonVariantConst cfi = doc["cfi"];
  if (cfi.is<const char*>() && isValidCfi(cfi.as<const char*>())) out.cfiHash = cfiFingerprint(cfi.as<const char*>());
  return ResultKind::Ok;
}

ResultKind parseSearchResults(const int httpStatus, const char* body, const size_t bodyLength, SearchCandidate* out,
                              const size_t capacity, size_t& count) {
  count = 0;
  const ResultKind kind = classifyHttpStatus(httpStatus);
  if (kind != ResultKind::Ok) return kind;
  if (!body || bodyLength == 0) {
    LOG_ERR("BFAPI", "books/search: empty body");
    return ResultKind::Malformed;
  }

  const char* first = skipWhitespace(body, body + bodyLength);
  JsonDocument filter;
  // One element filter applies to every element of the array. "authors" is
  // kept whole because it may hold objects ({name}) or plain strings.
  const auto describeBook = [](JsonObject element) {
    element["id"] = true;
    element["book_id"] = true;
    element["title"] = true;
    element["authors"] = true;
    element["format"] = true;
  };
  if (first < body + bodyLength && *first == '[') {
    describeBook(filter.to<JsonArray>().add<JsonObject>());
  } else if (first < body + bodyLength && *first == '{') {
    describeBook(filter["books"].to<JsonArray>().add<JsonObject>());
    describeBook(filter["results"].to<JsonArray>().add<JsonObject>());
  } else {
    LOG_ERR("BFAPI", "books/search: body is not JSON");
    return ResultKind::Malformed;
  }

  const auto parsed = json::makeBoundedDoc("BFAPI", kSearchParseCap);
  if (!parsed) return ResultKind::Retryable;  // out of memory: not the server's fault
  JsonDocument& doc = parsed->doc;
  const DeserializationError error = json::parse(doc, body, bodyLength, filter);
  if (error) {
    LOG_ERR("BFAPI", "books/search: invalid JSON (%s)", error.c_str());
    return ResultKind::Malformed;
  }
  JsonArrayConst books;
  if (doc.is<JsonArrayConst>()) {
    books = doc.as<JsonArrayConst>();
  } else if (doc["books"].is<JsonArrayConst>()) {
    books = doc["books"].as<JsonArrayConst>();
  } else if (doc["results"].is<JsonArrayConst>()) {
    books = doc["results"].as<JsonArrayConst>();
  } else {
    LOG_ERR("BFAPI", "books/search: no result array");
    return ResultKind::Malformed;
  }

  for (JsonVariantConst book : books) {
    if (count >= capacity || !out) break;
    if (!book.is<JsonObjectConst>()) continue;
    SearchCandidate& candidate = out[count];
    candidate.clear();
    uint64_t id = 0;
    if (!json::readBookId(book["id"], id) && !json::readBookId(book["book_id"], id)) continue;
    if (!json::copyString(book["title"], candidate.title, sizeof(candidate.title), &candidate.titleTruncated)) {
      continue;
    }
    candidate.id = id;
    readAuthors(book["authors"], candidate);
    bool formatTruncated = false;
    json::copyString(book["format"], candidate.format, sizeof(candidate.format), &formatTruncated);
    if (formatTruncated) candidate.format[0] = '\0';
    ++count;
  }
  return ResultKind::Ok;
}

}  // namespace api
}  // namespace bookfusion
