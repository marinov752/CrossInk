#pragma once

// Exact conversion between CrossInk reading positions and BookFusion reading positions.
//
// BookFusion position = { chapter_index, page_position_in_book, cfi } where
// - chapter_index is the ordinal of the <itemref> in the package spine (ALL itemrefs, linear="no" included),
// - cfi is an EPUB CFI into that spine item: element steps, odd text slots, UTF-16 offsets,
// - page_position_in_book = (chapter_index + utf16Before / utf16Total) / itemrefCount, where utf16Before and
//   utf16Total count UTF-16 units of all character data inside <body> (style/script included).
//
// CrossInk position = { spine index, source offset } where the source offset is ChapterHtmlSlimParser's
// sourceTextOffset coordinate (word SourceRange.start), see BookFusionChapterWalker.h.
//
// Algorithms and test vectors are ported from crosspoint-sync (src/connectors/bookfusion-epub.ts),
// MIT License, Copyright (c) 2026 Justin Mitchell.
//
// Memory: every call allocates its parser state on the heap (about 4 KB for decode, 3 KB for encode, plus
// expat) and frees it before returning. EncodedPosition / DecodedPosition / RemotePosition are bigger than
// the 256-byte stack budget: keep them in static or heap storage.

#include <cstddef>
#include <cstdint>

#include "BookFusionCfi.h"
#include "BookFusionSource.h"
#include "BookFusionSpineMap.h"
#include "BookFusionStatus.h"

