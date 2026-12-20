#pragma once

// BookFusion HTTP API: request builders and response parsers (no HTTP here).
//
// The transport (src/bookfusion) sends the requests and hands the status code
// and body to the parsers below. Every request needs
//   Accept: kAcceptHeader
// authenticated ones also
//   Authorization: Bearer <token>
// and bodies are JSON (Content-Type: kContentType). Never log the token.
//
// Shapes verified against the live API on 2026-12-17 (see DESIGN.md §2):
//   GET  /api/user/books/{id}/reading_position -> 200 {chapter_index,
//        page_position_in_book, percentage, cfi?, updated_at}; 404
//        {"code":"not_found"} for "no position" and for an unknown id alike.
//   POST /api/user/books/{id}/reading_position {percentage, chapter_index,
//        page_position_in_book, cfi} -> any 2xx; `updated_at` read if present.
//   POST /api/user/books/search {query, per_page, page} -> top-level array
//        (pagination in headers, ignored here). {books:[...]} and
//        {results:[...]} are accepted defensively (as crosspoint-sync's
//        extractBooks does, MIT, Justin Mitchell).
//   401 has an empty text/html body.
//
// All structs below are large (CFI buffers): allocate them on the heap or as
// statics, never on a task stack.

#include <cstddef>
#include <cstdint>

