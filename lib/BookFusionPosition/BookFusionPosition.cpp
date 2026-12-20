#include "BookFusionPosition.h"

#include <Logging.h>
#include <Memory.h>

#include <cstring>

#include "BookFusionChapterWalker.h"

// Ported in part from crosspoint-sync (src/connectors/bookfusion-epub.ts: locateXPath, epubXPath,
// epubRangeCfi, epubRangeOffsets), MIT License, Copyright (c) 2026 Justin Mitchell.

namespace bookfusion {

// Every point the walker can encode (at most kMaxDepth - 1 content steps plus a text slot) must parse back:
// as a point, and as a range end local below a shared parent that is only the body step.
static_assert(ChapterWalker::kMaxDepth <= kMaxCfiSteps, "encoded points must fit ParsedCfi::steps");
static_assert(ChapterWalker::kMaxDepth <= kMaxCfiRangeEndSteps, "encoded range ends must fit ParsedCfi::endSteps");

namespace {

// Tolerance for remoteEditionPlausible: BookFusion rounds ppib to ~9 digits; allow a little slack beyond the
// chapter's own [index, index + 1] interval.
constexpr double kPlausibleSlack = 0.02;

bool assertionMatchesHash(const ParsedCfi& cfi, const CfiStep& step, const uint32_t hashA, const uint32_t hashB) {
  if (step.assertLen == 0) return true;
  uint32_t plain = 0;
  uint32_t decoded = 0;
  cfiAssertionHashes(cfi, step, plain, decoded);
  return plain == hashA || decoded == hashA || plain == hashB || decoded == hashB;
}

// Package step, spine [id], itemref step and itemref [idref]/[id] against the map.
Status resolveItemref(const SpineCfiMap& map, const ParsedCfi& cfi, int& itemref) {
  itemref = -1;
  if (cfi.packageStep.index != map.packageStep()) {
    LOG_ERR("BFP", "CFI package step /%lu, book has /%lu", static_cast<unsigned long>(cfi.packageStep.index),
            static_cast<unsigned long>(map.packageStep()));
    return Status::EditionMismatch;
  }
  if (!assertionMatchesHash(cfi, cfi.packageStep, map.spineIdHash(), map.spineIdHash())) {
    LOG_ERR("BFP", "CFI spine assertion does not match this book");
    return Status::EditionMismatch;
  }
  const int ordinal = map.itemrefForStep(cfi.itemStep.index);
  if (ordinal < 0) {
    LOG_ERR("BFP", "CFI itemref step /%lu not in this book", static_cast<unsigned long>(cfi.itemStep.index));
    return Status::EditionMismatch;
  }
  const SpineCfiItem& item = map.item(static_cast<uint16_t>(ordinal));
  if (!assertionMatchesHash(cfi, cfi.itemStep, item.idrefHash, item.idHash)) {
    LOG_ERR("BFP", "CFI itemref assertion does not match itemref %d", ordinal);
    return Status::EditionMismatch;
  }
  if (item.crossInkSpine < 0) {
    LOG_ERR("BFP", "Itemref %d is not a CrossInk spine item", ordinal);
    return Status::EditionMismatch;
  }
  itemref = ordinal;
  return Status::Ok;
}

// Streams one spine item through `walker` (already begun) and finishes it.
Status runWalker(ChapterSource& source, const int spineIndex, ChapterWalker& walker) {
  const bool read = source.streamSpineItem(spineIndex, walker);
  if (!read && !walker.done()) {
    walker.finish();
    LOG_ERR("BFP", "Spine item %d unreadable", spineIndex);
    return Status::ReadFailed;
  }
  return walker.finish();
}

Status parseInto(const char* cfi, ParsedCfi& parsed) {
  const CfiError error = parseCfi(cfi, parsed);
  if (error != CfiError::None) {
    LOG_ERR("BFP", "Bad CFI: %s", cfiErrorName(error));
    return Status::BadCfi;
  }
  return Status::Ok;
}

// Map checks plus spine index -> itemref ordinal.
Status itemrefForSpine(const ChapterSource& source, const SpineCfiMap& map, const int spineIndex, int& itemref) {
  const Status status = checkSpineCfiMap(source, map);
  if (status != Status::Ok) return status;
  if (spineIndex < 0 || spineIndex >= source.spineItemCount()) return Status::NotFound;
  itemref = map.itemrefForSpine(spineIndex);
  if (itemref < 0) {
    // A spine entry from a second <spine> or a nested itemref: not addressable by BookFusion.
    LOG_ERR("BFP", "Spine item %d has no BookFusion itemref", spineIndex);
    return Status::EditionMismatch;
  }
  return Status::Ok;
}

}  // namespace

Status buildSpineCfiMap(ChapterSource& source, SpineCfiMap& map) {
  map.clear();
  if (source.isSplitBook()) return Status::Unsupported;
  return map.build(source);
}

Status checkSpineCfiMap(const ChapterSource& source, const SpineCfiMap& map) {
  if (source.isSplitBook()) return Status::Unsupported;
  if (!map.valid()) return Status::ParseError;
  if (map.crossInkSpineCount() != source.spineItemCount()) {
    LOG_ERR("BFP", "Spine map has %u spine items, book has %d", static_cast<unsigned>(map.crossInkSpineCount()),
            source.spineItemCount());
    return Status::EditionMismatch;
  }
  return Status::Ok;
}

double pagePositionInBook(const SpineCfiMap& map, const int chapterIndex, const uint32_t utf16Before,
                          const uint32_t utf16Total) {
  if (!map.valid() || map.itemrefCount() == 0) return 0;
  const double within = utf16Total > 0 ? static_cast<double>(utf16Before) / static_cast<double>(utf16Total) : 0.0;
  return (static_cast<double>(chapterIndex) + within) / static_cast<double>(map.itemrefCount());
}

Status encode(ChapterSource& source, const SpineCfiMap& map, const int spineIndex, const bool chapterStart,
              const uint32_t sourceOffset, EncodedPosition& out) {
  out.cfi[0] = '\0';
  out.spineIndex = spineIndex;
  int itemref = -1;
  Status status = itemrefForSpine(source, map, spineIndex, itemref);
  if (status != Status::Ok) return status;

  auto walker = makeUniqueNoThrow<ChapterWalker>();
  if (!walker) {
    LOG_ERR("BFP", "Encode: out of memory");
    return Status::NoMemory;
  }
  ChapterWalker::EncodeTarget target;
  target.chapterStart = chapterStart;
  target.sourceOffset = sourceOffset;
  if (!walker->beginEncode(target)) return Status::NoMemory;
  status = runWalker(source, spineIndex, *walker);
  if (status != Status::Ok) return status;

  const ChapterWalker::EncodeHit& hit = walker->encodeHit();
  const SpineCfiItem& item = map.item(static_cast<uint16_t>(itemref));
  if (formatPointCfi(out.cfi, sizeof(out.cfi), map.packageStep(), item.itemStep, hit.point.out()) == 0) {
    LOG_ERR("BFP", "Encode: CFI longer than %u characters", static_cast<unsigned>(kMaxCfiLen));
    return Status::TooDeep;
  }
  out.chapterIndex = static_cast<uint16_t>(itemref);
  out.sourceOffset = hit.sourceOffset;
  out.utf16Before = hit.utf16Before;
  out.utf16Total = walker->utf16Total();
  out.clamped = hit.clamped;
  out.bodyOnly = !hit.point.hasSlot;
  out.truncated = walker->truncated();
  out.pagePositionInBook = pagePositionInBook(map, itemref, out.utf16Before, out.utf16Total);
  return Status::Ok;
}

Status decode(ChapterSource& source, const SpineCfiMap& map, const char* cfi, DecodedPosition& out) {
  out.spineIndex = -1;
  out.anchorId[0] = '\0';
  out.textFound = out.chapterEnd = out.resolvedBackward = out.truncated = false;
  Status status = checkSpineCfiMap(source, map);
  if (status != Status::Ok) return status;

  auto parsed = makeUniqueNoThrow<ParsedCfi>();
  auto walker = makeUniqueNoThrow<ChapterWalker>();
  if (!parsed || !walker) {
    LOG_ERR("BFP", "Decode: out of memory");
    return Status::NoMemory;
  }
  status = parseInto(cfi, *parsed);
  if (status != Status::Ok) return status;
  int itemref = -1;
  status = resolveItemref(map, *parsed, itemref);
  if (status != Status::Ok) return status;
  const int spineIndex = map.item(static_cast<uint16_t>(itemref)).crossInkSpine;

  if (!walker->beginDecode(cfiStartPoint(*parsed), false)) return Status::NoMemory;
  status = runWalker(source, spineIndex, *walker);
  if (status != Status::Ok) return status;

  const ChapterWalker::DecodeResult& result = walker->decodeResult();
  const ChapterWalker::Counters& totals = walker->totals();
  out.spineIndex = spineIndex;
  out.chapterIndex = static_cast<uint16_t>(itemref);
  out.sourceOffset = result.resolved.srcCp;
  out.rawSourceOffset = result.raw.srcCp;
  out.layoutOffsetApprox = result.resolved.layoutCp;
  out.paragraphIndex = result.resolved.paragraphIndex;
  memcpy(out.anchorId, result.anchorId, sizeof(out.anchorId));
  out.anchorId[sizeof(out.anchorId) - 1] = '\0';
  out.chapterEnd = result.chapterEnd;
  out.textFound = result.resolvedFound;
  out.resolvedBackward = result.resolvedBackward;
  out.truncated = walker->truncated();
  out.chapterFraction = walker->utf16Total() > 0
                            ? static_cast<float>(result.resolved.utf16) / static_cast<float>(walker->utf16Total())
                            : 0.0f;
  out.layoutFraction =
      totals.layoutCp > 0 ? static_cast<float>(result.resolved.layoutCp) / static_cast<float>(totals.layoutCp) : 0.0f;
  if (out.chapterEnd) out.chapterFraction = 1.0f;
  return Status::Ok;
}

Status encodeRange(ChapterSource& source, const SpineCfiMap& map, const int spineIndex, const uint32_t start,
                   const uint32_t end, char* cfiOut, const size_t cfiCap) {
  if (cfiOut && cfiCap > 0) cfiOut[0] = '\0';
  if (!cfiOut || cfiCap == 0 || end <= start) return Status::OutOfRange;
  int itemref = -1;
  Status status = itemrefForSpine(source, map, spineIndex, itemref);
  if (status != Status::Ok) return status;

  auto walker = makeUniqueNoThrow<ChapterWalker>();
  if (!walker) {
    LOG_ERR("BFP", "Encode range: out of memory");
    return Status::NoMemory;
  }
  ChapterWalker::EncodeTarget first;
  first.sourceOffset = start;
  first.snapWhitespace = false;
  first.clampPastEnd = false;
  ChapterWalker::EncodeTarget second = first;
  second.sourceOffset = end;
  second.endBias = true;
  if (!walker->beginEncode(first, &second)) return Status::NoMemory;
  status = runWalker(source, spineIndex, *walker);
  if (status != Status::Ok) return status;
  const ChapterWalker::EncodeHit& startHit = walker->encodeHit(0);
  const ChapterWalker::EncodeHit& endHit = walker->encodeHit(1);
  // The start must be exactly `start` (not a later codepoint after an excluded run).
  if (!startHit.found || !endHit.found || startHit.sourceOffset != start || endHit.sourceOffset != end) {
    return Status::OutOfRange;
  }
  const SpineCfiItem& item = map.item(static_cast<uint16_t>(itemref));
  if (formatRangeCfi(cfiOut, cfiCap, map.packageStep(), item.itemStep, startHit.point.out(), endHit.point.out()) == 0) {
    return Status::TooDeep;
  }
  return Status::Ok;
}

Status decodeRange(ChapterSource& source, const SpineCfiMap& map, const char* cfi, int& spineIndex, uint32_t& start,
                   uint32_t& end) {
  spineIndex = -1;
  start = end = 0;
  Status status = checkSpineCfiMap(source, map);
  if (status != Status::Ok) return status;
  auto parsed = makeUniqueNoThrow<ParsedCfi>();
  auto walker = makeUniqueNoThrow<ChapterWalker>();
  if (!parsed || !walker) {
    LOG_ERR("BFP", "Decode range: out of memory");
    return Status::NoMemory;
  }
  status = parseInto(cfi, *parsed);
  if (status != Status::Ok) return status;
  if (!parsed->isRange) {
    LOG_ERR("BFP", "Decode range: not a range CFI");
    return Status::BadCfi;
  }
  int itemref = -1;
  status = resolveItemref(map, *parsed, itemref);
  if (status != Status::Ok) return status;
  const int spine = map.item(static_cast<uint16_t>(itemref)).crossInkSpine;

  for (int which = 0; which < 2; ++which) {
    const CfiPointRef point = which == 0 ? cfiStartPoint(*parsed) : cfiEndPoint(*parsed);
    if (!walker->beginDecode(point, true)) return Status::NoMemory;
    status = runWalker(source, spine, *walker);
    if (status != Status::Ok) return status;
    (which == 0 ? start : end) = walker->decodeResult().raw.srcCp;
  }
  if (end < start) return Status::OutOfRange;
  spineIndex = spine;
  return Status::Ok;
}

bool remoteEditionPlausible(const SpineCfiMap& map, const int chapterIndex, const double ppib) {
  if (!map.valid() || map.itemrefCount() == 0) return false;
  if (chapterIndex < 0 || chapterIndex >= map.itemrefCount()) return false;
  if (!(ppib >= 0.0) || ppib > 1.0 + kPlausibleSlack) return false;  // also rejects NaN
  const double within = ppib * static_cast<double>(map.itemrefCount()) - static_cast<double>(chapterIndex);
  return within >= -kPlausibleSlack && within <= 1.0 + kPlausibleSlack;
}

bool remoteEditionPlausible(const SpineCfiMap& map, const RemotePosition& remote) {
  if (!remoteEditionPlausible(map, remote.chapterIndex, remote.pagePositionInBook)) return false;
  if (!remote.hasCfi) return true;
  auto parsed = makeUniqueNoThrow<ParsedCfi>();
  if (!parsed) return false;
  if (parseInto(remote.cfi, *parsed) != Status::Ok) return false;
  int itemref = -1;
  if (resolveItemref(map, *parsed, itemref) != Status::Ok) return false;
  return itemref == remote.chapterIndex;
}

}  // namespace bookfusion
