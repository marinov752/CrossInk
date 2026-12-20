#pragma once

// One streaming pass over a spine item that resolves many highlight ranges at once (R7):
// - FwToU16: a local clipping's source range -> BookFusion UTF-16 offsets, the hash of the covered text,
//   and quote_prefix / quote_suffix (visible text only, at most 32 UTF-16 units each);
// - U16ToFw: a BookFusion range -> CrossInk source offsets (snapped to visible text, see below) and the
//   hash of the covered text, for verification against quote_text;
// - every query may also carry a needle (a normalized quote): all its occurrences in the chapter are
//   found with a rolling hash and scored by prefix/suffix (relocation, uniqueness for adoption).
//
// Snapping: a u16 start inside hidden text (style/script, or text CrossInk does not count) moves forward
// to the next visible codepoint; a u16 end moves back to just after the last visible codepoint before
// it. A u16 offset between the halves of a surrogate pair, past the end of the chapter, or a range with
// no visible text is invalid.
//
// The normalized stream that is hashed and searched is the text CrossInk lays out (layoutCounted): it is
// what clipping texts are made of. Offsets are always source codepoints (srcCp).
//
// No allocation after begin(). A pass cannot be sliced: it runs one spine item to the end (or stops early
// when no query searches and every range is resolved).
//
// The offset rule (UTF-16 units of the text nodes under <body>, per spine item) follows crosspoint-sync
// (src/connectors/bookfusion-epub.ts: epubRangeOffsets), MIT License, Copyright (c) 2026 Justin Mitchell.

#include <cstddef>
#include <cstdint>
#include <memory>

#include "BfhlText.h"
#include "BfhlTypes.h"
#include "BookFusionStatus.h"

namespace bookfusion {
class ChapterSource;

namespace hl {

enum class QueryKind : uint8_t { SearchOnly, FwToU16, U16ToFw };

struct Placement {
  uint32_t fwStart = 0;
  uint32_t fwEnd = 0;
  uint32_t u16Start = 0;
  uint32_t u16End = 0;
  uint16_t paragraph = 0;
  // Search results: astral codepoints (two UTF-16 units each) the chapter had up to about the end of the
  // occurrence, saturating. 0: none, so the offsets of a highlight there cannot be off because of them.
  uint16_t astral = 0;
};

struct Query {
  // Input.
  QueryKind kind = QueryKind::SearchOnly;
  uint32_t from = 0;  // fw (FwToU16) or u16 (U16ToFw)
  uint32_t to = 0;
  uint32_t tag = 0;        // caller data
  uint64_t quoteHash = 0;  // needle: the normalized quote (also the expected covered hash)
  uint64_t headHash = 0;
  uint16_t quoteCps = 0;  // 0: no needle, no verification
  bool search = false;    // find every occurrence of the needle
  uint64_t prefixHash = 0;
  uint64_t suffixHash = 0;
  uint8_t prefixCps = 0;
  uint8_t suffixCps = 0;
  uint16_t paragraphHint = UINT16_MAX;  // tie-break between several occurrences

  // Range result.
  bool startFound = false;
  bool endFound = false;
  bool invalid = false;
  Placement range;
  Digest covered;
  bool verified() const { return valid() && quoteCps != 0 && covered.cps == quoteCps && covered.hash == quoteHash; }
  bool valid() const { return !invalid && startFound && endFound && range.fwStart < range.fwEnd; }

  // Context (FwToU16): raw visible text around the range.
  char prefix[kContextBytes + 1] = {};
  char suffix[kContextBytes + 1] = {};
  uint8_t prefixLen = 0;
  uint8_t suffixLen = 0;
  uint8_t suffixUnits = 0;

