#pragma once

// Text helpers for BookFusion highlight sync: quote normalization, hashes,
// local fingerprints, ISO-8601 timestamps and colours. Pure and allocation
// free except where a std::string is returned or filled.
//
// norm(stream), applied identically to remote quotes, prefixes, suffixes,
// clipping texts and the chapter text walked on the device:
// 1. canonical composition with one codepoint of lookahead (utf8ComposePair, plus a small Cyrillic table:
//    utf8ComposePair covers Latin, Vietnamese and Hangul only);
// 2. drop JavaScript whitespace (U+0009-000D, U+0020, U+00A0, U+1680, U+2000-200A, U+2028, U+2029, U+202F,
//    U+205F, U+3000, U+FEFF) and the soft hyphen U+00AD;
// 3. map U+2018/U+2019 to ' and U+201C/U+201D to ".
// Hashes are polynomial over normalized codepoints, H = sum cp_i * B^(n-1-i) mod 2^64, so a window hash is
// P_end - P_start * B^len (rolling search in BfhlMapper).
//
// The normalization rules (JavaScript \s and U+00AD dropped, curly quotes mapped to straight ones) are
// ported from crosspoint-sync (src/connectors/bookfusion-epub.ts: normalizeEpubQuote), MIT License,
// Copyright (c) 2026 Justin Mitchell.

#include <cstddef>
#include <cstdint>
#include <string>

#include "BfhlTypes.h"

namespace bookfusion {
namespace hl {

inline constexpr uint64_t kHashBase = 0x100000001B3ULL;

// The composition of base + mark (Latin/Vietnamese/Hangul via utf8ComposePair, Cyrillic from our table), 0
// when the pair does not compose.
uint32_t composePair(uint32_t base, uint32_t mark);
bool isDroppedCodepoint(uint32_t cp);
uint32_t mapQuoteCodepoint(uint32_t cp);
// B^n mod 2^64.
uint64_t powBase(uint32_t n);

// Decodes one UTF-8 codepoint from [*p, end) and advances *p (at least one byte). Malformed input gives
// U+FFFD.
uint32_t decodeUtf8(const unsigned char** p, const unsigned char* end);
void appendUtf8(std::string& out, uint32_t cp);
// Number of bytes of `s` (at most maxBytes) that end on a codepoint boundary.
size_t utf8Prefix(const char* s, size_t length, size_t maxBytes);
inline uint8_t utf16Units(const uint32_t cp) { return cp >= 0x10000 ? 2 : 1; }

// Streaming norm(): push raw codepoints with two caller position spans each (for example fw and u16);
// emit(const Normalizer::Item&) receives normalized codepoints whose spans cover every raw codepoint that
// was composed into them. Dropped codepoints are not emitted.
class Normalizer {
 public:
  struct Item {
    uint32_t cp;
    uint32_t a0, a1;  // first span [a0, a1)
    uint32_t b0, b1;  // second span [b0, b1)
  };

  template <typename Emit>
  void push(const uint32_t cp, const uint32_t a0, const uint32_t a1, const uint32_t b0, const uint32_t b1,
            Emit&& emit) {
    if (pending_) {
      const uint32_t composed = composePair(item_.cp, cp);
      if (composed != 0) {
        item_.cp = composed;
        item_.a1 = a1;
        item_.b1 = b1;
        return;
      }
      out(emit);
    }
    item_ = Item{cp, a0, a1, b0, b1};
    pending_ = true;
  }
  template <typename Emit>
  void flush(Emit&& emit) {
    if (pending_) out(emit);
  }
  void reset() { pending_ = false; }
  bool pending() const { return pending_; }

