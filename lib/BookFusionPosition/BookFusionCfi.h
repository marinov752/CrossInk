#pragma once

// EPUB CFI parsing and formatting for BookFusion reading positions.
//
// Parts of the grammar, the range rule and the formatting are ported from
// crosspoint-sync (src/connectors/bookfusion-epub.ts: cfiPaths, cfiElement,
// textPoint, epubRangeCfi), MIT License, Copyright (c) 2026 Justin Mitchell.
//
// The grammar is deliberately more tolerant than that reference, because
// BookFusion's own readers write shapes it rejects:
// - an offset may follow an EVEN step ("/4/2:7" = offset into that element's text content);
// - an odd step may sit directly under <html> ("/6/14!/5:0" = chapter end);
// - id assertions may be percent-encoded (encodeURIComponent style) on top of '^' escaping;
// - every step may carry an assertion, so CFIs up to kMaxCfiLen characters are accepted.
//
// Everything here is pure: no Epub, no expat, no heap. ParsedCfi is about 1.6 KB, so callers keep it in
// static or heap storage, never on a task stack.

#include <cstddef>
#include <cstdint>

namespace bookfusion {

constexpr size_t kMaxCfiLen = 512;    // characters, excluding the terminating NUL
constexpr uint8_t kMaxCfiSteps = 64;  // content steps of a point (range: parent + start local)
// Steps of a range's end local. As many as a point may have: a range whose shared parent is the body can end
// as deep as any point (encodeRange output must always parse back).
constexpr uint8_t kMaxCfiRangeEndSteps = kMaxCfiSteps;

// Distinct reasons a CFI string is rejected. All of them map to Status::BadCfi in the high-level API.
enum class CfiError : uint8_t {
  None,
  Null,                   // null input
  TooLong,                // more than kMaxCfiLen characters
  NotCfi,                 // missing "epubcfi(" prefix or ")" suffix
  BadStep,                // "/" not followed by a positive integer without leading zeros
  NumberOverflow,         // more than 9 digits in a step or an offset
  SpatialOffset,          // "@x:y" (image coordinates) is not supported
  TemporalOffset,         // "~t" (media time) is not supported
  StepAfterOffset,        // "/1:0/2"
  OddStepNotLast,         // "/1/2": an odd (text) step must end its path
  MissingIndirection,     // no "!" between the package path and the content path
  BadPackagePath,         // the package path is not exactly two even steps without offsets
  ExtraIndirection,       // a second "!" (also inside a range local)
  BadRange,               // a range must have exactly two locals: parent,start,end
  EmptyRangePart,         // ",," or a missing local
  OffsetBeforeRange,      // the parent path of a range ends in an offset
  UnterminatedAssertion,  // "[" without its closing "]"
  TooManySteps,           // more than kMaxCfiSteps (or kMaxCfiRangeEndSteps) steps
  UnexpectedChar,         // anything else (whitespace, letters, stray ':' ...)
};

const char* cfiErrorName(CfiError error);

// One CFI step. `assertPos`/`assertLen` slice the raw (still escaped) assertion text out of ParsedCfi::text;
// assertLen == 0 means "no assertion".
struct CfiStep {
  uint32_t index = 0;
  uint16_t assertPos = 0;
  uint16_t assertLen = 0;
};

struct ParsedCfi {
  char text[kMaxCfiLen + 1] = {};  // owned copy of the input, so assertion slices stay valid
  uint16_t length = 0;
  CfiStep packageStep;  // step of <spine> under <package>
  CfiStep itemStep;     // step of the <itemref> under <spine>
  // Content path (after "!"). For a point: all of its steps. For a range: the parent path followed by the
  // start local, so steps[0 .. parentCount + startLocalCount) is always the range START point.
  CfiStep steps[kMaxCfiSteps];
  CfiStep endSteps[kMaxCfiRangeEndSteps];  // range end local
  uint8_t parentCount = 0;                 // point: number of steps; range: parent path steps
  uint8_t startLocalCount = 0;
  uint8_t endLocalCount = 0;
  bool isRange = false;
  bool startHasOffset = false;  // point offset, or the range start local's offset
  bool endHasOffset = false;
  uint32_t startOffset = 0;  // UTF-16 code units
  uint32_t endOffset = 0;
};

// Read-only view of one point of a parsed CFI (its start, or a range's end) as one sequence of content steps.
struct CfiPointRef {
  const ParsedCfi* cfi = nullptr;
  const CfiStep* head = nullptr;  // first `headCount` steps
  const CfiStep* tail = nullptr;  // then `tailCount` steps (range end local)
  uint8_t headCount = 0;
  uint8_t tailCount = 0;
  bool hasOffset = false;
  uint32_t offset = 0;

  uint8_t stepCount() const { return static_cast<uint8_t>(headCount + tailCount); }
  const CfiStep& step(uint8_t i) const { return i < headCount ? head[i] : tail[i - headCount]; }
};

// Parses `cfi` into `out` (which owns a copy of the text). Ranges keep both locals; positions use the start.
CfiError parseCfi(const char* cfi, ParsedCfi& out);

CfiPointRef cfiStartPoint(const ParsedCfi& cfi);
CfiPointRef cfiEndPoint(const ParsedCfi& cfi);  // == start for a point CFI

// Compares a step's id assertion with an attribute value. The assertion's id part ends at its first unescaped
// ';' (parameters such as ";s=b" are ignored) and is '^'-unescaped. It matches when it equals `value` as is,
// or after percent-decoding (BookFusion's web reader writes encodeURIComponent-style ids).
// A step without assertion matches everything.
bool cfiAssertionMatches(const ParsedCfi& cfi, const CfiStep& step, const char* value);

// FNV-1a 32-bit hashes of a step's id assertion: as is (unescaped) and percent-decoded. Used against
// SpineCfiMap's stored idref hashes. Both are fnv1a32Empty() when the step has no assertion.
void cfiAssertionHashes(const ParsedCfi& cfi, const CfiStep& step, uint32_t& plainHash, uint32_t& decodedHash);

// FNV-1a 32-bit (offset basis 2166136261, prime 16777619).
constexpr uint32_t fnv1a32Empty() { return 2166136261u; }
uint32_t fnv1a32(const char* data, size_t len, uint32_t hash = fnv1a32Empty());

// A point to emit: content steps from the body step down to the element that holds the text slot.
struct CfiOutPoint {
  const uint32_t* steps = nullptr;  // steps[0] = body step under the root element
  uint8_t stepCount = 0;
  bool hasSlot = false;  // false: element-only point (e.g. the body-only chapter-start CFI)
  uint32_t slot = 0;     // odd text slot under the last step
  uint32_t offset = 0;   // UTF-16 offset in that slot
};

// Writes "epubcfi(/P/I!/s0/.../slot:offset)" (no assertions; the reference format BookFusion accepts).
// Returns the length written (NUL-terminated), or 0 when `cap` is too small.
size_t formatPointCfi(char* out, size_t cap, uint32_t packageStep, uint32_t itemStep, const CfiOutPoint& point);

// Writes "epubcfi(/P/I!/shared,/startTail,/endTail)" with the longest shared element path, as
// crosspoint-sync's epubRangeCfi does. Both points need a text slot. Returns the length or 0.
size_t formatRangeCfi(char* out, size_t cap, uint32_t packageStep, uint32_t itemStep, const CfiOutPoint& start,
                      const CfiOutPoint& end);

}  // namespace bookfusion