namespace bookfusion {

// GET /reading_position (filled by the sync code; cfi is optional on the server).
struct RemotePosition {
  bool hasCfi = false;
  char cfi[kMaxCfiLen + 1] = {};
  int chapterIndex = -1;
  double pagePositionInBook = 0;
  double percentage = 0;
  char updatedAt[32] = {};
};

struct EncodedPosition {
  char cfi[kMaxCfiLen + 1] = {};  // "epubcfi(/6/14!/4/2/1:0)"
  uint16_t chapterIndex = 0;      // itemref ordinal (BookFusion chapter_index)
  double pagePositionInBook = 0;  // [0, 1)
  int spineIndex = -1;            // CrossInk spine index encoded
  uint32_t sourceOffset = 0;      // source offset the CFI really points at (after snapping/clamping)
  uint32_t utf16Before = 0;
  uint32_t utf16Total = 0;
  bool clamped = false;    // the requested offset was past the chapter's last text; its last text is used
  bool bodyOnly = false;   // chapter without text: the CFI points at <body> itself
  bool truncated = false;  // malformed markup ends the chapter early (see below); utf16Total counts up to it
};

// sourceOffset is the codepoint the reader should show:
// - normally the next non-whitespace, source-counted, (approximately) layout-visible codepoint at or after the
//   CFI point, so sourceOffset >= rawSourceOffset;
// - when no such codepoint follows the point (chapter end "/N!/5:0", a point in trailing hidden text such as an
//   EPUB 3 nav page-list, or a truncated chapter) it falls back to the LAST such codepoint before the point:
//   resolvedBackward is true and sourceOffset < rawSourceOffset.
struct DecodedPosition {
  int spineIndex = -1;              // CrossInk spine index
  uint16_t chapterIndex = 0;        // itemref ordinal from the CFI
  uint32_t sourceOffset = 0;        // resolved codepoint (see above)
  uint32_t rawSourceOffset = 0;     // the CFI point itself (count of source codepoints before it)
  uint32_t layoutOffsetApprox = 0;  // approximation of ChapterHtmlSlimParser visibleTextOffset at sourceOffset
  uint16_t paragraphIndex = 0;      // <p> count before the resolved point (xpathParagraphIndex)
  char anchorId[64] = {};           // last id attribute before the resolved point ("" when none)
  float chapterFraction = 0;        // utf16 before the resolved point / utf16 total (BookFusion's own measure)
  float layoutFraction = 0;         // layoutOffsetApprox / approximate visible length of the chapter
  bool chapterEnd = false;          // "/N!/5:0"-style point after <body>
  bool textFound = false;           // false: the chapter has no visible text (offsets are 0)
  bool resolvedBackward = false;    // sourceOffset is the last visible codepoint BEFORE the point (see above)
  bool truncated = false;           // malformed markup ends the chapter early; fractions are relative to it
};

// Builds the map from the package document of `source`. Unsupported for split books (see below).
Status buildSpineCfiMap(ChapterSource& source, SpineCfiMap& map);

// Ok when `map` can be used to convert positions of `source`:
// Unsupported for web-optimizer split books (their spine and element structure differ from the
// original book BookFusion knows), EditionMismatch when the map's CrossInk spine count differs from the
// book's (stale cached map), ParseError when the map is invalid.
Status checkSpineCfiMap(const ChapterSource& source, const SpineCfiMap& map);

// Malformed chapters: ChapterHtmlSlimParser lays out an XHTML chapter up to its first XML error (then a
// warning page). The conversions do the same: the chapter ends at the error (truncated = true). Positions
// before the error convert normally; a CFI that points after it is ParseError (the reader should not move).

// CrossInk position -> BookFusion position. One streaming pass over spine item `spineIndex` up to </body>.
// - chapterStart: the first visible codepoint of the chapter (sourceOffset ignored); a text-less chapter
//   gives the body-only CFI "epubcfi(/6/N!/4)".
// - otherwise: the codepoint at `sourceOffset`; ASCII whitespace snaps forward to the next codepoint;
//   offsets past the end (or past a markup error) use the last non-whitespace codepoint (clamped = true).
// Errors: Unsupported, EditionMismatch (spine item dropped from the BookFusion spine / stale map),
// NotFound (spineIndex out of range), ReadFailed, ParseError (no <body> before a markup error), TooDeep,
// NoMemory.
Status encode(ChapterSource& source, const SpineCfiMap& map, int spineIndex, bool chapterStart, uint32_t sourceOffset,
              EncodedPosition& out);

// BookFusion CFI -> CrossInk position. A range CFI decodes to its start. Verifies the package step, the
// itemref step and every [id] assertion (id or xml:id; percent-encoded or '^'-escaped forms accepted).
// Errors: BadCfi, EditionMismatch, AssertionMismatch, NotFound, OutOfRange, SurrogateSplit, TooDeep,
// Unsupported, ReadFailed, ParseError (also: the point lies after a markup error), NoMemory.
Status decode(ChapterSource& source, const SpineCfiMap& map, const char* cfi, DecodedPosition& out);

// Source-offset range [start, end) of one spine item -> range CFI "epubcfi(/6/N!/shared,/s:o,/s:o)" (for
// highlights). No whitespace snapping or clamping: OutOfRange when either end is outside the chapter text,
// ParseError when an end lies after a markup error. The result always parses back with decodeRange.
Status encodeRange(ChapterSource& source, const SpineCfiMap& map, int spineIndex, uint32_t start, uint32_t end,
                   char* cfiOut, size_t cfiCap);

// Range CFI -> [start, end) source offsets (raw, not snapped). BadCfi for a point CFI.
Status decodeRange(ChapterSource& source, const SpineCfiMap& map, const char* cfi, int& spineIndex, uint32_t& start,
                   uint32_t& end);

// (chapterIndex + utf16Before / utf16Total) / itemrefCount; 0 when the map is empty.
double pagePositionInBook(const SpineCfiMap& map, int chapterIndex, uint32_t utf16Before, uint32_t utf16Total);

// Weak plausibility check of a remote (chapter_index, page_position_in_book) pair against this book:
// chapterIndex must be a valid itemref ordinal and ppib * itemrefCount - chapterIndex must lie in [0, 1]
// (small tolerance). A different edition with a similar itemref count can still pass: it detects gross
// mismatches only. When the remote position has a CFI, decode() is the real check (package/itemref steps and
// the [id] assertions).
bool remoteEditionPlausible(const SpineCfiMap& map, int chapterIndex, double pagePositionInBook);

// remoteEditionPlausible plus, when hasCfi, a syntax check of the CFI and that its itemref step names the
// same itemref ordinal as chapterIndex and its package step matches. Reads no chapter bytes.
bool remoteEditionPlausible(const SpineCfiMap& map, const RemotePosition& remote);

}  // namespace bookfusion
