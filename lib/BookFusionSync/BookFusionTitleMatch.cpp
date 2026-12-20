#include "BookFusionTitleMatch.h"

#include <Utf8.h>

#include <cstring>

namespace bookfusion {
namespace titlematch {

namespace {
bool isSpace(const uint32_t cp) {
  return cp == ' ' || (cp >= 0x09 && cp <= 0x0D) || cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F ||
         cp == 0x205F || cp == 0x3000;
}

bool isWordSeparator(const uint32_t cp) {
  return isSpace(cp) || cp == ',' || cp == ';' || cp == '&' || cp == '.' || cp == '/' || cp == '(' || cp == ')';
}

// Decodes one code point from [p, end); malformed input yields U+FFFD and
// consumes one byte, so both sides of a comparison degrade identically.
uint32_t decode(const unsigned char*& p, const unsigned char* end) {
  const unsigned char lead = *p++;
  if (lead < 0x80) return lead;
  int extra = 0;
  uint32_t cp = 0;
  if ((lead & 0xE0) == 0xC0) {
    extra = 1;
    cp = lead & 0x1F;
  } else if ((lead & 0xF0) == 0xE0) {
    extra = 2;
    cp = lead & 0x0F;
  } else if ((lead & 0xF8) == 0xF0) {
    extra = 3;
    cp = lead & 0x07;
  } else {
    return REPLACEMENT_GLYPH;
  }
  if (end - p < extra) return REPLACEMENT_GLYPH;
  for (int i = 0; i < extra; ++i) {
    if ((p[i] & 0xC0) != 0x80) return REPLACEMENT_GLYPH;
    cp = (cp << 6) | (p[i] & 0x3F);
  }
  p += extra;
  return cp;
}

// Streams the normalised code points of a byte range: NFC via adjacent pair
// composition, ASCII case fold, trimmed, whitespace runs -> one ' '.
class Normalizer {
 public:
  Normalizer(const char* begin, const char* end)
      : p_(reinterpret_cast<const unsigned char*>(begin)), end_(reinterpret_cast<const unsigned char*>(end)) {}

  // Next code point, 0 at the end.
  uint32_t next() {
    bool sawSpace = false;
    for (;;) {
      uint32_t cp = take();
      if (cp == 0) return 0;  // trailing whitespace is dropped
      if (isSpace(cp)) {
        sawSpace = true;
        continue;
      }
      if (sawSpace && emitted_) {
        putBack(cp);
        return ' ';
      }
      for (uint32_t mark = peek(); mark != 0 && utf8IsCombiningMark(mark); mark = peek()) {
        const uint32_t composed = utf8ComposePair(cp, mark);
        if (composed == 0) break;
        cp = composed;
        take();
      }
      if (cp >= 'A' && cp <= 'Z') cp += 'a' - 'A';
      emitted_ = true;
      return cp;
    }
  }

 private:
  uint32_t take() {
    if (hasPeek_) {
      hasPeek_ = false;
      return peeked_;
    }
    if (p_ >= end_) return 0;
    const uint32_t cp = decode(p_, end_);
    return cp == 0 ? REPLACEMENT_GLYPH : cp;  // an embedded NUL must not end the stream early
  }
  uint32_t peek() {
    if (!hasPeek_) {
      peeked_ = take();
      hasPeek_ = true;
    }
    return peeked_;
  }
  void putBack(const uint32_t cp) {
    peeked_ = cp;
    hasPeek_ = true;
  }

  const unsigned char* p_;
  const unsigned char* end_;
  uint32_t peeked_ = 0;
  bool hasPeek_ = false;
  bool emitted_ = false;
};

bool rangesEqual(const char* aBegin, const char* aEnd, const char* bBegin, const char* bEnd) {
  Normalizer a(aBegin, aEnd);
  Normalizer b(bBegin, bEnd);
  for (;;) {
    const uint32_t x = a.next();
    const uint32_t y = b.next();
    if (x != y) return false;
    if (x == 0) return true;
  }
}

bool isBlank(const char* text) {
  if (!text) return true;
  Normalizer n(text, text + std::strlen(text));
  return n.next() == 0;
}

// Iterates the words of [begin, end).
class Words {
 public:
  Words(const char* begin, const char* end) : p_(begin), end_(end) {}
  bool next(const char*& wordBegin, const char*& wordEnd) {
    skip(true);
    if (p_ >= end_) return false;
    wordBegin = p_;
    skip(false);
    wordEnd = p_;
    return true;
  }

