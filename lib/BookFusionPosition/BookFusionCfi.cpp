#include "BookFusionCfi.h"

#include <cstring>

// Parts ported from crosspoint-sync (src/connectors/bookfusion-epub.ts), MIT License,
// Copyright (c) 2026 Justin Mitchell. See BookFusionCfi.h for what differs from it.

namespace bookfusion {

namespace {

constexpr char kPrefix[] = "epubcfi(";
constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
constexpr uint8_t kMaxDigits = 9;  // fits uint32_t without overflow checks

bool isDigit(const char c) { return c >= '0' && c <= '9'; }

int hexValue(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Parses up to kMaxDigits decimal digits at text[pos]. `allowZero` permits "0" (offsets), never a leading
// zero followed by more digits (steps and offsets are canonical integers).
CfiError parseNumber(const char* text, size_t end, size_t& pos, uint32_t& value, const bool allowZero) {
  if (pos >= end || !isDigit(text[pos])) return CfiError::BadStep;
  if (text[pos] == '0' && (!allowZero || (pos + 1 < end && isDigit(text[pos + 1])))) return CfiError::BadStep;
  uint32_t result = 0;
  uint8_t digits = 0;
  while (pos < end && isDigit(text[pos])) {
    if (++digits > kMaxDigits) return CfiError::NumberOverflow;
    result = result * 10 + static_cast<uint32_t>(text[pos] - '0');
    ++pos;
  }
  value = result;
  return CfiError::None;
}

// Consumes "[...]" at text[pos] (pos at '['), honouring '^' escapes. Records the inner slice.
CfiError parseAssertion(const char* text, size_t end, size_t& pos, uint16_t& assertPos, uint16_t& assertLen) {
  const size_t start = pos + 1;
  size_t i = start;
  while (i < end) {
    if (text[i] == '^') {
      if (i + 1 >= end) return CfiError::UnterminatedAssertion;
      i += 2;
      continue;
    }
    if (text[i] == ']') break;
    ++i;
  }
  if (i >= end) return CfiError::UnterminatedAssertion;
  assertPos = static_cast<uint16_t>(start);
  assertLen = static_cast<uint16_t>(i - start);
  pos = i + 1;
  return CfiError::None;
}

// Optional ":offset[assertion]" after a step (or alone in a range local).
CfiError parseOffset(const char* text, size_t end, size_t& pos, bool& hasOffset, uint32_t& offset) {
  if (pos >= end || text[pos] != ':') return CfiError::None;
  ++pos;
  const CfiError error = parseNumber(text, end, pos, offset, true);
  if (error != CfiError::None) return error;
  hasOffset = true;
  if (pos < end && text[pos] == '[') {
    // Text assertion ("[pre,post;s=b]"): validated for termination, otherwise ignored.
    uint16_t ignoredPos = 0;
    uint16_t ignoredLen = 0;
    const CfiError assertError = parseAssertion(text, end, pos, ignoredPos, ignoredLen);
    if (assertError != CfiError::None) return assertError;
  }
  if (pos < end && text[pos] == '~') return CfiError::TemporalOffset;
  if (pos < end && text[pos] == '@') return CfiError::SpatialOffset;
  return CfiError::None;
}

enum class Part : uint8_t { Package, Content, RangeStart, RangeEnd };

struct Segment {
  CfiStep* steps;
  uint8_t* count;
  uint8_t capacity;
  bool* hasOffset;
  uint32_t* offset;
};

CfiError checkOddSteps(const CfiPointRef& point) {
  const uint8_t count = point.stepCount();
  for (uint8_t i = 0; i + 1 < count; ++i) {
    if (point.step(i).index % 2 != 0) return CfiError::OddStepNotLast;
  }
  return CfiError::None;
}

// Yields the bytes of an id assertion: '^'-unescaped, stopping at the first unescaped ';', optionally
// percent-decoded. No allocation.
class AssertionBytes {
 public:
  AssertionBytes(const char* text, const uint16_t pos, const uint16_t len, const bool percentDecode)
      : text_(text), pos_(pos), end_(static_cast<uint16_t>(pos + len)), percentDecode_(percentDecode) {}

  // Returns -1 at the end.
  int next() {
    int c = rawNext();
    if (c != '%' || !percentDecode_ || lastWasEscaped_) return c;
    // Look ahead for two hex digits; restore the position when they are not there.
    const uint16_t save = pos_;
    const int hi = rawNext();
    const bool hiEscaped = lastWasEscaped_;
    const int lo = hi < 0 ? -1 : rawNext();
    if (hi >= 0 && lo >= 0 && !hiEscaped && !lastWasEscaped_ && hexValue(static_cast<char>(hi)) >= 0 &&
        hexValue(static_cast<char>(lo)) >= 0) {
      return hexValue(static_cast<char>(hi)) * 16 + hexValue(static_cast<char>(lo));
    }
    pos_ = save;
    lastWasEscaped_ = false;
    return c;
  }

 private:
  int rawNext() {
    lastWasEscaped_ = false;
    if (pos_ >= end_) return -1;
    char c = text_[pos_];
    if (c == '^' && pos_ + 1 < end_) {
      lastWasEscaped_ = true;
      c = text_[pos_ + 1];
      pos_ += 2;
      return static_cast<unsigned char>(c);
    }
    if (c == ';') {
      pos_ = end_;  // parameters follow
      return -1;
    }
    ++pos_;
    return static_cast<unsigned char>(c);
  }

  const char* text_;
  uint16_t pos_;
  uint16_t end_;
  bool percentDecode_;
  bool lastWasEscaped_ = false;
};

bool assertionEquals(const ParsedCfi& cfi, const CfiStep& step, const char* value, const bool percentDecode) {
  AssertionBytes bytes(cfi.text, step.assertPos, step.assertLen, percentDecode);
  const auto* v = reinterpret_cast<const unsigned char*>(value);
  for (;;) {
    const int c = bytes.next();
    if (c < 0) return *v == '\0';
    if (*v == '\0' || *v != static_cast<unsigned char>(c)) return false;
    ++v;
  }
}

uint32_t assertionHash(const ParsedCfi& cfi, const CfiStep& step, const bool percentDecode) {
  AssertionBytes bytes(cfi.text, step.assertPos, step.assertLen, percentDecode);
  uint32_t hash = fnv1a32Empty();
  for (;;) {
    const int c = bytes.next();
    if (c < 0) return hash;
    hash ^= static_cast<uint8_t>(c);
    hash *= 16777619u;
  }
}

// Appends decimal `value`; returns false on overflow of `cap` (room for the NUL is kept).
bool appendNumber(char* out, const size_t cap, size_t& len, uint32_t value) {
  char digits[10];
  uint8_t count = 0;
  do {
    digits[count++] = static_cast<char>('0' + value % 10);
    value /= 10;
  } while (value != 0);
  if (len + count >= cap) return false;
  while (count > 0) out[len++] = digits[--count];
  return true;
}

bool appendChar(char* out, const size_t cap, size_t& len, const char c) {
  if (len + 1 >= cap) return false;
  out[len++] = c;
  return true;
}

bool appendStep(char* out, const size_t cap, size_t& len, const uint32_t value) {
  return appendChar(out, cap, len, '/') && appendNumber(out, cap, len, value);
}

bool appendSlot(char* out, const size_t cap, size_t& len, const CfiOutPoint& point) {
  return appendStep(out, cap, len, point.slot) && appendChar(out, cap, len, ':') &&
         appendNumber(out, cap, len, point.offset);
}

bool appendHead(char* out, const size_t cap, size_t& len, const uint32_t packageStep, const uint32_t itemStep) {
  if (kPrefixLen >= cap) return false;
  memcpy(out, kPrefix, kPrefixLen);
  len = kPrefixLen;
  return appendStep(out, cap, len, packageStep) && appendStep(out, cap, len, itemStep) &&
         appendChar(out, cap, len, '!');
}

size_t finish(char* out, const size_t cap, size_t len) {
  if (!appendChar(out, cap, len, ')')) return 0;
  out[len] = '\0';
  return len;
}

}  // namespace

const char* cfiErrorName(const CfiError error) {
  switch (error) {
    case CfiError::None:
      return "None";
    case CfiError::Null:
      return "Null";
    case CfiError::TooLong:
      return "TooLong";
    case CfiError::NotCfi:
      return "NotCfi";
    case CfiError::BadStep:
      return "BadStep";
    case CfiError::NumberOverflow:
      return "NumberOverflow";
    case CfiError::SpatialOffset:
      return "SpatialOffset";
    case CfiError::TemporalOffset:
      return "TemporalOffset";
    case CfiError::StepAfterOffset:
      return "StepAfterOffset";
    case CfiError::OddStepNotLast:
      return "OddStepNotLast";
    case CfiError::MissingIndirection:
      return "MissingIndirection";
    case CfiError::BadPackagePath:
      return "BadPackagePath";
    case CfiError::ExtraIndirection:
      return "ExtraIndirection";
    case CfiError::BadRange:
      return "BadRange";
    case CfiError::EmptyRangePart:
      return "EmptyRangePart";
    case CfiError::OffsetBeforeRange:
      return "OffsetBeforeRange";
    case CfiError::UnterminatedAssertion:
      return "UnterminatedAssertion";
    case CfiError::TooManySteps:
      return "TooManySteps";
    case CfiError::UnexpectedChar:
      return "UnexpectedChar";
  }
  return "Unknown";
}

uint32_t fnv1a32(const char* data, const size_t len, uint32_t hash) {
  for (size_t i = 0; i < len; ++i) {
    hash ^= static_cast<uint8_t>(data[i]);
    hash *= 16777619u;
  }
  return hash;
}

CfiError parseCfi(const char* cfi, ParsedCfi& out) {
  // All-zero equals the member defaults; avoids a 1.6 KB temporary on the stack.
  memset(static_cast<void*>(&out), 0, sizeof(out));
  if (!cfi) return CfiError::Null;
  const size_t length = strnlen(cfi, kMaxCfiLen + 1);
  if (length > kMaxCfiLen) return CfiError::TooLong;
  memcpy(out.text, cfi, length);
  out.text[length] = '\0';
  out.length = static_cast<uint16_t>(length);
  const char* text = out.text;
  if (length < kPrefixLen + 1 || memcmp(text, kPrefix, kPrefixLen) != 0 || text[length - 1] != ')') {
    return CfiError::NotCfi;
  }

  const size_t end = length - 1;  // index of the closing ')'
  size_t pos = kPrefixLen;
  Part part = Part::Package;
  CfiStep package[2];
  uint8_t packageCount = 0;
  bool packageHasOffset = false;
  uint32_t packageOffset = 0;
  bool contentHasOffset = false;
  uint32_t contentOffset = 0;

  // The current segment receives steps and an optional offset.
  auto segmentFor = [&](const Part p) -> Segment {
    switch (p) {
      case Part::Package:
        return {package, &packageCount, 2, &packageHasOffset, &packageOffset};
      case Part::Content:
        return {out.steps, &out.parentCount, kMaxCfiSteps, &contentHasOffset, &contentOffset};
      case Part::RangeStart:
        return {out.steps + out.parentCount, &out.startLocalCount, static_cast<uint8_t>(kMaxCfiSteps - out.parentCount),
                &out.startHasOffset, &out.startOffset};
      case Part::RangeEnd:
        break;
    }
    return {out.endSteps, &out.endLocalCount, kMaxCfiRangeEndSteps, &out.endHasOffset, &out.endOffset};
  };

  while (pos < end) {
    const char c = text[pos];
    Segment segment = segmentFor(part);
    if (c == '/') {
      if (*segment.hasOffset) return CfiError::StepAfterOffset;
      ++pos;
      CfiStep step;
      const CfiError numberError = parseNumber(text, end, pos, step.index, false);
      if (numberError != CfiError::None) return numberError;
      if (pos < end && text[pos] == '[') {
        const CfiError assertError = parseAssertion(text, end, pos, step.assertPos, step.assertLen);
        if (assertError != CfiError::None) return assertError;
      }
      if (part == Part::Package && packageCount >= 2) return CfiError::BadPackagePath;
      if (*segment.count >= segment.capacity) return CfiError::TooManySteps;
      segment.steps[(*segment.count)++] = step;
      const CfiError offsetError = parseOffset(text, end, pos, *segment.hasOffset, *segment.offset);
      if (offsetError != CfiError::None) return offsetError;
      if (pos < end && text[pos] == '~') return CfiError::TemporalOffset;
      if (pos < end && text[pos] == '@') return CfiError::SpatialOffset;
      continue;
    }
    if (c == '!') {
      if (part != Part::Package) return CfiError::ExtraIndirection;
      if (packageCount != 2 || packageHasOffset || package[0].index % 2 != 0 || package[1].index % 2 != 0) {
        return CfiError::BadPackagePath;
      }
      part = Part::Content;
      ++pos;
      continue;
    }
    if (c == ',') {
      if (part == Part::Package) return CfiError::BadRange;
      if (part == Part::Content) {
        if (contentHasOffset) return CfiError::OffsetBeforeRange;
        part = Part::RangeStart;
      } else if (part == Part::RangeStart) {
        if (out.startLocalCount == 0 && !out.startHasOffset) return CfiError::EmptyRangePart;
        part = Part::RangeEnd;
      } else {
        return CfiError::BadRange;
      }
      ++pos;
      continue;
    }
    if (c == ':' && (part == Part::RangeStart || part == Part::RangeEnd) && *segment.count == 0 &&
        !*segment.hasOffset) {
      // An offset-only local: "/4/2/1,:0,:5".
      const CfiError offsetError = parseOffset(text, end, pos, *segment.hasOffset, *segment.offset);
      if (offsetError != CfiError::None) return offsetError;
      continue;
    }
    if (c == '@') return CfiError::SpatialOffset;
    if (c == '~') return CfiError::TemporalOffset;
    return CfiError::UnexpectedChar;
  }

  if (part == Part::Package) return packageCount == 2 ? CfiError::MissingIndirection : CfiError::BadPackagePath;
  if (part == Part::RangeStart) return CfiError::BadRange;
  if (part == Part::RangeEnd && out.endLocalCount == 0 && !out.endHasOffset) return CfiError::EmptyRangePart;

  out.packageStep = package[0];
  out.itemStep = package[1];
  out.isRange = part == Part::RangeEnd;
  if (!out.isRange) {
    out.startHasOffset = contentHasOffset;
    out.startOffset = contentOffset;
  }
  CfiError error = checkOddSteps(cfiStartPoint(out));
  if (error == CfiError::None && out.isRange) error = checkOddSteps(cfiEndPoint(out));
  if (error != CfiError::None) return error;
  return CfiError::None;
}

CfiPointRef cfiStartPoint(const ParsedCfi& cfi) {
  CfiPointRef point;
  point.cfi = &cfi;
  point.head = cfi.steps;
  point.headCount = static_cast<uint8_t>(cfi.parentCount + cfi.startLocalCount);
  point.hasOffset = cfi.startHasOffset;
  point.offset = cfi.startOffset;
  return point;
}

CfiPointRef cfiEndPoint(const ParsedCfi& cfi) {
  if (!cfi.isRange) return cfiStartPoint(cfi);
  CfiPointRef point;
  point.cfi = &cfi;
  point.head = cfi.steps;
  point.headCount = cfi.parentCount;
  point.tail = cfi.endSteps;
  point.tailCount = cfi.endLocalCount;
  point.hasOffset = cfi.endHasOffset;
  point.offset = cfi.endOffset;
  return point;
}

bool cfiAssertionMatches(const ParsedCfi& cfi, const CfiStep& step, const char* value) {
  if (step.assertLen == 0) return true;
  if (!value) return false;
  return assertionEquals(cfi, step, value, false) || assertionEquals(cfi, step, value, true);
}

void cfiAssertionHashes(const ParsedCfi& cfi, const CfiStep& step, uint32_t& plainHash, uint32_t& decodedHash) {
  if (step.assertLen == 0) {
    plainHash = decodedHash = fnv1a32Empty();
    return;
  }
  plainHash = assertionHash(cfi, step, false);
  decodedHash = assertionHash(cfi, step, true);
}

size_t formatPointCfi(char* out, const size_t cap, const uint32_t packageStep, const uint32_t itemStep,
                      const CfiOutPoint& point) {
  if (!out || cap == 0) return 0;
  size_t len = 0;
  bool ok = appendHead(out, cap, len, packageStep, itemStep);
  for (uint8_t i = 0; ok && i < point.stepCount; ++i) ok = appendStep(out, cap, len, point.steps[i]);
  if (ok && point.hasSlot) ok = appendSlot(out, cap, len, point);
  if (!ok) {
    out[0] = '\0';
    return 0;
  }
  const size_t written = finish(out, cap, len);
  if (written == 0) out[0] = '\0';
  return written;
}

size_t formatRangeCfi(char* out, const size_t cap, const uint32_t packageStep, const uint32_t itemStep,
                      const CfiOutPoint& start, const CfiOutPoint& end) {
  if (!out || cap == 0) return 0;
  out[0] = '\0';
  if (!start.hasSlot || !end.hasSlot) return 0;
  // Shared element steps; each tail keeps at least its slot component, and a slot is never shared.
  uint8_t shared = 0;
  while (shared < start.stepCount && shared < end.stepCount && start.steps[shared] == end.steps[shared]) ++shared;
  size_t len = 0;
  bool ok = appendHead(out, cap, len, packageStep, itemStep);
  for (uint8_t i = 0; ok && i < shared; ++i) ok = appendStep(out, cap, len, start.steps[i]);
  ok = ok && appendChar(out, cap, len, ',');
  for (uint8_t i = shared; ok && i < start.stepCount; ++i) ok = appendStep(out, cap, len, start.steps[i]);
  ok = ok && appendSlot(out, cap, len, start) && appendChar(out, cap, len, ',');
  for (uint8_t i = shared; ok && i < end.stepCount; ++i) ok = appendStep(out, cap, len, end.steps[i]);
  ok = ok && appendSlot(out, cap, len, end);
  if (!ok) {
    out[0] = '\0';
    return 0;
  }
  const size_t written = finish(out, cap, len);
  if (written == 0) out[0] = '\0';
  return written;
}

}  // namespace bookfusion
