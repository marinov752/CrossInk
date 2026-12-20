#include "BfhlMapper.h"

#include <Logging.h>
#include <Memory.h>

#include <cstring>

#include "BookFusionChapterWalker.h"
#include "BookFusionSource.h"

namespace bookfusion {
namespace hl {
namespace {

struct WalkContext {
  Mapper* mapper;
  ChapterWalker* walker;
  bool stopRequested;
};

void observe(void* context, const ChapterWalker::CodepointInfo& info) {
  auto* ctx = static_cast<WalkContext*>(context);
  if (!info.inBody || ctx->stopRequested) return;
  const Mapper::Raw raw{
      info.cp,           info.before.srcCp, info.before.utf16, info.before.paragraphIndex, info.sourceCounted,
      info.layoutCounted};
  if (!ctx->mapper->feed(raw)) {
    ctx->stopRequested = true;
    ctx->walker->requestStop();
  }
}

}  // namespace

bool Query::searchPlacement(Placement& out) const {
  if (overflow || matches == 0) return false;
  if (matches == 1 || (bestScore > 0 && bestCount == 1)) {
    out = best;
    return true;
  }
  if (paragraphHint != UINT16_MAX && hintMatches == 1) {
    out = hint;
    return true;
  }
  return false;
}

bool Mapper::begin(const size_t capacity) {
  const size_t cap = capacity == 0 || capacity > kMaxQueriesPerPass ? kMaxQueriesPerPass : capacity;
  if (capacity_ != cap) {
    queries_ = makeUniqueNoThrow<Query[]>(cap);
    slots_ = makeUniqueNoThrow<Slot[]>(cap * kSlots);
    if (!queries_ || !slots_) {
      queries_.reset();
      slots_.reset();
      capacity_ = 0;
      LOG_ERR("BFH", "Mapper: no memory for %u queries", static_cast<unsigned>(cap));
      return false;
    }
    capacity_ = cap;
  }
  pow_[0] = 1;
  for (size_t i = 1; i <= kHeadCps; ++i) pow_[i] = pow_[i - 1] * kHashBase;
  clear();
  return true;
}

void Mapper::clear() {
  count_ = 0;
  anySearch_ = false;
}

Query* Mapper::add() {
  if (count_ >= capacity_) return nullptr;
  // Copied from a static empty query: no Query temporary (about 400 B) on the caller stack.
  static const Query kEmpty{};
  Query& q = queries_[count_++];
  q = kEmpty;
  return &q;
}

void Mapper::startPass() {
  norm_.reset();
  p_ = 0;
  n_ = 0;
  paragraph_ = 0;
  prefixStart_ = prefixCount_ = 0;
  lastU16End_ = 0;
  astral_ = 0;
  totalsKnown_ = false;
  fwTotal_ = u16Total_ = paragraphTotal_ = 0;
  ring_[0] = RingEntry{0, 0, 0, 0};
  anySearch_ = false;
  for (size_t i = 0; i < count_; ++i) {
    Query& q = queries_[i];
    if (q.quoteCps == 0) q.search = false;
    if (q.search) anySearch_ = true;
    if (q.kind != QueryKind::SearchOnly && q.from >= q.to) q.invalid = true;
    for (size_t s = 0; s < kSlots; ++s) slots_[i * kSlots + s].used = false;
  }
}

void Mapper::copyPrefix(Query& q) const {
  // Newest first, up to kContextUnits units, whole codepoints only.
  size_t units = 0;
  uint8_t take = 0;
  while (take < prefixCount_) {
    const uint32_t cp = prefixRing_[(prefixStart_ + prefixCount_ - 1 - take) % kContextCps];
    if (units + utf16Units(cp) > kContextUnits) break;
    units += utf16Units(cp);
    ++take;
  }
  std::string text;
  for (uint8_t i = static_cast<uint8_t>(prefixCount_ - take); i < prefixCount_; ++i) {
    appendUtf8(text, prefixRing_[(prefixStart_ + i) % kContextCps]);
  }
  const size_t length = text.size() > kContextBytes ? kContextBytes : text.size();
  memcpy(q.prefix, text.data(), length);
  q.prefix[length] = '\0';
  q.prefixLen = static_cast<uint8_t>(length);
}

bool Mapper::feed(const Raw& raw) {
  const uint8_t units = utf16Units(raw.cp);
  const uint32_t u = raw.utf16;
  const bool visible = raw.sourceCounted;
  lastU16End_ = u + units;
  paragraph_ = raw.paragraph;
  if (units == 2 && astral_ < UINT16_MAX) ++astral_;

  for (size_t i = 0; i < count_; ++i) {
    Query& q = queries_[i];
    if (q.invalid) continue;
    if (q.kind == QueryKind::U16ToFw) {
      if (q.endFound) continue;
      if (units == 2 && (q.from == u + 1 || q.to == u + 1)) {
        q.invalid = true;
        continue;
      }
      if (u >= q.to) {
        q.endFound = true;
        continue;
      }
      if (!visible) continue;
      if (!q.startFound && u >= q.from) {
        q.startFound = true;
        q.range.fwStart = raw.srcCp;
        q.range.u16Start = u;
        q.range.paragraph = raw.paragraph;
      }
      if (q.startFound && u + units <= q.to) {
        q.range.fwEnd = raw.srcCp + 1;
        q.range.u16End = u + units;
      }
    } else if (q.kind == QueryKind::FwToU16) {
      if (!visible) continue;
      if (!q.startFound && raw.srcCp >= q.from) {
        if (raw.srcCp != q.from) {
          q.invalid = true;
          continue;
        }
        q.startFound = true;
        q.range.fwStart = raw.srcCp;
        q.range.u16Start = u;
        q.range.paragraph = raw.paragraph;
        copyPrefix(q);
      }
      if (!q.startFound) continue;
      if (raw.srcCp < q.to) {
        q.range.fwEnd = raw.srcCp + 1;
        q.range.u16End = u + units;
        if (raw.srcCp + 1 == q.to) q.endFound = true;
      } else if (q.suffixUnits + units <= kContextUnits) {
        std::string piece;
        appendUtf8(piece, raw.cp);
        if (q.suffixLen + piece.size() <= kContextBytes) {
          memcpy(q.suffix + q.suffixLen, piece.data(), piece.size());
          q.suffixLen = static_cast<uint8_t>(q.suffixLen + piece.size());
          q.suffix[q.suffixLen] = '\0';
          q.suffixUnits = static_cast<uint8_t>(q.suffixUnits + units);
        }
      } else {
        q.suffixUnits = kContextUnits + 1;  // complete
      }
    }
  }

  if (visible) {
    prefixRing_[(prefixStart_ + prefixCount_) % kContextCps] = raw.cp;
    if (prefixCount_ < kContextCps) {
      ++prefixCount_;
    } else {
      prefixStart_ = static_cast<uint8_t>((prefixStart_ + 1) % kContextCps);
    }
    if (raw.layoutCounted) {
      norm_.push(raw.cp, raw.srcCp, raw.srcCp + 1, u, u + units,
                 [this](const Normalizer::Item& item) { onNormalized(item); });
    }
  }
  return anySearch_ || !allResolved();
}

bool Mapper::allResolved() const {
  for (size_t i = 0; i < count_; ++i) {
    const Query& q = queries_[i];
    if (q.invalid) continue;
    if (q.kind == QueryKind::U16ToFw && !q.endFound) return false;
    if (q.kind == QueryKind::FwToU16 && (!q.endFound || q.suffixUnits <= kContextUnits)) return false;
  }
  // The normalizer holds one codepoint back, but it lies past every resolved end (a FwToU16 suffix is
  // complete, a U16ToFw end was seen), so no covered digest waits for it; endPass() flushes it.
  return true;
}

uint64_t Mapper::windowHash(const uint32_t nFrom, const uint32_t nTo) const {
  return ring_[nTo % kRing].p -
         ring_[nFrom % kRing].p * (nTo - nFrom <= kHeadCps ? pow_[nTo - nFrom] : powBase(nTo - nFrom));
}

void Mapper::onNormalized(const Normalizer::Item& item) {
  p_ = p_ * kHashBase + item.cp;
  ++n_;
  ring_[n_ % kRing] = RingEntry{p_, item.a0, item.b0, paragraph_};

  for (size_t i = 0; i < count_; ++i) {
    Query& q = queries_[i];
    if (q.kind == QueryKind::FwToU16 && q.startFound && item.a0 >= q.from && item.a1 <= q.to) q.covered.add(item.cp);
    if (q.kind == QueryKind::U16ToFw && q.startFound && !q.invalid && item.b0 >= q.range.u16Start && item.b1 <= q.to) {
      q.covered.add(item.cp);
    }
    if (!q.search) continue;

    Slot* slots = &slots_[i * kSlots];
    // Pending suffix checks and quote completions.
    for (size_t s = 0; s < kSlots; ++s) {
      Slot& slot = slots[s];
      if (!slot.used) continue;
      if (slot.nEnd == 0) {
        if (n_ - slot.nStart == q.quoteCps) {
          if (p_ - slot.pStart * powBase(q.quoteCps) != q.quoteHash) {
            slot.used = false;
            continue;
          }
          slot.nEnd = n_;
          slot.pEnd = p_;
          slot.place.fwEnd = item.a1;
          slot.place.u16End = item.b1;
          slot.place.astral = astral_;
          if (q.suffixCps == 0) finishSlot(q, slot, false);
        }
      } else if (n_ - slot.nEnd == q.suffixCps) {
        finishSlot(q, slot, p_ - slot.pEnd * pow_[q.suffixCps] == q.suffixHash);
      }
    }
    // A new candidate: the head window ending here.
    const uint32_t w = q.quoteCps < kHeadCps ? q.quoteCps : kHeadCps;
    if (n_ < w || windowHash(n_ - w, n_) != q.headHash) continue;
    const uint32_t nStart = n_ - w;
    Slot* free = nullptr;
    for (size_t s = 0; s < kSlots && !free; ++s) {
      if (!slots[s].used) free = &slots[s];
    }
    if (!free) {
      q.overflow = true;
      continue;
    }
    const RingEntry& first = ring_[(nStart + 1) % kRing];
    Slot slot{};
    slot.used = true;
    slot.nStart = nStart;
    slot.pStart = ring_[nStart % kRing].p;
    slot.place.fwStart = first.fw;
    slot.place.u16Start = first.u16;
    slot.place.paragraph = first.paragraph;
    slot.prefixMatch =
        q.prefixCps != 0 && nStart >= q.prefixCps && windowHash(nStart - q.prefixCps, nStart) == q.prefixHash;
    if (w == q.quoteCps) {
      // The head is the whole quote (head hash == quote hash for short quotes).
      slot.nEnd = n_;
      slot.pEnd = p_;
      slot.place.fwEnd = item.a1;
      slot.place.u16End = item.b1;
      slot.place.astral = astral_;
      *free = slot;
      if (q.suffixCps == 0) finishSlot(q, *free, false);
    } else {
      *free = slot;
    }
  }
}

void Mapper::finishSlot(Query& q, Slot& slot, const bool suffixMatch) {
  slot.used = false;
  if (q.matches < UINT16_MAX) ++q.matches;
  const int8_t score = static_cast<int8_t>(slot.prefixMatch + (suffixMatch ? 1 : 0));
  if (score > q.bestScore) {
    q.bestScore = score;
    q.bestCount = 1;
    q.best = slot.place;
  } else if (score == q.bestScore && q.bestCount < UINT16_MAX) {
    ++q.bestCount;
  }
  if (q.paragraphHint != UINT16_MAX && slot.place.paragraph == q.paragraphHint) {
    if (q.hintMatches == 0) q.hint = slot.place;
    if (q.hintMatches < UINT16_MAX) ++q.hintMatches;
  }
  if (q.kind != QueryKind::SearchOnly && q.startFound && slot.place.fwStart == q.range.fwStart) q.overlapsRange = true;
}

void Mapper::endPass(const uint32_t u16Total, const bool totalsKnown, const uint32_t fwTotal,
                     const uint32_t paragraphTotal) {
  norm_.flush([this](const Normalizer::Item& item) { onNormalized(item); });
  totalsKnown_ = totalsKnown;
  u16Total_ = totalsKnown ? u16Total : lastU16End_;
  fwTotal_ = fwTotal;
  paragraphTotal_ = paragraphTotal;
  for (size_t i = 0; i < count_; ++i) {
    Query& q = queries_[i];
    if (q.kind == QueryKind::U16ToFw && !q.endFound && !q.invalid && totalsKnown) {
      // The chapter ended before `to`: valid only when `to` is exactly its end.
      if (q.to == u16Total) {
        q.endFound = true;
      } else {
        q.invalid = true;
      }
    }
    if (q.kind == QueryKind::FwToU16 && q.suffixUnits > kContextUnits) q.suffixUnits = kContextUnits;
    if (!q.search) continue;
    // Candidates waiting for a suffix at the end of the chapter: the suffix did not match in full.
    Slot* slots = &slots_[i * kSlots];
    for (size_t s = 0; s < kSlots; ++s) {
      if (slots[s].used && slots[s].nEnd != 0) {
        finishSlot(q, slots[s], false);
      } else {
        slots[s].used = false;
      }
    }
  }
}

Status Mapper::run(ChapterSource& source, const int crossInkSpine) {
  auto walker = makeUniqueNoThrow<ChapterWalker>();
  if (!walker) {
    LOG_ERR("BFH", "Mapper: no memory for the walker");
    return Status::NoMemory;
  }
  if (!walker->beginScan()) return Status::NoMemory;
  WalkContext ctx{this, walker.get(), false};
  walker->setObserver(&observe, &ctx);
  startPass();
  if (!source.streamSpineItem(crossInkSpine, *walker)) {
    walker->finish();
    return Status::ReadFailed;
  }
  const Status status = walker->finish();
  if (status != Status::Ok) return status;
  const auto& totals = walker->totals();
  endPass(walker->utf16Total(), walker->totalsKnown(), totals.srcCp, totals.paragraphIndex);
  return Status::Ok;
}

}  // namespace hl
}  // namespace bookfusion