 private:
  // Advances over separators (separators == true) or over word characters.
  void skip(const bool separators) {
    while (p_ < end_) {
      const unsigned char* cursor = reinterpret_cast<const unsigned char*>(p_);
      const uint32_t cp = decode(cursor, reinterpret_cast<const unsigned char*>(end_));
      if (isWordSeparator(cp) != separators) return;
      p_ = reinterpret_cast<const char*>(cursor);
    }
  }
  const char* p_;
  const char* end_;
};

bool containsWord(const char* textBegin, const char* textEnd, const char* wordBegin, const char* wordEnd) {
  Words words(textBegin, textEnd);
  const char* begin = nullptr;
  const char* end = nullptr;
  while (words.next(begin, end)) {
    if (rangesEqual(begin, end, wordBegin, wordEnd)) return true;
  }
  return false;
}

// Every word of the candidate name appears among the local author's words.
bool nameCoveredBy(const char* nameBegin, const char* nameEnd, const char* local, const char* localEnd) {
  Words words(nameBegin, nameEnd);
  const char* begin = nullptr;
  const char* end = nullptr;
  bool any = false;
  while (words.next(begin, end)) {
    any = true;
    if (!containsWord(local, localEnd, begin, end)) return false;
  }
  return any;
}

bool isEpubFormat(const char* format) {
  if (!format) return false;
  static constexpr char kEpub[] = "epub";
  for (size_t i = 0; i < sizeof(kEpub); ++i) {
    char c = format[i];
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (c != kEpub[i]) return false;
  }
  return true;
}
}  // namespace

bool normalize(const char* in, char* out, const size_t outSize) {
  if (!in || !out || outSize == 0) return false;
  out[0] = '\0';
  Normalizer n(in, in + std::strlen(in));
  size_t length = 0;
  for (uint32_t cp = n.next(); cp != 0; cp = n.next()) {
    char encoded[4];
    const size_t bytes = static_cast<size_t>(utf8AppendCodepoint(encoded, cp) - encoded);
    if (bytes >= outSize - length) return false;
    std::memcpy(out + length, encoded, bytes);
    length += bytes;
    out[length] = '\0';
  }
  return true;
}

bool titlesEqual(const char* a, const char* b) {
  if (!a || !b) return false;
  return rangesEqual(a, a + std::strlen(a), b, b + std::strlen(b));
}

bool authorMatches(const char* localAuthor, const char* candidateAuthors) {
  if (isBlank(localAuthor)) return true;
  if (!candidateAuthors) return false;
  const char* local = localAuthor;
  const char* localEnd = local + std::strlen(local);
  const char* name = candidateAuthors;
  for (;;) {
    const char* newline = std::strchr(name, '\n');
    const char* nameEnd = newline ? newline : name + std::strlen(name);
    if (nameCoveredBy(name, nameEnd, local, localEnd)) return true;
    if (!newline) return false;
    name = newline + 1;
  }
}

const char* linkMatchName(const LinkMatch match) {
  switch (match) {
    case LinkMatch::Linked:
      return "linked";
    case LinkMatch::NoLocalTitle:
      return "no_local_title";
    case LinkMatch::NoMatch:
      return "no_match";
    case LinkMatch::Ambiguous:
      return "ambiguous";
  }
  return "unknown";
}

LinkMatch pickTitleLink(const char* localTitle, const char* localAuthor, const api::SearchCandidate* candidates,
                        const size_t count, uint64_t& outId) {
  outId = 0;
  if (isBlank(localTitle)) return LinkMatch::NoLocalTitle;
  uint64_t found = 0;
  bool ambiguous = false;
  for (size_t i = 0; candidates && i < count; ++i) {
    const api::SearchCandidate& candidate = candidates[i];
    if (candidate.id == 0 || candidate.titleTruncated || !isEpubFormat(candidate.format)) continue;
    if (!titlesEqual(localTitle, candidate.title)) continue;
    if (!authorMatches(localAuthor, candidate.authors)) continue;
    if (found != 0 && found != candidate.id) ambiguous = true;
    found = candidate.id;
  }
  if (ambiguous) return LinkMatch::Ambiguous;
  if (found == 0) return LinkMatch::NoMatch;
  outId = found;
  return LinkMatch::Linked;
}

}  // namespace titlematch
}  // namespace bookfusion