  // Search result.
  uint16_t matches = 0;  // occurrences of the needle
  int8_t bestScore = -1;
  uint16_t bestCount = 0;
  Placement best;  // first occurrence with the best prefix/suffix score
  uint16_t hintMatches = 0;
  Placement hint;              // an occurrence in paragraphHint
  bool overflow = false;       // too many overlapping candidates: the search is unreliable
  bool overlapsRange = false;  // an occurrence starts at range.fwStart (the verified range is one of them)

  // The single placement the search supports, if any.
  bool searchPlacement(Placement& out) const;
};

class Mapper {
 public:
  static constexpr size_t kSlots = 8;  // live candidates per query
  static constexpr size_t kRing = 128;

  Mapper() = default;
  Mapper(const Mapper&) = delete;
  Mapper& operator=(const Mapper&) = delete;

  // Allocates room for `capacity` queries (<= kMaxQueriesPerPass). False on OOM.
  bool begin(size_t capacity = kMaxQueriesPerPass);
  void clear();
  // nullptr when full.
  Query* add();
  size_t count() const { return count_; }
  Query& at(size_t i) { return queries_[i]; }
  const Query& at(size_t i) const { return queries_[i]; }

  // Streams CrossInk spine item `crossInkSpine` through a ChapterWalker. Status::Ok when the chapter was
  // walked (to its end or to an early stop).
  Status run(ChapterSource& source, int crossInkSpine);

  // Totals of the last run (valid when totalsKnown()).
  bool totalsKnown() const { return totalsKnown_; }
  uint32_t fwTotal() const { return fwTotal_; }
  uint32_t u16Total() const { return u16Total_; }
  uint32_t paragraphTotal() const { return paragraphTotal_; }

  // Feed interface (used by run(); public for tests that drive a walker themselves).
  struct Raw {
    uint32_t cp;
    uint32_t srcCp;
    uint32_t utf16;
    uint16_t paragraph;
    bool sourceCounted;
    bool layoutCounted;
  };
  void startPass();
  // False once every query is resolved and no query searches (the caller may stop the walk).
  bool feed(const Raw& raw);
  void endPass(uint32_t u16Total, bool totalsKnown, uint32_t fwTotal, uint32_t paragraphTotal);

 private:
  struct Slot {
    uint64_t pStart;  // prefix hash before the first codepoint
    uint64_t pEnd;    // prefix hash after the last codepoint (pending suffix)
    uint32_t nStart;
    uint32_t nEnd;  // 0 while the quote is incomplete
    Placement place;
    uint8_t prefixMatch;
    bool used;
  };
  struct RingEntry {
    uint64_t p;  // prefix hash after this codepoint
    uint32_t fw;
    uint32_t u16;
    uint16_t paragraph;
  };
  struct PrefixCp {
    uint32_t cp;
  };

  void onNormalized(const Normalizer::Item& item);
  void finishSlot(Query& q, Slot& slot, bool suffixMatch);
  void copyPrefix(Query& q) const;
  bool allResolved() const;
  uint64_t windowHash(uint32_t nFrom, uint32_t nTo) const;  // both inside the ring

  std::unique_ptr<Query[]> queries_;
  std::unique_ptr<Slot[]> slots_;
  size_t capacity_ = 0;
  size_t count_ = 0;
  bool anySearch_ = false;

  Normalizer norm_;
  RingEntry ring_[kRing] = {};
  uint64_t pow_[kHeadCps + 1] = {};
  uint64_t p_ = 0;
  uint32_t n_ = 0;
  uint16_t paragraph_ = 0;
  uint32_t prefixRing_[kContextCps] = {};
  uint8_t prefixStart_ = 0;
  uint8_t prefixCount_ = 0;
  uint32_t lastU16End_ = 0;
  uint16_t astral_ = 0;  // astral codepoints fed in this pass (saturating)
  bool totalsKnown_ = false;
  uint32_t fwTotal_ = 0;
  uint32_t u16Total_ = 0;
  uint32_t paragraphTotal_ = 0;
};

}  // namespace hl
}  // namespace bookfusion
