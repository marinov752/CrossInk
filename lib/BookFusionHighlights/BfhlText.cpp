#include "BfhlText.h"

#include <Utf8.h>

#include <cstdio>
#include <cstring>

namespace bookfusion {
namespace hl {
namespace {

struct ComposeRow {
  uint16_t base;
  uint16_t mark;
  uint16_t composed;
};

// Cyrillic letters with a combining breve, diaeresis or acute that utf8ComposePair does not cover.
constexpr ComposeRow kCyrillic[] = {
    {0x0415, 0x0308, 0x0401}, {0x0435, 0x0308, 0x0451},  // Е/е + diaeresis -> Ё/ё
    {0x0418, 0x0306, 0x0419}, {0x0438, 0x0306, 0x0439},  // И/и + breve -> Й/й
    {0x0406, 0x0308, 0x0407}, {0x0456, 0x0308, 0x0457},  // І/і + diaeresis -> Ї/ї
    {0x0423, 0x0306, 0x040E}, {0x0443, 0x0306, 0x045E},  // У/у + breve -> Ў/ў
    {0x0413, 0x0301, 0x0403}, {0x0433, 0x0301, 0x0453},  // Г/г + acute -> Ѓ/ѓ
    {0x041A, 0x0301, 0x040C}, {0x043A, 0x0301, 0x045C},  // К/к + acute -> Ќ/ќ
    {0x0416, 0x0306, 0x04C1}, {0x0436, 0x0306, 0x04C2},  // Ж/ж + breve -> Ӂ/ӂ
};

uint64_t fnv64(uint64_t hash, const void* data, const size_t length) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < length; ++i) {
    hash ^= bytes[i];
    hash *= 0x100000001B3ULL;
  }
  return hash;
}

int64_t daysFromCivil(int64_t y, const unsigned m, const unsigned d) {
  y -= m <= 2 ? 1 : 0;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const auto yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

bool readDigits(const char* text, const size_t length, size_t& pos, const size_t count, unsigned& out) {
  out = 0;
  for (size_t i = 0; i < count; ++i, ++pos) {
    if (pos >= length || text[pos] < '0' || text[pos] > '9') return false;
    out = out * 10 + static_cast<unsigned>(text[pos] - '0');
  }
  return true;
}

int hexValue(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool isHexLower(const char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

}  // namespace

const char* pairStateName(const PairState state) {
  switch (state) {
    case PairState::Paired:
      return "paired";
    case PairState::Creating:
      return "creating";
    case PairState::LocalOnly:
      return "local_only";
    case PairState::RemoteUnplaced:
      return "unplaced";
    case PairState::RemoteSkippedFull:
      return "skipped_full";
    case PairState::RemoteDeleted:
      return "remote_deleted";
    case PairState::Alias:
      return "alias";
  }
  return "?";
}

const char* reasonName(const Reason reason) {
  switch (reason) {
    case Reason::None:
      return "none";
    case Reason::BadOffsets:
      return "BadOffsets";
    case Reason::NotFound:
      return "NotFound";
    case Reason::Ambiguous:
      return "Ambiguous";
    case Reason::NoChapter:
      return "NoChapter";
    case Reason::Oversize:
      return "Oversize";
    case Reason::Unplaceable:
      return "Unplaceable";
    case Reason::TableSelection:
      return "TableSelection";
    case Reason::Rejected:
      return "Rejected";
    case Reason::NoText:
      return "NoText";
    case Reason::ForeignImport:
      return "ForeignImport";
  }
  return "?";
}

uint32_t composePair(const uint32_t base, const uint32_t mark) {
  if (mark >= 0x0300 && mark <= 0x036F && base >= 0x0400 && base <= 0x04FF) {
    for (const ComposeRow& row : kCyrillic) {
      if (row.base == base && row.mark == mark) return row.composed;
    }
  }
  return utf8ComposePair(base, mark);
}

bool isDroppedCodepoint(const uint32_t cp) {
  return (cp >= 0x09 && cp <= 0x0D) || cp == 0x20 || cp == 0xA0 || cp == 0xAD || cp == 0x1680 ||
         (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F ||
         cp == 0x3000 || cp == 0xFEFF;
}

uint32_t mapQuoteCodepoint(const uint32_t cp) {
  if (cp == 0x2018 || cp == 0x2019) return '\'';
  if (cp == 0x201C || cp == 0x201D) return '"';
  return cp;
}

uint64_t powBase(uint32_t n) {
  uint64_t result = 1;
  uint64_t base = kHashBase;
  while (n) {
    if (n & 1) result *= base;
    base *= base;
    n >>= 1;
  }
  return result;
}

uint32_t decodeUtf8(const unsigned char** p, const unsigned char* end) {
  const unsigned char* s = *p;
  if (s >= end) return 0xFFFD;
  const unsigned char c = *s;
  if (c < 0x80) {
    *p = s + 1;
    return c;
  }
  size_t need;
  uint32_t cp;
  if ((c & 0xE0) == 0xC0) {
    need = 1;
    cp = c & 0x1F;
  } else if ((c & 0xF0) == 0xE0) {
    need = 2;
    cp = c & 0x0F;
  } else if ((c & 0xF8) == 0xF0) {
    need = 3;
    cp = c & 0x07;
  } else {
    *p = s + 1;
    return 0xFFFD;
  }
  if (static_cast<size_t>(end - s) <= need) {
    *p = end;
    return 0xFFFD;
  }
  for (size_t i = 1; i <= need; ++i) {
    if ((s[i] & 0xC0) != 0x80) {
      *p = s + i;
      return 0xFFFD;
    }
    cp = (cp << 6) | (s[i] & 0x3F);
  }
  *p = s + need + 1;
  if ((need == 1 && cp < 0x80) || (need == 2 && cp < 0x800) || (need == 3 && cp < 0x10000) || cp > 0x10FFFF ||
      (cp >= 0xD800 && cp <= 0xDFFF)) {
    return 0xFFFD;
  }
  return cp;
}

void appendUtf8(std::string& out, const uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

size_t utf8Prefix(const char* s, const size_t length, const size_t maxBytes) {
  if (length <= maxBytes) return length;
  size_t cut = maxBytes;
  while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
  return cut;
}

ContextDigest PrefixWindow::digest() const {
  ContextDigest out;
  for (uint8_t i = 0; i < count_; ++i) out.hash = out.hash * kHashBase + ring_[(start_ + i) % kContextCps];
  out.cps = count_;
  return out;
}

Digest digestText(const char* text, const size_t length) {
  Digest digest;
  Normalizer norm;
  const auto* p = reinterpret_cast<const unsigned char*>(text);
  const auto* end = p + length;
  const auto emit = [&digest](const Normalizer::Item& item) { digest.add(item.cp); };
  while (p < end) norm.push(decodeUtf8(&p, end), 0, 0, 0, 0, emit);
  norm.flush(emit);
  return digest;
}

namespace {

bool isAsciiDigit(const char c) { return c >= '0' && c <= '9'; }
bool isBlank(const char c) { return c == ' ' || c == '\t'; }

// Length of the layout word at text[pos] (the line ends at `end`), 0 when there is none: a table cell label
// "Tab Row N, Cell M:", a bullet "•" or an ordered-list number "N." (ChapterHtmlSlimParser), each followed
// by a blank or the end of the line.
size_t layoutMarkerLength(const std::string& text, const size_t pos, const size_t end) {
  static constexpr char kRow[] = "Tab Row ";
  static constexpr char kCell[] = ", Cell ";
  static constexpr char kBullet[] = "\xE2\x80\xA2";
  size_t p = pos;
  if (end - pos >= sizeof(kRow) - 1 && text.compare(p, sizeof(kRow) - 1, kRow) == 0) {
    p += sizeof(kRow) - 1;
    const size_t row = p;
    while (p < end && isAsciiDigit(text[p])) ++p;
    if (p == row || end - p < sizeof(kCell) - 1 || text.compare(p, sizeof(kCell) - 1, kCell) != 0) return 0;
    p += sizeof(kCell) - 1;
    const size_t cell = p;
    while (p < end && isAsciiDigit(text[p])) ++p;
    if (p == cell || p >= end || text[p] != ':') return 0;
    ++p;
  } else if (end - pos >= sizeof(kBullet) - 1 && text.compare(p, sizeof(kBullet) - 1, kBullet) == 0) {
    p += sizeof(kBullet) - 1;
  } else {
    if (p < end && text[p] == '-') ++p;
    const size_t digits = p;
    while (p < end && isAsciiDigit(text[p]) && p - digits < 10) ++p;
    if (p == digits || p >= end || text[p] != '.') return 0;
    ++p;
  }
  return p == end || isBlank(text[p]) ? p - pos : 0;
}

// Calls fn(lineStart, markerStart, markerLength, lineEnd) for every line ('\n' separated).
template <typename Fn>
void forEachLine(const std::string& text, Fn&& fn) {
  size_t line = 0;
  while (line <= text.size()) {
    size_t end = text.find('\n', line);
    if (end == std::string::npos) end = text.size();
    size_t p = line;
    while (p < end && isBlank(text[p])) ++p;
    fn(line, p, layoutMarkerLength(text, p, end), end);
    line = end + 1;
  }
}

}  // namespace

bool stripLayoutMarkers(const std::string& text, std::string& out) {
  out.clear();
  bool any = false;
  forEachLine(text, [&any](size_t, size_t, const size_t marker, size_t) { any = any || marker != 0; });
  if (!any) return false;
  out.reserve(text.size());
  forEachLine(text, [&text, &out](const size_t line, size_t p, const size_t marker, const size_t end) {
    if (marker != 0) {
      p += marker;
      while (p < end && isBlank(text[p])) ++p;
      out.append(text, p, end - p);
    } else {
      out.append(text, line, end - line);
    }
    if (end < text.size()) out.push_back('\n');
  });
  return true;
}

void describeLocalText(LocalRec& rec, const std::string& text) {
  const Digest digest = digestText(text);
  rec.quoteHash = digest.hash;
  rec.headHash = digest.head;
  rec.quoteCps = digest.cps16();
  rec.altHash = rec.altHead = 0;
  rec.altCps = 0;
  std::string stripped;
  if (!stripLayoutMarkers(text, stripped)) return;
  const Digest alt = digestText(stripped);
  if (alt.cps == 0 || (alt.hash == digest.hash && alt.cps == digest.cps)) return;
  rec.altHash = alt.hash;
  rec.altHead = alt.head;
  rec.altCps = alt.cps16();
}

ContextDigest prefixDigest(const char* text, const size_t length) {
  PrefixWindow window;
  Normalizer norm;
  const auto* p = reinterpret_cast<const unsigned char*>(text);
  const auto* end = p + length;
  const auto emit = [&window](const Normalizer::Item& item) { window.add(item.cp); };
  while (p < end) norm.push(decodeUtf8(&p, end), 0, 0, 0, 0, emit);
  norm.flush(emit);
  return window.digest();
}

ContextDigest suffixDigest(const char* text, const size_t length) {
  ContextDigest out;
  Normalizer norm;
  const auto* p = reinterpret_cast<const unsigned char*>(text);
  const auto* end = p + length;
  const auto emit = [&out](const Normalizer::Item& item) {
    if (out.cps >= kContextCps) return;
    out.hash = out.hash * kHashBase + item.cp;
    ++out.cps;
  };
  while (p < end && out.cps < kContextCps) norm.push(decodeUtf8(&p, end), 0, 0, 0, 0, emit);
  norm.flush(emit);
  return out;
}

uint32_t noteHash(const char* text, const size_t length) {
  if (length == 0) return 0;
  uint32_t hash = 0x811C9DC5u;
  for (size_t i = 0; i < length; ++i) {
    hash ^= static_cast<uint8_t>(text[i]);
    hash *= 0x01000193u;
  }
  if (hash == 0) hash = 1;
  if (hash == kUnknown) hash = kUnknown - 1;
  return hash;
}

uint64_t localFingerprint(const uint32_t timestamp, const uint16_t spine, const char* text, const size_t length) {
  const uint8_t head[8] = {static_cast<uint8_t>(timestamp),       static_cast<uint8_t>(timestamp >> 8),
                           static_cast<uint8_t>(timestamp >> 16), static_cast<uint8_t>(timestamp >> 24),
                           static_cast<uint8_t>(spine),           static_cast<uint8_t>(spine >> 8),
                           static_cast<uint8_t>(length & 0xFF),   static_cast<uint8_t>((length >> 8) & 0xFF)};
  uint64_t hash = fnv64(0xCBF29CE484222325ULL, head, sizeof(head));
  hash = fnv64(hash, text, length);
  return hash == 0 ? 1 : hash;
}

bool parseIsoUtc(const char* text, const size_t length, uint32_t& out) {
  out = 0;
  size_t pos = 0;
  unsigned year, month, day, hour, minute, second;
  if (!readDigits(text, length, pos, 4, year) || pos >= length || text[pos++] != '-' ||
      !readDigits(text, length, pos, 2, month) || pos >= length || text[pos++] != '-' ||
      !readDigits(text, length, pos, 2, day) || pos >= length || (text[pos] != 'T' && text[pos] != ' ')) {
    return false;
  }
  ++pos;
  if (!readDigits(text, length, pos, 2, hour) || pos >= length || text[pos++] != ':' ||
      !readDigits(text, length, pos, 2, minute) || pos >= length || text[pos++] != ':' ||
      !readDigits(text, length, pos, 2, second)) {
    return false;
  }
  if (pos < length && text[pos] == '.') {
    ++pos;
    while (pos < length && text[pos] >= '0' && text[pos] <= '9') ++pos;
  }
  const bool utc =
      (pos + 1 == length && text[pos] == 'Z') ||
      (pos + 6 == length && (memcmp(text + pos, "+00:00", 6) == 0 || memcmp(text + pos, "-00:00", 6) == 0));
  if (!utc || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) return false;
  const int64_t days = daysFromCivil(year, month, day);
  const int64_t epoch = days * 86400 + hour * 3600 + minute * 60 + second;
  if (epoch <= 0 || epoch > static_cast<int64_t>(UINT32_MAX)) return false;
  out = static_cast<uint32_t>(epoch);
  return true;
}

void formatIsoUtc(const uint32_t epoch, char out[21]) {
  int64_t z = epoch / 86400;
  const uint32_t secs = epoch % 86400;
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const auto doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t y = static_cast<int64_t>(yoe) + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned d = doy - (153 * mp + 2) / 5 + 1;
  const unsigned m = mp < 10 ? mp + 3 : mp - 9;
  if (m <= 2) ++y;
  char text[48];
  snprintf(text, sizeof(text), "%04u-%02u-%02uT%02u:%02u:%02uZ", static_cast<unsigned>(y % 10000), m % 100, d % 100,
           static_cast<unsigned>(secs / 3600), static_cast<unsigned>((secs / 60) % 60),
           static_cast<unsigned>(secs % 60));
  memcpy(out, text, 20);
  out[20] = '\0';
}

uint32_t parseColour(const char* text, const size_t length) {
  if (!text || length == 0) return kColourNone;
  if (length == 7 && text[0] == '#') {
    uint32_t value = 0;
    bool ok = true;
    for (size_t i = 1; i < 7 && ok; ++i) {
      const int v = hexValue(text[i]);
      ok = v >= 0;
      value = (value << 4) | static_cast<uint32_t>(v < 0 ? 0 : v);
    }
    if (ok) return value;
  }
  uint32_t hash = 0x811C9DC5u;
  for (size_t i = 0; i < length; ++i) {
    hash ^= static_cast<uint8_t>(text[i]);
    hash *= 0x01000193u;
  }
  return kColourCustom | (hash & 0xFFFFFF);
}

bool formatColour(const uint32_t colour, char out[8]) {
  if (colour > 0xFFFFFF) return false;
  snprintf(out, 8, "#%06x", static_cast<unsigned>(colour));
  return true;
}

uint32_t importIdFromKey(const char* key, const size_t length, char* scopeOut) {
  constexpr size_t kScope = 16;
  if (!key || length < kScope + 3 || length > kScope + 2 + 10) return 0;
  for (size_t i = 0; i < kScope; ++i) {
    if (!isHexLower(key[i])) return 0;
  }
  if (key[kScope] != 'b' || key[kScope + 1] != 'f') return 0;
  uint64_t id = 0;
  for (size_t i = kScope + 2; i < length; ++i) {
    if (key[i] < '0' || key[i] > '9') return 0;
    id = id * 10 + static_cast<uint64_t>(key[i] - '0');
  }
  if (id == 0 || id > UINT32_MAX) return 0;
  if (scopeOut) {
    memcpy(scopeOut, key, kScope);
    scopeOut[kScope] = '\0';
  }
  return static_cast<uint32_t>(id);
}

std::string importKey(const char* scope, const uint32_t id) {
  char digits[12];
  snprintf(digits, sizeof(digits), "%u", static_cast<unsigned>(id));
  std::string key(scope ? scope : "");
  key += "bf";
  key += digits;
  return key;
}

}  // namespace hl
}  // namespace bookfusion