namespace bookfusion {
namespace api {

inline constexpr char kBaseUrl[] = "https://www.bookfusion.com";
inline constexpr char kAcceptHeader[] = "application/json; api_version=10";
inline constexpr char kContentType[] = "application/json";
inline constexpr char kUserAgent[] = "CrossInk-BookFusion";
inline constexpr char kSearchPath[] = "/api/user/books/search";

inline constexpr size_t kMaxCfiLength = 512;                 // characters, without the terminator
inline constexpr size_t kCfiBufferSize = kMaxCfiLength + 1;  // 513
inline constexpr size_t kTimestampBufferSize = 40;           // raw updated_at text
inline constexpr size_t kPathBufferSize = 64;                // reading_position path
inline constexpr size_t kUrlBufferSize = 96;                 // base URL + path
inline constexpr size_t kPositionBodyBufferSize = 1200;      // worst case for a 512-char CFI
inline constexpr size_t kMaxSearchQueryBytes = 256;          // longer titles are cut (UTF-8 safe)
inline constexpr size_t kSearchBodyBufferSize = 2 * kMaxSearchQueryBytes + 64;
inline constexpr size_t kMaxResponseBytes = 32 * 1024;  // transport cap for any reply
inline constexpr uint16_t kDefaultSearchPerPage = 20;
inline constexpr size_t kMaxSearchCandidates = 20;
inline constexpr size_t kTitleBufferSize = 192;
inline constexpr size_t kAuthorsBufferSize = 192;
inline constexpr size_t kFormatBufferSize = 16;

// Error classification shared by every endpoint.
enum class ResultKind : uint8_t {
  Ok,            // 2xx and the body was usable
  NotFound,      // 404 (reading_position: no position OR unknown/deleted id; identical bodies)
  Unauthorized,  // 401: token missing/revoked -> account needsRelink, stop all automatic sync
  Retryable,     // 408, 429, 5xx: try again later
  Network,       // transport failure (httpStatus <= 0): try again later
  Rejected,      // any other status (1xx/3xx/400/403/406/422...): not retryable as is
  Malformed,     // 2xx but the body is not the expected JSON (or exceeded the parse cap)
};
const char* resultKindName(ResultKind kind);
// Status-only classification; a 2xx maps to Ok (the parsers may turn it into Malformed).
ResultKind classifyHttpStatus(int httpStatus);
// Retryable and Network: keep pending work, retry on a later trigger.
bool isRetryable(ResultKind kind);

// ---- ids, paths, timestamps -------------------------------------------------

// "10000001" -> 10000001. Accepts 1-15 ASCII digits, value > 0.
bool parseBookId(const char* text, uint64_t& out);
// Decimal text of the id. Returns the length, 0 when out is too small or id is 0.
size_t formatBookId(uint64_t bookId, char* out, size_t outSize);
// "/api/user/books/<id>/reading_position" (GET and POST share it).
bool readingPositionPath(uint64_t bookId, char* out, size_t outSize);
// kBaseUrl + path.
bool buildUrl(const char* path, char* out, size_t outSize);

// ISO-8601 to Unix seconds (UTC). Accepts "2026-12-17T15:47:33Z", a space
// instead of 'T', fractional seconds, "+HH:MM"/"+HHMM"/"+HH" offsets, a
// " UTC" suffix, and no zone (read as UTC). False for anything else.
bool parseTimestamp(const char* text, int64_t& epochSeconds);
// Same, also returning the fractional part in nanoseconds (digits past the
// ninth are ignored; 0 without a fraction).
bool parseTimestamp(const char* text, int64_t& epochSeconds, uint32_t& nanoseconds);
// Equality of two updated_at values: by instant (including any sub-second
// digits, so ".100Z" and ".900Z" differ) when both parse, else byte equality.
// Two empty strings are equal; empty vs non-empty is not.
bool sameTimestamp(const char* a, const char* b);

// "epubcfi(...)", at most kMaxCfiLength characters, no control characters.
bool isValidCfi(const char* cfi);
// FNV-1a 32 of a CFI's text (nullptr or "" for "no CFI"). Never 0, so 0 can
// mean "unknown" where a fingerprint is stored.
uint32_t cfiFingerprint(const char* cfi);

// ---- request bodies ---------------------------------------------------------

struct PositionPayload {
  const char* cfi = nullptr;        // required, see isValidCfi()
  uint32_t chapterIndex = 0;        // itemref ordinal (0-based), NOT CrossInk's spine index when they differ
  double pagePositionInBook = 0.0;  // clamped to 0..1
  double percentage = 0.0;          // clamped to 0..100, floored to 4 decimals (as KOReader does)
};
// {"percentage":11.2557,"chapter_index":17,"page_position_in_book":0.150298214,"cfi":"epubcfi(...)"}
// False (logged) for an invalid CFI, non-finite numbers or a too-small buffer.
bool buildReadingPositionBody(const PositionPayload& payload, char* out, size_t outSize, size_t* outLength = nullptr);
// {"query":"<title>","per_page":20,"page":1}. The query is cut to
// kMaxSearchQueryBytes at a UTF-8 boundary. perPage is clamped to
// 1..kMaxSearchCandidates, page to >= 1.
bool buildSearchBody(const char* query, uint16_t perPage, uint16_t page, char* out, size_t outSize,
                     size_t* outLength = nullptr);

// ---- responses --------------------------------------------------------------

struct ReadingPosition {
  // True when the server holds a usable position: a JSON object whose
  // updated_at parses. A 2xx object without any position field (cfi,
  // chapter_index, page_position_in_book, percentage) is Ok with present ==
  // false ("no position"). Position fields without a usable updated_at are
  // Malformed instead: the push guard must never treat a real remote position
  // it cannot date as "nothing there" and overwrite it.
  bool present = false;
  bool hasCfi = false;       // false when absent, null, not a string or not a valid CFI
  bool cfiRejected = false;  // a cfi value was there but unusable (too long, not "epubcfi(...)")
  bool hasChapterIndex = false;
  bool hasPagePosition = false;  // false for legacy page numbers (>= 1)
  bool hasPercentage = false;
  int32_t chapterIndex = 0;
  double pagePositionInBook = 0.0;
  double percentage = 0.0;  // BookFusion's own number (0..100); never show it as CrossInk's percent
  int64_t updatedAtEpoch = 0;
  char updatedAt[kTimestampBufferSize] = {};  // verbatim from the server
  char cfi[kCfiBufferSize] = {};
  void clear();
};

struct PostResponse {
  bool hasUpdatedAt = false;
  int64_t updatedAtEpoch = 0;
  char updatedAt[kTimestampBufferSize] = {};
  // cfiFingerprint() of the cfi the server echoed back (its own stored text),
  // 0 when the body holds no valid cfi.
  uint32_t cfiHash = 0;
  void clear();
};

struct SearchCandidate {
  uint64_t id = 0;
  bool titleTruncated = false;    // a truncated title can never be an exact match
  bool authorsTruncated = false;  // not every author fitted
  uint8_t authorCount = 0;
  char title[kTitleBufferSize] = {};
  char authors[kAuthorsBufferSize] = {};  // names separated by '\n'
  char format[kFormatBufferSize] = {};    // e.g. "epub"
  void clear();
};

// GET reading_position. `out` is cleared first. 404 -> NotFound, 401 ->
// Unauthorized, 2xx non-object/invalid JSON -> Malformed, 2xx with position
// fields but no usable updated_at -> Malformed (see ReadingPosition::present).
ResultKind parseReadingPosition(int httpStatus, const char* body, size_t bodyLength, ReadingPosition& out);
// POST reading_position. Any 2xx is Ok whatever the body; updated_at (and the
// echoed cfi's fingerprint) are taken when the body is a JSON object holding them.
ResultKind parsePostResponse(int httpStatus, const char* body, size_t bodyLength, PostResponse& out);
// POST books/search. Keeps id, title, authors and format only (summaries and
// the rest are filtered out while parsing). Entries without a valid id or a
// string title are skipped. Stops at `capacity` entries; `count` = kept.
// Retryable also when the device is out of memory for the parse.
ResultKind parseSearchResults(int httpStatus, const char* body, size_t bodyLength, SearchCandidate* out,
                              size_t capacity, size_t& count);

}  // namespace api
}  // namespace bookfusion