 private:
  template <typename Emit>
  void out(Emit& emit) {
    pending_ = false;
    if (isDroppedCodepoint(item_.cp)) return;
    Item item = item_;
    item.cp = mapQuoteCodepoint(item.cp);
    emit(item);
  }
  Item item_{};
  bool pending_ = false;
};

// Polynomial digest of a normalized codepoint stream.
struct Digest {
  uint64_t hash = 0;
  uint64_t head = 0;  // first kHeadCps codepoints
  uint32_t cps = 0;
  void add(uint32_t cp) {
    hash = hash * kHashBase + cp;
    if (cps < kHeadCps) head = head * kHashBase + cp;
    ++cps;
  }
  uint16_t cps16() const { return cps > UINT16_MAX ? UINT16_MAX : static_cast<uint16_t>(cps); }
};

// Hash of the last (prefix) or first (suffix) kContextCps normalized codepoints of a context string.
struct ContextDigest {
  uint64_t hash = 0;
  uint8_t cps = 0;
};

// Streaming prefix context: keeps the last kContextCps normalized codepoints.
class PrefixWindow {
 public:
  void add(uint32_t cp) {
    ring_[(start_ + count_) % kContextCps] = cp;
    if (count_ < kContextCps) {
      ++count_;
    } else {
      start_ = static_cast<uint8_t>((start_ + 1) % kContextCps);
    }
  }
  ContextDigest digest() const;
  void reset() { start_ = count_ = 0; }

 private:
  uint32_t ring_[kContextCps] = {};
  uint8_t start_ = 0;
  uint8_t count_ = 0;
};

Digest digestText(const char* text, size_t length);
inline Digest digestText(const std::string& text) { return digestText(text.data(), text.size()); }

// Clip texts are built from layout words, and some layout words have no source text: list markers ("•",
// "12.") at the start of a line and table cell labels ("Tab Row 2, Cell 3:"). `out` receives the text
// without them (other lines unchanged). Returns false (and leaves `out` empty) when there are none.
bool stripLayoutMarkers(const std::string& text, std::string& out);

// Fills the text fields of a local record (quote digest, and the stripped form when it differs).
void describeLocalText(LocalRec& rec, const std::string& text);
ContextDigest prefixDigest(const char* text, size_t length);
ContextDigest suffixDigest(const char* text, size_t length);

// FNV-1a 32 of the note bytes; 0 for an empty note, never kUnknown.
uint32_t noteHash(const char* text, size_t length);
inline uint32_t noteHash(const std::string& text) { return noteHash(text.data(), text.size()); }

// Identity of a local clipping that needs no sync key: FNV-1a 64 over the creation timestamp, the CrossInk
// spine index, the text length and the text bytes (all fixed once a record exists). Never 0.
uint64_t localFingerprint(uint32_t timestamp, uint16_t spine, const char* text, size_t length);
inline uint64_t localFingerprint(const uint32_t timestamp, const uint16_t spine, const std::string& text) {
  return localFingerprint(timestamp, spine, text.data(), text.size());
}

// "YYYY-MM-DDTHH:MM:SS" with an optional fraction and "Z" or "+00:00" -> unix seconds. False otherwise.
bool parseIsoUtc(const char* text, size_t length, uint32_t& out);
// unix seconds -> "YYYY-MM-DDTHH:MM:SSZ" (21 bytes with the NUL).
void formatIsoUtc(uint32_t epoch, char out[21]);

// "#rrggbb" (any case) -> 0x00RRGGBB; empty -> kColourNone; anything else -> kColourCustom | hash.
uint32_t parseColour(const char* text, size_t length);
// A plain colour -> "#rrggbb" (lowercase, 8 bytes with the NUL). False for none/custom/unknown.
bool formatColour(uint32_t colour, char out[8]);

// Sync keys of BookFusion imports: scope(16 hex) + "bf" + 1..10 decimal digits. Returns the id (0 when
// `key` does not have that exact shape). `scopeOut` (17 bytes) receives the scope when not null.
uint32_t importIdFromKey(const char* key, size_t length, char* scopeOut = nullptr);
// scope + "bf" + id.
std::string importKey(const char* scope, uint32_t id);

}  // namespace hl
}  // namespace bookfusion
