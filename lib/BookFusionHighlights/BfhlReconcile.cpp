#include "BfhlReconcile.h"

#include <Logging.h>
#include <Memory.h>

#include <algorithm>

#include "BfhlText.h"
#include "BookFusionSource.h"

namespace bookfusion {
namespace hl {
namespace {

constexpr const char* kMergeMarker = "\n[BookFusion] ";

bool remoteEdited(const MapEntry& entry, const RemoteRec& remote) {
  return (entry.baseNote != kUnknown && remote.noteHash != entry.baseNote) ||
         (entry.baseColour != kUnknown && remote.colour != entry.baseColour);
}

bool hasPayload(const Map& map, const MapEntry& entry) {
  const EntryText* t = map.textPtr(entry);
  return t && !t->quote.empty();
}

uint32_t distance(const uint32_t a, const uint32_t b) { return a > b ? a - b : b - a; }

bool alive(const MapEntry& entry) { return static_cast<uint8_t>(entry.state) != 0xFF; }

// Interop F3: KOReader's BookFusion plugin counts a 4-byte character as two units of a crengine offset that
// counts it as one, so its highlights after an emoji (in the same text node) are stored a few units short.
// True when `found` (the quote's only occurrence) is just that: after astral characters, and the stored
// offsets fall short of it by no more than their count (at most kMaxShift).
bool astralShifted(const RemoteRec& remote, const Placement& found) {
  constexpr uint32_t kMaxShift = 4;
  const uint32_t limit = found.astral < kMaxShift ? found.astral : kMaxShift;
  if (limit == 0 || found.u16Start <= remote.start || found.u16End < remote.end) return false;
  const uint32_t shift = found.u16Start - remote.start;
  const uint32_t endShift = found.u16End - remote.end;
  return shift <= limit && endShift >= shift && endShift - shift <= limit;
}

}  // namespace

bool Reconciler::begin(Map& map, std::vector<LocalRec>& locals, std::vector<RemoteRec>& remotes,
                       const std::vector<uint64_t>& evidence, const Options& options) {
  map_ = &map;
  locals_ = &locals;
  remotes_ = &remotes;
  evidence_ = &evidence;
  options_ = options;
  imports.clear();
  removals.clear();
  recoveries.clear();
  stats = ReconcileStats{};
  work_.clear();
  workPos_ = 0;
  workBuilt_ = false;
  editionChanged_ = false;
  evidenceApplied_ = false;
  phase_ = Phase::Done;

  constexpr uint8_t kVerdicts = kMapFlagEditionRefused | kMapFlagEditionChecked;
  if ((map.header.flags & kVerdicts) && map.header.editionFp != options.editionFp) {
    // A different file than the one of the last verdict (S3/OFF-5): no write until a list checks it again,
    // and highlights it could not place get another try.
    map.header.flags = static_cast<uint8_t>(map.header.flags & ~kVerdicts);
    editionChanged_ = true;
  }
  if (map.header.flags & kMapFlagEditionRefused) {
    if (!options.manual || !options.haveList) {
      stats.editionRefused = true;
      return false;
    }
  }
  if (!mapper_) mapper_ = makeUniqueNoThrow<Mapper>();
  if (!mapper_ || !mapper_->begin(kMaxQueriesPerPass)) {
    LOG_ERR("BFH", "Reconcile: no memory for the mapper");
    return false;
  }
  match();
  phase_ = Phase::Passes;
  return true;
}

int Reconciler::localIndex(const uint64_t fp) const {
  if (fp == 0) return -1;
  const auto& locals = *locals_;
  for (size_t i = 0; i < locals.size(); ++i) {
    if (locals[i].fp == fp) return static_cast<int>(i);
  }
  return -1;
}

int Reconciler::remoteIndex(const uint32_t id) const {
  if (id == 0) return -1;
  const auto& remotes = *remotes_;
  const auto it =
      std::lower_bound(remoteOrder_.begin(), remoteOrder_.end(), id,
                       [&remotes](const uint32_t index, const uint32_t value) { return remotes[index].id < value; });
  if (it == remoteOrder_.end() || remotes[*it].id != id) return -1;
  return static_cast<int>(*it);
}

bool Reconciler::evidenceFor(const uint64_t fp) const {
  for (const uint64_t e : *evidence_) {
    if (e == fp) return true;
  }
  return false;
}

void Reconciler::match() {
  Map& map = *map_;
  auto& locals = *locals_;
  auto& remotes = *remotes_;
  const size_t nl = locals.size();
  const size_t nr = options_.haveList ? remotes.size() : 0;
  localEntry_.assign(nl, -1);
  localDone_.assign(nl, 0);
  localNeedsAnchor_.assign(nl, 0);
  anchors_.assign(nl, Anchor{});
  remoteEntry_.assign(nr, -1);
  remoteDone_.assign(nr, 0);
  places_.assign(nr, Place{});
  remoteOrder_.resize(nr);
  for (size_t i = 0; i < nr; ++i) remoteOrder_[i] = static_cast<uint32_t>(i);
  std::sort(remoteOrder_.begin(), remoteOrder_.end(),
            [&remotes](const uint32_t a, const uint32_t b) { return remotes[a].id < remotes[b].id; });
  // Duplicate ids in one list: keep the first.
  for (size_t i = 1; i < nr; ++i) {
    if (remotes[remoteOrder_[i]].id == remotes[remoteOrder_[i - 1]].id) remoteDone_[remoteOrder_[i]] = 1;
  }
  // R1: a Paired entry without a remote id was never paired with anything (an earlier build could leave one
  // when the store changed under a sliced reconcile). It is a clipping waiting for its create, never a
  // highlight BookFusion deleted: it is anchored and created again, with its note.
  for (size_t i = 0; i < map.entries.size(); ++i) {
    MapEntry& e = map.entries[i];
    if (!alive(e) || e.state != PairState::Paired || e.remoteId != 0) continue;
    if (e.localFp == 0) {
      map.kill(i);
      continue;
    }
    e.state = PairState::LocalOnly;
    e.reason = Reason::None;
    e.missCount = 0;
    e.baseNote = kUnknown;
    e.baseColour = kUnknown;
    e.flags = static_cast<uint16_t>(e.flags & kFlagColourSet);
    LOG_INF("BFH", "Reconcile: an unpaired entry is created again");
  }
  // Entry of each remote: one walk over the map (first live entry with the id, as findRemote), not a map
  // scan per remote (CONC-5: 2000 remotes x 2000 entries).
  for (size_t i = 0; i < map.entries.size(); ++i) {
    const MapEntry& e = map.entries[i];
    if (!alive(e) || e.remoteId == 0) continue;
    const int r = remoteIndex(e.remoteId);
    if (r >= 0 && !remoteDone_[static_cast<size_t>(r)] && remoteEntry_[static_cast<size_t>(r)] < 0) {
      remoteEntry_[static_cast<size_t>(r)] = static_cast<int>(i);
    }
  }

  for (size_t l = 0; l < nl; ++l) {
    const LocalRec& local = locals[l];
    for (size_t k = 0; k < l; ++k) {
      if (locals[k].fp == local.fp) {
        localDone_[l] = 1;  // same second, chapter and text: one record (never pushed twice)
        break;
      }
    }
    if (localDone_[l]) continue;
    localEntry_[l] = map.findLocal(local.fp);
    if (localEntry_[l] >= 0) {
      const MapEntry& e = map.entries[static_cast<size_t>(localEntry_[l])];
      if ((e.state == PairState::Creating && !hasPayload(map, e) && !e.has(kFlagLocalDeleted)) ||
          (e.state == PairState::LocalOnly &&
           (e.reason == Reason::None || e.placerVersion != kPlacerVersion || editionChanged_))) {
        localNeedsAnchor_[l] = 1;
      }
      continue;
    }
    if (local.kind == LocalKind::ForeignImport) {
      localDone_[l] = 1;
      continue;
    }
    if (local.kind == LocalKind::OurImport) {
      // Re-pair by key (after a lost .map, or an import whose commit did not happen).
      const int existing = map.findRemote(local.importId);
      if (existing >= 0 && map.entries[static_cast<size_t>(existing)].localFp != 0 &&
          localIndex(map.entries[static_cast<size_t>(existing)].localFp) >= 0 &&
          map.entries[static_cast<size_t>(existing)].state == PairState::Paired) {
        MapEntry alias;
        alias.localFp = local.fp;
        alias.state = PairState::Alias;
        const MapEntry& pair = map.entries[static_cast<size_t>(existing)];
        alias.chapter = pair.chapter;  // F1: the pair it copies
        alias.bfStart = pair.bfStart;
        alias.bfEnd = pair.bfEnd;
        map.entries.push_back(alias);
        localEntry_[l] = static_cast<int>(map.entries.size() - 1);
        localDone_[l] = 1;
        ++stats.aliased;
        continue;
      }
      int index = existing;
      if (index < 0) {
        map.entries.push_back(MapEntry{});
        index = static_cast<int>(map.entries.size() - 1);
      }
      MapEntry& e = map.entries[static_cast<size_t>(index)];
      e.localFp = local.fp;
      e.remoteId = local.importId;
      if (e.state != PairState::Paired) {
        e.state = PairState::Paired;
        e.baseNote = kUnknown;
        e.baseColour = kUnknown;
      }
      e.reason = Reason::None;
      e.set(kFlagImported, true);
      e.set(kFlagLocalDeleted, false);
      localEntry_[l] = index;
      const int r = remoteIndex(local.importId);
      if (r >= 0) remoteEntry_[static_cast<size_t>(r)] = index;
      continue;
    }
    localNeedsAnchor_[l] = 1;
  }

  // Remote highlights that need placing. Skipped-full ones retry only while the store has room, and no
  // more of them than fit (CONC-3: no chapter passes for imports that cannot happen).
  size_t fullRetries = options_.maxClippings > options_.storeCount ? options_.maxClippings - options_.storeCount : 0;
  for (size_t r = 0; r < nr; ++r) {
    if (remoteDone_[r]) continue;
    const RemoteRec& remote = remotes[r];
    if (remote.has(kRemotePdf)) {
      remoteDone_[r] = 1;
      ++stats.pdf;
      continue;
    }
    const int e = remoteEntry_[r];
    if (e < 0) {
      places_[r].tried = true;
      continue;
    }
    const MapEntry& entry = map.entries[static_cast<size_t>(e)];
    switch (entry.state) {
      case PairState::RemoteUnplaced:
        places_[r].tried =
            entry.remoteUpdatedAt != remote.updatedAt || entry.placerVersion != kPlacerVersion || editionChanged_;
        if (!places_[r].tried) ++stats.unplaced;
        break;
      case PairState::RemoteSkippedFull:
        if (fullRetries > 0) {
          places_[r].tried = true;
          --fullRetries;
        }
        break;
      case PairState::Paired:
        if (localIndex(entry.localFp) < 0) {
          const bool deleted = evidenceFor(entry.localFp) || entry.has(kFlagLocalDeleted);
          places_[r].tried = !deleted || remoteEdited(entry, remote);
        }
        break;
      default:
        break;
    }
  }
}

void Reconciler::runPass(ChapterSource& source) {
  Mapper& mapper = *mapper_;
  mapper.clear();
  const int spine = work_[workPos_].spine;
  const size_t first = workPos_;
  auto& locals = *locals_;
  auto& remotes = *remotes_;
  while (workPos_ < work_.size() && work_[workPos_].spine == spine) {
    const Work& w = work_[workPos_];
    Query* q = mapper.add();
    if (!q) break;
    q->tag = static_cast<uint32_t>(workPos_);
    if (w.context) {
      // The range is known (the search found it): only the context around it is read, no needle.
      const Anchor& a = anchors_[w.index];
      q->kind = QueryKind::FwToU16;
      q->from = a.fwStart;
      q->to = a.fwEnd;
    } else if (w.remote) {
      const RemoteRec& remote = remotes[w.index];
      q->kind = remote.has(kRemoteHasOffsets) ? QueryKind::U16ToFw : QueryKind::SearchOnly;
      q->from = remote.start;
      q->to = remote.end;
      q->quoteHash = remote.quoteHash;
      q->headHash = remote.headHash;
      q->quoteCps = remote.quoteCps;
      q->prefixHash = remote.prefixHash;
      q->prefixCps = remote.prefixCps;
      q->suffixHash = remote.suffixHash;
      q->suffixCps = remote.suffixCps;
    } else {
      const LocalRec& local = locals[w.index];
      q->kind = local.hasRange() ? QueryKind::FwToU16 : QueryKind::SearchOnly;
      q->from = local.srcStart;
      q->to = local.srcEnd;
      // OFF-3: list markers and cell labels are not in the chapter: the search looks for the text without
      // them (the range check below accepts either form). OFF-7: the clipping's paragraph index counts
      // CrossInk's layout blocks, not the mapper's, so it is no hint here.
      const bool alt = local.altCps != 0;
      q->quoteHash = alt ? local.altHash : local.quoteHash;
      q->headHash = alt ? local.altHead : local.headHash;
      q->quoteCps = alt ? local.altCps : local.quoteCps;
    }
    q->search = q->quoteCps != 0 && q->quoteCps != UINT16_MAX;
    ++workPos_;
  }
  const Status status = mapper.run(source, spine);
  ++stats.passes;
  size_t contextWanted = 0;
  for (size_t i = 0; i < mapper.count(); ++i) {
    const Query& q = mapper.at(i);
    const Work& w = work_[first + i];
    if (w.context) {
      Anchor& a = anchors_[w.index];
      // The same range as the search found (else the create goes without context, as before).
      if (status == Status::Ok && q.valid() && q.range.u16Start == a.u16Start && q.range.u16End == a.u16End) {
        a.prefix.assign(q.prefix, q.prefixLen);
        a.suffix.assign(q.suffix, q.suffixLen);
      } else {
        LOG_INF("BFH", "Reconcile: no context for a found range in spine %d", spine);
      }
    } else if (w.remote) {
      Place& p = places_[w.index];
      const RemoteRec& remote = remotes[w.index];
      p.spine = spine;
      p.fwTotal = mapper.fwTotal();
      p.unique = q.matches == 1 && !q.overflow;
      if (status != Status::Ok) {
        p.reason = Reason::Unplaceable;
        continue;
      }
      // Edition evidence (R6, OFF-2): only offsets that hold count for this file. A highlight found by its
      // quote elsewhere, or not at all, counts against it, as do ambiguous quotes behind wrong offsets.
      // Interop F3: a quote found once, just after offsets that KOReader shortened by the emoji before it,
      // counts neither way (placed by the search, like any relocation).
      const bool verified = q.verified();
      Placement found;
      const bool searched = !verified && q.searchPlacement(found);
      const bool shifted =
          searched && remote.has(kRemoteHasOffsets) && q.matches == 1 && !q.overflow && astralShifted(remote, found);
      if (remote.has(kRemoteHasOffsets)) {
        if (verified) {
          ++stats.verified;
        } else if (shifted) {
          ++stats.astralShifted;
        } else if (remote.quoteCps != 0) {
          ++stats.failed;
        }
      }
      if (verified) {
        p.placed = p.verified = true;
        p.range = q.range;
      } else if (searched) {
        p.placed = true;
        p.range = found;
        ++stats.relocated;
      } else if (remote.quoteCps == 0) {
        p.reason = Reason::NoText;
      } else if (q.matches > 1 || q.overflow) {
        p.reason = Reason::Ambiguous;
      } else {
        p.reason = (q.kind == QueryKind::U16ToFw && !q.valid()) ? Reason::BadOffsets : Reason::NotFound;
      }
    } else {
      Anchor& a = anchors_[w.index];
      LocalRec& local = locals[w.index];
      a.tried = true;
      a.unique = q.matches == 1 && !q.overflow;
      if (status != Status::Ok) {
        a.reason = Reason::Unplaceable;
        continue;
      }
      const bool rangeOk = q.kind == QueryKind::FwToU16 && q.valid();
      const bool rawOk = rangeOk && q.covered.cps == local.quoteCps && q.covered.hash == local.quoteHash;
      const bool altOk =
          !rawOk && rangeOk && local.altCps != 0 && q.covered.cps == local.altCps && q.covered.hash == local.altHash;
      Placement found;
      if (rawOk || altOk) {
        a.ok = a.rangeVerified = true;
        a.stripped = altOk;
        a.u16Start = q.range.u16Start;
        a.u16End = q.range.u16End;
        a.prefix.assign(q.prefix, q.prefixLen);
        a.suffix.assign(q.suffix, q.suffixLen);
      } else if (q.searchPlacement(found)) {
        a.ok = true;
        a.stripped = local.altCps != 0;  // the search used the stripped text
        a.u16Start = found.u16Start;
        a.u16End = found.u16End;
        a.fwStart = found.fwStart;
        a.fwEnd = found.fwEnd;
        a.prefix.clear();
        a.suffix.clear();
        ++contextWanted;
      } else {
        a.reason = q.matches > 1 || q.overflow ? Reason::Ambiguous : Reason::NotFound;
      }
      if (a.ok && a.stripped) {
        // From here on the record's quote is the stripped text (adoption compares it with BookFusion's).
        local.quoteHash = local.altHash;
        local.headHash = local.altHead;
        local.quoteCps = local.altCps;
      }
    }
  }
  if (contextWanted == 0) return;
  // F2: the next step reads the context of the anchors this pass found by searching (one more pass over
  // the same spine item; work_ stays sorted by spine). A create is never sent without quote_prefix and
  // quote_suffix when its chapter has them.
  std::vector<Work> context;
  context.reserve(contextWanted);
  for (size_t i = 0; i < mapper.count(); ++i) {
    const Work& w = work_[first + i];
    if (w.remote || w.context) continue;
    const Anchor& a = anchors_[w.index];
    if (a.ok && !a.rangeVerified && a.fwStart < a.fwEnd) context.push_back(Work{spine, false, w.index, true});
  }
  work_.insert(work_.begin() + static_cast<std::ptrdiff_t>(workPos_), context.begin(), context.end());
}

size_t Reconciler::passesLeft() const {
  size_t passes = 0;
  int spine = -2;
  for (size_t i = workPos_; i < work_.size(); ++i) {
    if (work_[i].spine != spine) {
      ++passes;
      spine = work_[i].spine;
    }
  }
  return passes;
}

void Reconciler::buildWork(const ChapterMap& chapters) {
  auto& locals = *locals_;
  auto& remotes = *remotes_;
  for (size_t l = 0; l < locals.size(); ++l) {
    if (!localNeedsAnchor_[l] || localDone_[l]) continue;
    Anchor& a = anchors_[l];
    const LocalRec& local = locals[l];
    const int chapter = chapters.chapterForSpine(local.spine);
    if (local.tableSelection) {
      a.tried = true;
      a.reason = Reason::TableSelection;
    } else if (local.quoteCps == 0) {
      a.tried = true;
      a.reason = Reason::NoText;
    } else if (chapter < 0) {
      a.tried = true;
      a.reason = Reason::NoChapter;
    } else {
      a.chapter = static_cast<uint16_t>(chapter);
      work_.push_back(Work{local.spine, false, static_cast<uint32_t>(l)});
    }
  }
  for (size_t r = 0; r < places_.size(); ++r) {
    Place& p = places_[r];
    if (!p.tried || remoteDone_[r]) continue;
    const RemoteRec& remote = remotes[r];
    const int spine = remote.has(kRemoteHasChapter) ? chapters.spineForChapter(remote.chapter) : -1;
    if (remote.has(kRemoteOversize)) {
      // B-M7: its quote was not read (larger than the list buffer): nothing to place or import, so no
      // chapter pass, and no say about the edition. It is kept as a highlight this book cannot show.
      p.reason = Reason::Oversize;
      continue;
    }
    if (spine < 0) {
      p.reason = Reason::NoChapter;
      if (remote.has(kRemoteHasOffsets)) ++stats.failed;
      continue;
    }
    work_.push_back(Work{spine, true, static_cast<uint32_t>(r)});
  }
  std::stable_sort(work_.begin(), work_.end(), [](const Work& a, const Work& b) { return a.spine < b.spine; });
  workBuilt_ = true;
}

void Reconciler::deferRest() {
  if (phase_ != Phase::Passes) return;
  // Records not reached are left as they were: a remote is neither imported nor marked unplaced, a local
  // clipping is not queued; the next sync tries them again.
  if (workPos_ >= work_.size()) return;
  for (size_t i = workPos_; i < work_.size(); ++i) {
    const Work& w = work_[i];
    if (w.context) continue;  // the anchor stands; its create goes without context
    if (w.remote) {
      places_[w.index].tried = false;
    } else {
      anchors_[w.index] = Anchor{};
    }
    ++stats.deferredWork;
  }
  workPos_ = work_.size();
  LOG_INF("BFH", "Reconcile: %u records wait for the next sync", stats.deferredWork);
}

bool Reconciler::step(ChapterSource& source, const ChapterMap& chapters, TextSource& texts) {
  if (phase_ == Phase::Done || phase_ == Phase::Idle) return false;
  if (phase_ == Phase::Passes && !workBuilt_) {
    // The work list is a step of its own, so the caller sees passesLeft() before the first pass.
    buildWork(chapters);
    return true;
  }
  if (phase_ == Phase::Passes) {
    if (workPos_ < work_.size() && stats.passes >= kMaxPassesPerReconcile) deferRest();
    if (workPos_ < work_.size()) {
      runPass(source);
      return true;
    }
    phase_ = Phase::Decide;
  }
  decide(chapters, texts);
  phase_ = Phase::Done;
  return false;
}

bool Reconciler::editionVerdict() {
  MapHeader& h = map_->header;
  // OFF-2: only offsets that hold in this file speak for it; a quote found elsewhere does not.
  const uint32_t verified = stats.verified;
  const uint32_t failed = stats.failed;
  if (h.flags & kMapFlagEditionRefused) {
    if (options_.manual && verified >= 3 && failed == 0) {
      h.flags = static_cast<uint8_t>((h.flags & ~kMapFlagEditionRefused) | kMapFlagEditionChecked);
      h.editionFp = options_.editionFp;
      stats.editionCleared = true;
      return true;
    }
    stats.editionRefused = true;
    return false;
  }
  if ((failed >= 2 && verified == 0) || (failed >= 3 && failed > 2 * verified)) {
    h.flags = static_cast<uint8_t>((h.flags | kMapFlagEditionRefused) & ~kMapFlagEditionChecked);
    h.editionFp = options_.editionFp;
    stats.editionRefused = true;
    return false;
  }
  // R6: a list did not object to this file: creates may go out (until the file changes). A list cut
  // short that verified nothing is no evidence yet.
  if (options_.listComplete || verified > 0) {
    h.flags = static_cast<uint8_t>(h.flags | kMapFlagEditionChecked);
    h.editionFp = options_.editionFp;
  }
  return true;
}

void Reconciler::mergeNotes(MapEntry& entry, const RemoteRec& remote, TextSource& texts, const bool baseUnknown) {
  (void)baseUnknown;
  RemoteTexts rt;
  if (!texts.remoteTexts(remote, rt)) return;  // base unchanged: decided again next time
  const std::string& local = map_->noteOf(entry);
  std::string merged = local;
  merged += kMergeMarker;
  merged += rt.note;
  // C1: the base becomes the remote value just seen, so the merged note is a local edit (PATCHed next)
  // and the next list (remote == merged == local) is stable.
  entry.baseNote = remote.noteHash;
  entry.set(kFlagNoteSent, false);
  if (merged.size() <= kMaxTextBytes && !rt.noteCut) {
    map_->setNote(entry, merged);
    entry.set(kFlagNoteConflict, false);
    entry.set(kFlagNoteRejected, false);  // a new text: sent
    ++stats.merged;
  } else {
    recoveries.push_back(RecoveryNote{remote.id, rt.note});
    entry.set(kFlagNoteConflict, true);
    ++stats.noteConflicts;
  }
}

void Reconciler::pairEntry(MapEntry& entry, const RemoteRec& remote, TextSource& texts) {
  const uint32_t local = map_->localNoteHash(entry);
  bool pull = false;
  if (entry.baseNote == kUnknown) {
    // C2: an unknown base is learned from the remote first and never counts as an edit.
    if (local == remote.noteHash) {
      entry.baseNote = local;
      entry.set(kFlagNoteSent, false);
      entry.set(kFlagNoteConflict, false);  // both sides hold the same note: nothing is left to settle
    } else if (local == 0) {
      pull = true;
    } else if (remote.noteHash == 0) {
      entry.baseNote = 0;  // remote has no note: the local one is pushed
      entry.set(kFlagNoteSent, false);
    } else {
      mergeNotes(entry, remote, texts, true);
    }
  } else {
    const bool lc = local != entry.baseNote;
    const bool rc = remote.noteHash != entry.baseNote;
    if (rc && !lc) {
      pull = true;
    } else if (rc && lc) {
      if (local == remote.noteHash) {
        entry.baseNote = local;
        entry.set(kFlagNoteSent, false);
        entry.set(kFlagNoteConflict, false);  // both sides hold the same note: nothing is left to settle
      } else {
        mergeNotes(entry, remote, texts, false);
      }
    }
  }
  if (pull) {
    RemoteTexts rt;
    if (texts.remoteTexts(remote, rt)) {
      const std::string& old = map_->noteOf(entry);
      // Interop F2: the note this device sent is replaced by another device's edit (KOReader keeps its own
      // pending edit when both sides changed, then sends it). Unless the new note still contains it, the
      // recovery file keeps a copy: it may exist nowhere else.
      if (entry.has(kFlagNoteSent) && !old.empty() && rt.note.find(old) == std::string::npos) {
        recoveries.push_back(RecoveryNote{remote.id, old, true});
      }
      map_->setNote(entry, rt.note);
      entry.set(kFlagNoteReadOnly, rt.noteCut);
      entry.set(kFlagNoteConflict, false);
      entry.set(kFlagNoteSent, false);
      entry.baseNote = remote.noteHash;
      ++stats.notesPulled;
    }
  }
  // A refused note that is the agreed one again (edited back, or the same on BookFusion) is settled.
  if (entry.baseNote != kUnknown && map_->localNoteHash(entry) == entry.baseNote) entry.set(kFlagNoteRejected, false);
  // Colours: 3-way; a conflict goes to the remote side (cosmetic).
  const bool localColourEdit =
      entry.has(kFlagColourSet) && entry.baseColour != kUnknown && entry.localColour != entry.baseColour;
  if (entry.baseColour == kUnknown) {
    if (entry.has(kFlagColourSet) && remote.colour == kColourNone && entry.localColour != kColourNone) {
      entry.baseColour = kColourNone;  // remote has none: push the local one
    } else {
      if (entry.localColour != remote.colour) ++stats.coloursPulled;
      entry.localColour = remote.colour;
      entry.baseColour = remote.colour;
      entry.set(kFlagColourSet, false);
    }
  } else if (remote.colour != entry.baseColour) {
    if (entry.localColour != remote.colour) ++stats.coloursPulled;
    entry.localColour = remote.colour;
    entry.baseColour = remote.colour;
    entry.set(kFlagColourSet, false);
  } else if (!localColourEdit) {
    entry.localColour = remote.colour;
  }
}

void Reconciler::importRemote(const uint32_t r, int entryIndex, const bool restore, TextSource& texts) {
  Map& map = *map_;
  const RemoteRec& remote = (*remotes_)[r];
  const Place& p = places_[r];
  RemoteTexts rt;
  if (!texts.remoteTexts(remote, rt) || rt.quote.empty()) {
    if (entryIndex < 0) {
      map.entries.push_back(MapEntry{});
      entryIndex = static_cast<int>(map.entries.size() - 1);
    }
    MapEntry& e = map.entries[static_cast<size_t>(entryIndex)];
    if (!restore) {
      e.state = PairState::RemoteUnplaced;
      e.remoteId = remote.id;
      e.localFp = 0;
    }
    e.reason = Reason::NoText;
    e.remoteUpdatedAt = remote.updatedAt;
    e.placerVersion = kPlacerVersion;
    ++stats.unplaced;
    remoteDone_[r] = 1;
    return;
  }
  ImportAction a;
  a.remote = r;
  a.spine = static_cast<uint16_t>(p.spine);
  a.place = p.range;
  a.fwTotal = p.fwTotal;
  a.timestamp = rt.addedAt ? rt.addedAt : options_.now;
  a.text = std::move(rt.quote);
  a.fp = localFingerprint(a.timestamp, a.spine, a.text);
  a.restore = restore;
  const int existing = map.findLocal(a.fp);
  if ((existing >= 0 && existing != entryIndex) || localIndex(a.fp) >= 0) {
    // Same second, chapter and quote as a record we already have: a duplicate on BookFusion.
    if (entryIndex < 0) {
      map.entries.push_back(MapEntry{});
      entryIndex = static_cast<int>(map.entries.size() - 1);
    }
    MapEntry& e = map.entries[static_cast<size_t>(entryIndex)];
    if (!restore) {
      e.state = PairState::Alias;
      e.remoteId = remote.id;
      e.localFp = 0;
      ++stats.aliased;
    }
    remoteDone_[r] = 1;
    return;
  }
  if (entryIndex < 0) {
    map.entries.push_back(MapEntry{});
    entryIndex = static_cast<int>(map.entries.size() - 1);
  }
  MapEntry& e = map.entries[static_cast<size_t>(entryIndex)];
  // A restore keeps an unsent local note: it is merged with the remote one below (R4).
  const std::string oldNote = restore ? map.noteOf(e) : std::string();
  // S7: the old note is an unsent edit only when it differs from the base; otherwise it is the copy pulled
  // earlier and the remote note (edited since) replaces it.
  const bool unsentNote = !oldNote.empty() && noteHash(oldNote) != remote.noteHash &&
                          (e.baseNote == kUnknown || noteHash(oldNote) != e.baseNote);
  e.state = PairState::Paired;
  e.reason = Reason::None;
  e.remoteId = remote.id;
  e.localFp = a.fp;
  e.chapter = remote.chapter;
  e.bfStart = remote.start;
  e.bfEnd = remote.end;
  e.baseNote = remote.noteHash;
  e.baseColour = remote.colour;
  e.localColour = remote.colour;
  e.remoteUpdatedAt = remote.updatedAt;
  e.missCount = 0;
  e.flags = 0;
  e.set(kFlagImported, true);
  e.set(kFlagQuoteTruncated, rt.quoteCut);
  e.set(kFlagNoteReadOnly, rt.noteCut);
  map.setNote(e, rt.note);
  if (unsentNote) {
    map.setNote(e, oldNote);
    e.baseNote = kUnknown;
    pairEntry(e, remote, texts);
  }
  a.entry = entryIndex;
  imports.push_back(std::move(a));
  remoteDone_[r] = 1;
  remoteEntry_[r] = entryIndex;
  if (restore) {
    ++stats.restored;
  } else {
    ++stats.imported;
  }
}

void Reconciler::adopt(TextSource& texts) {
  Map& map = *map_;
  auto& locals = *locals_;
  auto& remotes = *remotes_;
  // M2: a create that may have reached BookFusion and whose clipping was then removed here. If the list
  // has it, it is claimed (never imported back) and deleted by the next push. S2: "it" is our own POST
  // only: same anchors, the added_at it sent (BookFusion keeps it to the second) and the note it sent,
  // unedited. A highlight made elsewhere on the same passage stays (it is imported like any other).
  // Only a deletion record (or the mark an earlier record left) makes it a deletion: a clipping that is
  // just missing (the book file moved, the record not written) is paired as it is, and decide() restores
  // it like any pair whose clipping vanished.
  if (options_.haveList) {
    const size_t entryCount = map.entries.size();
    for (size_t i = 0; i < entryCount; ++i) {
      MapEntry& m = map.entries[i];
      if (!alive(m) || m.state != PairState::Creating || !m.maybeSent() || m.addedAt == 0 ||
          localIndex(m.localFp) >= 0 || !hasPayload(map, m)) {
        continue;
      }
      // R4: the note of the POST that may have landed (recorded when it was first sent); a note edited since
      // does not make our own POST someone else's.
      const uint32_t sentNote = m.baseNote != kUnknown ? m.baseNote : map.localNoteHash(m);
      for (size_t r = 0; r < remotes.size(); ++r) {
        const RemoteRec& remote = remotes[r];
        if (remoteDone_[r] || remoteEntry_[r] >= 0 || !remote.has(kRemoteHasOffsets) || remote.chapter != m.chapter ||
            remote.start != m.bfStart || remote.end != m.bfEnd || remote.addedAt != m.addedAt ||
            remote.noteHash != sentNote) {
          continue;
        }
        const bool deleted = m.has(kFlagLocalDeleted) || evidenceFor(m.localFp);
        m.state = PairState::Paired;
        m.remoteId = remote.id;
        m.baseNote = remote.noteHash;
        m.baseColour = remote.colour;
        m.set(kFlagLocalDeleted, deleted);
        m.set(kFlagAttempted, false);
        m.set(kFlagSending, false);
        m.set(kFlagQuoteUnique, false);
        map.dropPayload(m);
        if (deleted) remoteDone_[r] = 1;  // else the remote stays open for the restore
        remoteEntry_[r] = static_cast<int>(i);
        ++stats.adopted;
        break;
      }
    }
  }
  for (size_t l = 0; l < locals.size(); ++l) {
    if (localDone_[l]) continue;
    const LocalRec& local = locals[l];
    const int entryIndex = localEntry_[l];
    uint16_t chapter = 0;
    uint32_t s = 0, e = 0;
    bool unique = false;
    bool rangeVerified = false;
    if (localNeedsAnchor_[l]) {
      const Anchor& a = anchors_[l];
      if (!a.ok) continue;
      chapter = a.chapter;
      s = a.u16Start;
      e = a.u16End;
      unique = a.unique;
      rangeVerified = a.rangeVerified;
    } else if (entryIndex >= 0 && map.entries[static_cast<size_t>(entryIndex)].state == PairState::Creating &&
               hasPayload(map, map.entries[static_cast<size_t>(entryIndex)])) {
      const MapEntry& c = map.entries[static_cast<size_t>(entryIndex)];
      chapter = c.chapter;
      s = c.bfStart;
      e = c.bfEnd;
      unique = c.has(kFlagQuoteUnique);
      rangeVerified = true;
    } else {
      continue;
    }

    if (options_.haveList) {
      int best = -1;
      bool strong = false;
      uint32_t bestDistance = UINT32_MAX;
      for (size_t r = 0; r < remotes.size(); ++r) {
        if (remoteDone_[r]) continue;
        const int re = remoteEntry_[r];
        // B-L8: a pair whose clipping is gone without a deletion record (decide() would restore it) and a new
        // clipping of the very same passage: the new clipping takes the pair, by an exact match only.
        bool orphan = false;
        if (re >= 0) {
          const PairState st = map.entries[static_cast<size_t>(re)].state;
          orphan = st == PairState::Paired && re != entryIndex && orphanPair(static_cast<size_t>(re), entryIndex);
          if (!orphan && st != PairState::RemoteUnplaced && st != PairState::RemoteSkippedFull) continue;
        }
        const RemoteRec& remote = remotes[r];
        if (!remote.has(kRemoteHasChapter) || remote.chapter != chapter) continue;
        const Place& p = places_[r];
        if ((remote.has(kRemoteHasOffsets) && remote.start == s && remote.end == e) ||
            (p.placed && local.hasRange() && p.range.fwStart == local.srcStart && p.range.fwEnd == local.srcEnd)) {
          best = static_cast<int>(r);
          strong = true;
          break;
        }
        if (orphan) continue;
        const bool sameQuote =
            (remote.quoteHash == local.quoteHash && remote.quoteCps == local.quoteCps) ||
            (local.altCps != 0 && remote.quoteHash == local.altHash && remote.quoteCps == local.altCps);
        if (!sameQuote) continue;
        // M4: a weak (quote) match only when the quote is unique in the chapter or the remote offsets did
        // not verify; never between two verified ranges that do not overlap.
        const bool remoteVerified = p.placed && p.verified;
        if (!unique && remoteVerified) continue;
        if (rangeVerified && remoteVerified && local.hasRange() &&
            (p.range.fwEnd <= local.srcStart || p.range.fwStart >= local.srcEnd)) {
          continue;
        }
        const uint32_t d = remote.has(kRemoteHasOffsets) ? distance(remote.start, s) : UINT32_MAX - 1;
        if (d < bestDistance) {
          bestDistance = d;
          best = static_cast<int>(r);
        }
      }
      if (best >= 0) {
        const RemoteRec& remote = remotes[static_cast<size_t>(best)];
        const int stale = remoteEntry_[static_cast<size_t>(best)];
        if (stale >= 0 && map.entries[static_cast<size_t>(stale)].state == PairState::Paired) {
          // B-L8: the pair lives on with the new clipping (its note, colour and bases stay; decide() then
          // treats it as any pair seen in the list). Before, the pair was restored as a second clipping and
          // the new clipping was created as a second highlight on BookFusion.
          MapEntry& pair = map.entries[static_cast<size_t>(stale)];
          if (entryIndex >= 0) {
            // A note typed on the new clipping before it was anchored (orphanPair() made sure the two fit).
            const std::string own = map.noteOf(map.entries[static_cast<size_t>(entryIndex)]);
            if (!own.empty()) {
              const std::string& held = map.noteOf(pair);
              const bool heldDirty = !held.empty() && (pair.baseNote == kUnknown || noteHash(held) != pair.baseNote);
              map.setNote(pair, heldDirty && held != own ? held + "\n" + own : own);
            }
            map.kill(static_cast<size_t>(entryIndex));
          }
          pair.localFp = local.fp;
          pair.missCount = 0;
          pair.set(kFlagImported, false);
          pair.set(kFlagLocalDeleted, false);
          pair.set(kFlagRemovalDeferred, false);
          localEntry_[l] = stale;
          localDone_[l] = 1;
          localNeedsAnchor_[l] = 0;
          remoteDone_[static_cast<size_t>(best)] = 1;  // nothing to restore
          ++stats.takenOver;
          LOG_INF("BFH", "Reconcile: pair %u -> the new clipping of its passage", static_cast<unsigned>(pair.remoteId));
          continue;
        }
        if (stale >= 0) map.kill(static_cast<size_t>(stale));
        int index = entryIndex;
        if (index < 0) {
          map.entries.push_back(MapEntry{});
          index = static_cast<int>(map.entries.size() - 1);
          localEntry_[l] = index;
        }
        MapEntry& m = map.entries[static_cast<size_t>(index)];
        // R4: a create whose POST may have landed: when BookFusion holds the note that POST carried, it is
        // our own and that note is the base, so a note edited here since is an ordinary edit (PATCHed),
        // not a conflict merged with itself.
        const uint32_t sentNote =
            m.state == PairState::Creating && m.maybeSent() && m.baseNote == remote.noteHash ? m.baseNote : kUnknown;
        m.state = PairState::Paired;
        m.reason = Reason::None;
        m.remoteId = remote.id;
        m.localFp = local.fp;
        m.chapter = remote.chapter;
        m.bfStart = remote.start;
        m.bfEnd = remote.end;
        m.missCount = 0;
        m.remoteUpdatedAt = remote.updatedAt;
        m.set(kFlagAttempted, false);
        m.set(kFlagSending, false);
        m.set(kFlagFresh, true);
        m.set(kFlagQuoteUnique, false);
        m.set(kFlagAwaitList, false);
        m.set(kFlagNoteSent, sentNote != kUnknown && sentNote != 0);
        m.baseNote = sentNote;
        m.baseColour = kUnknown;
        const bool deleted = m.has(kFlagLocalDeleted);
        map.dropPayload(m);
        pairEntry(m, remote, texts);
        m.set(kFlagLocalDeleted, deleted);
        localDone_[l] = 1;
        localNeedsAnchor_[l] = 0;
        remoteDone_[static_cast<size_t>(best)] = 1;
        remoteEntry_[static_cast<size_t>(best)] = index;
        ++stats.adopted;
        (void)strong;
        continue;
      }
    }

    if (!localNeedsAnchor_[l]) continue;
    // M1: a second local copy of a highlight that is already paired (for example the same highlight
    // arriving through the CrossPoint clipping server): never pushed, never deleted remotely.
    for (size_t k = 0; k < map.entries.size(); ++k) {
      const MapEntry& m = map.entries[k];
      if (!alive(m) || m.state != PairState::Paired || m.localFp == local.fp) continue;
      const int other = localIndex(m.localFp);
      if (other < 0) continue;
      const LocalRec& o = locals[static_cast<size_t>(other)];
      const bool sameAnchors = m.chapter == chapter && m.bfStart == s && m.bfEnd == e;
      const bool sameQuote =
          o.spine == local.spine && o.quoteHash == local.quoteHash && o.quoteCps == local.quoteCps && unique;
      if (!sameAnchors && !sameQuote) continue;
      // F1: the alias keeps the anchors of the pair it copies (copied before push_back moves the entries).
      const uint16_t pairChapter = m.chapter;
      const uint32_t pairStart = m.bfStart;
      const uint32_t pairEnd = m.bfEnd;
      int index = entryIndex;
      if (index < 0) {
        map.entries.push_back(MapEntry{});
        index = static_cast<int>(map.entries.size() - 1);
        localEntry_[l] = index;
      }
      MapEntry& alias = map.entries[static_cast<size_t>(index)];
      alias.state = PairState::Alias;
      alias.localFp = local.fp;
      alias.remoteId = 0;
      alias.chapter = pairChapter;
      alias.bfStart = pairStart;
      alias.bfEnd = pairEnd;
      localDone_[l] = 1;
      localNeedsAnchor_[l] = 0;
      ++stats.aliased;
      break;
    }
  }
}

// B-L8: the pair at `pairIndex` has lost its clipping without a deletion record (the book file was moved, the
// record was not written), so decide() would restore it; and the clipping asking (its own entry `ownIndex`,
// -1 when it has none) can take it over without losing a note: its own entry is not a create that may have
// reached BookFusion, and the two notes, when both are unsent edits, fit one note.
bool Reconciler::orphanPair(const size_t pairIndex, const int ownIndex) const {
  const Map& map = *map_;
  const MapEntry& pair = map.entries[pairIndex];
  if (!alive(pair) || pair.localFp == 0 || pair.remoteId == 0 || localIndex(pair.localFp) >= 0) return false;
  if (pair.has(kFlagLocalDeleted) || evidenceFor(pair.localFp)) return false;  // a deletion: DELETE, then create
  if (ownIndex < 0) return true;
  const MapEntry& own = map.entries[static_cast<size_t>(ownIndex)];
  if (!alive(own) || own.maybeSent() || own.has(kFlagLocalDeleted)) return false;
  const std::string& mine = map.noteOf(own);
  if (mine.empty()) return true;
  if (pair.has(kFlagNoteConflict) || pair.has(kFlagNoteReadOnly) || pair.has(kFlagNoteRejected)) return false;
  const std::string& held = map.noteOf(pair);
  const bool heldDirty = !held.empty() && (pair.baseNote == kUnknown || noteHash(held) != pair.baseNote);
  return !heldDirty || held == mine || held.size() + 1 + mine.size() <= kMaxTextBytes;
}

bool Reconciler::repoint(const size_t entryIndex, const LocalRec& local, TextSource& texts) {
  Map& map = *map_;
  const auto& remotes = *remotes_;
  const MapEntry& pair = map.entries[entryIndex];
  for (size_t k = 0; k < map.entries.size(); ++k) {
    const MapEntry& alias = map.entries[k];
    if (k == entryIndex || !alive(alias) || alias.state != PairState::Alias || alias.localFp != 0) continue;
    const int r = remoteIndex(alias.remoteId);
    if (r < 0) continue;
    const RemoteRec& remote = remotes[static_cast<size_t>(r)];
    if (!remote.has(kRemoteHasChapter) || remote.chapter != pair.chapter) continue;
    const bool sameAnchors = remote.has(kRemoteHasOffsets) && remote.start == pair.bfStart && remote.end == pair.bfEnd;
    const bool sameQuote =
        remote.quoteCps != 0 && remote.quoteHash == local.quoteHash && remote.quoteCps == local.quoteCps;
    if (!sameAnchors && !sameQuote) continue;
    const uint32_t oldId = pair.remoteId;
    map.kill(k);
    MapEntry& e = map.entries[entryIndex];
    e.remoteId = remote.id;
    if (remote.has(kRemoteHasOffsets) && (remote.start != e.bfStart || remote.end != e.bfEnd)) {
      // F1: the local copies of this pair follow its anchors.
      for (MapEntry& copy : map.entries) {
        if (alive(copy) && copy.state == PairState::Alias && copy.localFp != 0 && copy.chapter == e.chapter &&
            copy.bfStart == e.bfStart && copy.bfEnd == e.bfEnd) {
          copy.bfStart = remote.start;
          copy.bfEnd = remote.end;
        }
      }
      e.bfStart = remote.start;
      e.bfEnd = remote.end;
    }
    e.remoteUpdatedAt = remote.updatedAt;
    e.missCount = 0;
    e.set(kFlagRemovalDeferred, false);
    e.baseNote = kUnknown;  // the other copy has its own note and colour: learned, merged or pulled
    e.baseColour = kUnknown;
    e.set(kFlagNoteSent, false);
    e.set(kFlagAwaitList, false);
    pairEntry(e, remote, texts);
    remoteEntry_[static_cast<size_t>(r)] = static_cast<int>(entryIndex);
    ++stats.repointed;
    LOG_INF("BFH", "Reconcile: pair %u -> remaining copy %u", static_cast<unsigned>(oldId),
            static_cast<unsigned>(remote.id));
    return true;
  }
  return false;
}

// F1: a local copy (Alias) of the pair at `pairIndex` whose clipping is still here: an import of the pair's
// own id, an alias that kept the pair's anchors, or (an alias of an older build, without anchors) the same
// quote in the chapter of the pair's remote. -1 when none.
int Reconciler::aliasCopyOf(const size_t pairIndex, const ChapterMap& chapters) const {
  const Map& map = *map_;
  const auto& locals = *locals_;
  const MapEntry& pair = map.entries[pairIndex];
  const int r = options_.haveList ? remoteIndex(pair.remoteId) : -1;
  const RemoteRec* remote = r >= 0 ? &(*remotes_)[static_cast<size_t>(r)] : nullptr;
  for (size_t k = 0; k < map.entries.size(); ++k) {
    const MapEntry& alias = map.entries[k];
    if (k == pairIndex || !alive(alias) || alias.state != PairState::Alias || alias.localFp == 0) continue;
    const int l = localIndex(alias.localFp);
    if (l < 0) continue;
    const LocalRec& local = locals[static_cast<size_t>(l)];
    if (local.kind == LocalKind::OurImport && local.importId == pair.remoteId) return static_cast<int>(k);
    const bool anchored = alias.bfEnd > alias.bfStart;
    if (anchored && alias.chapter == pair.chapter && alias.bfStart == pair.bfStart && alias.bfEnd == pair.bfEnd) {
      return static_cast<int>(k);
    }
    if (!anchored && remote && remote->quoteCps != 0 && remote->has(kRemoteHasChapter) &&
        chapters.spineForChapter(remote->chapter) == static_cast<int>(local.spine) &&
        ((remote->quoteHash == local.quoteHash && remote->quoteCps == local.quoteCps) ||
         (local.altCps != 0 && remote->quoteHash == local.altHash && remote->quoteCps == local.altCps))) {
      return static_cast<int>(k);
    }
  }
  return -1;
}

// F1: the pair's clipping is gone but a copy of it is still here: the copy holds the pair from now on (its
// note and colour stay with the pair), so BookFusion keeps the highlight and nothing is restored.
void Reconciler::takeOver(const size_t pairIndex, const size_t aliasIndex) {
  Map& map = *map_;
  const uint64_t fp = map.entries[aliasIndex].localFp;
  map.kill(aliasIndex);
  const int l = localIndex(fp);
  MapEntry& e = map.entries[pairIndex];
  e.localFp = fp;
  e.missCount = 0;
  e.set(kFlagLocalDeleted, false);
  e.set(kFlagRemovalDeferred, false);
  e.set(kFlagImported, l >= 0 && (*locals_)[static_cast<size_t>(l)].kind == LocalKind::OurImport);
  if (l >= 0) localEntry_[static_cast<size_t>(l)] = static_cast<int>(pairIndex);
  ++stats.takenOver;
  LOG_INF("BFH", "Reconcile: pair %u -> remaining local copy", static_cast<unsigned>(e.remoteId));
}

void Reconciler::decide(const ChapterMap& chapters, TextSource& texts) {
  Map& map = *map_;
  auto& locals = *locals_;
  auto& remotes = *remotes_;
  if (options_.haveList && !editionVerdict()) {
    LOG_INF("BFH", "Reconcile: different copy (verified=%u relocated=%u failed=%u), nothing written", stats.verified,
            stats.relocated, stats.failed);
    return;  // the deletion records were not looked at: evidenceApplied() stays false
  }
  evidenceApplied_ = true;
  adopt(texts);

  const bool complete = options_.haveList && options_.listComplete;
  size_t removedCount = 0;
  std::vector<size_t> absent;  // paired, clipping here, not in this complete list
  std::vector<size_t> candidates;
  uint16_t eligible = 0;
  uint16_t missing = 0;
  const size_t entryCount = map.entries.size();
  for (size_t i = 0; i < entryCount; ++i) {
    MapEntry& e = map.entries[i];
    if (!alive(e)) continue;
    int l = localIndex(e.localFp);
    const int r = options_.haveList ? remoteIndex(e.remoteId) : -1;
    bool evidence = e.localFp != 0 && l < 0 && evidenceFor(e.localFp);
    switch (e.state) {
      case PairState::Paired: {
        if (l < 0 && e.localFp != 0) {
          // F1: one of two local copies was removed: the other one keeps the highlight on BookFusion.
          const int k = aliasCopyOf(i, chapters);
          if (k >= 0) {
            takeOver(i, static_cast<size_t>(k));
            l = localIndex(e.localFp);
            evidence = false;
          }
        }
        if (!options_.haveList) {
          if (l < 0 && evidence) e.set(kFlagLocalDeleted, true);
          break;
        }
        if (l >= 0 && r >= 0) {
          if (complete && !e.has(kFlagFresh)) ++eligible;
          e.missCount = 0;
          e.set(kFlagFresh, false);
          e.set(kFlagRemovalDeferred, false);
          e.set(kFlagLocalDeleted, false);
          e.set(kFlagAwaitList, false);  // R2: seen in a list: merged or pulled below, then sent again
          pairEntry(e, remotes[static_cast<size_t>(r)], texts);
        } else if (l < 0 && r >= 0) {
          const RemoteRec& remote = remotes[static_cast<size_t>(r)];
          e.missCount = 0;
          if ((evidence || e.has(kFlagLocalDeleted)) && !remoteEdited(e, remote)) {
            e.set(kFlagLocalDeleted, true);  // the push DELETEs it
          } else if (!remoteDone_[static_cast<size_t>(r)] && places_[static_cast<size_t>(r)].placed) {
            // No removal evidence, or edited on BookFusion after the removal: restore it.
            e.set(kFlagLocalDeleted, false);
            importRemote(static_cast<uint32_t>(r), static_cast<int>(i), true, texts);
          }
        } else if (l >= 0 && r < 0) {
          if (!complete) break;
          if (e.has(kFlagFresh)) {
            e.set(kFlagFresh, false);  // the first list after a create may lag behind
            break;
          }
          // S5: another BookFusion copy of this highlight (an alias) is still there: pair with it.
          if (repoint(i, locals[static_cast<size_t>(l)], texts)) {
            ++eligible;
            break;
          }
          ++eligible;
          ++missing;
          absent.push_back(i);
        } else if (complete || evidence) {
          // Neither the clipping nor, in this list, the highlight. The record makes it a deletion that
          // waits for its DELETE; one list without the id (an empty or stale reply) does not settle it,
          // or the next good list would bring the highlight back. Two complete lists without it do, as
          // for a remote removal. The mark also outlives the record, which this reconcile consumes.
          if (evidence) e.set(kFlagLocalDeleted, true);
          if (complete) {
            if (e.has(kFlagFresh)) {
              e.set(kFlagFresh, false);  // the first list after a create may lag behind
            } else {
              if (e.missCount < UINT8_MAX) ++e.missCount;
              if (e.missCount >= 2) map.kill(i);
            }
          }
        }
        break;
      }
      case PairState::Creating:
        if (l < 0) {
          if (!e.maybeSent()) {
            map.kill(i);
          } else if (evidence) {
            e.set(kFlagLocalDeleted, true);  // M2: the POST may have landed: adopt it, then DELETE it
          }
          // No deletion record: the entry waits as it is. The push adopts the POST if it landed (or sends
          // it), and the next list restores the clipping; nothing is deleted on a guess.
        }
        break;
      case PairState::LocalOnly:
        if (l < 0) map.kill(i);
        break;
      case PairState::RemoteUnplaced:
      case PairState::RemoteSkippedFull:
      case PairState::RemoteDeleted:
        if (complete && r < 0) map.kill(i);
        break;
      case PairState::Alias:
        if ((e.localFp != 0 && l < 0) || (e.localFp == 0 && complete && r < 0)) map.kill(i);
        break;
    }
  }

  if (complete) {
    stats.mapped = eligible;
    stats.missing = missing;
    const size_t listCount = remotes.size();
    const bool suspicious = (listCount == 0 && eligible >= 1) || (eligible >= 3 && missing == eligible) ||
                            (missing >= 5 && 2u * missing > eligible);
    MapHeader& h = map.header;
    // B-M6: the user's answer to the question below: a manual sync after the question was put, with the list
    // still saying the same.
    bool confirmed = false;
    if (suspicious) {
      // R3/S6: a suspicious list removes nothing and does not count towards a removal, manual sync or not.
      // But a list that keeps saying the same may simply be true (the book's only highlight, or all of
      // them, deleted in a BookFusion app), and then these highlights would stay here for good and a note
      // typed on one would never be sent. So the lists are counted while they agree (the same number
      // missing); the kSuspiciousAskLists-th one puts the question once ("deleted there, sync now to
      // remove: N", as Ask first does), and a manual sync after that, with the list unchanged, applies the
      // deletions like any other (recovery line first; a note edited here wins and is created again).
      const bool same = h.suspiciousStreak > 0 && h.suspiciousMissing == missing;
      h.suspiciousStreak = same ? static_cast<uint8_t>(h.suspiciousStreak < UINT8_MAX ? h.suspiciousStreak + 1 : UINT8_MAX)
                                : uint8_t{1};
      h.suspiciousMissing = missing;
      confirmed = options_.manual && h.suspiciousStreak > kSuspiciousAskLists;
      if (confirmed) {
        candidates = absent;
        h.suspiciousStreak = 0;
        h.suspiciousMissing = 0;
        LOG_INF("BFH", "Reconcile: the same list again and a manual sync (mapped=%u missing=%u): removals applied",
                eligible, missing);
      } else {
        stats.suspicious = true;
        if (h.suspiciousStreak == kSuspiciousAskLists) {
          for (const size_t i : absent) map.entries[i].set(kFlagRemovalDeferred, true);
          stats.deferred = static_cast<uint16_t>(stats.deferred + absent.size());
        }
        LOG_INF("BFH", "Reconcile: suspicious list %u (mapped=%u missing=%u), nothing removed", h.suspiciousStreak,
                eligible, missing);
      }
    } else {
      h.suspiciousStreak = 0;
      h.suspiciousMissing = 0;
      for (const size_t i : absent) {
        MapEntry& e = map.entries[i];
        if (e.missCount < UINT8_MAX) ++e.missCount;
        if (e.missCount >= 2) candidates.push_back(i);
      }
    }
    if (!suspicious || confirmed) {
      for (const size_t i : candidates) {
        MapEntry& e = map.entries[i];
        const int l = localIndex(e.localFp);
        if (l < 0) continue;
        if (e.baseNote != kUnknown && map.localNoteHash(e) != e.baseNote) {
          // Edited here, deleted there: the edit wins. Re-created with the note (anchors at the next refresh).
          e.state = PairState::Creating;
          e.remoteId = 0;
          e.missCount = 0;
          e.baseNote = kUnknown;
          e.baseColour = kUnknown;
          e.set(kFlagAttempted, false);
          e.set(kFlagSending, false);
          e.set(kFlagAwaitList, false);
          e.set(kFlagNoteSent, false);
          e.set(kFlagNoteRejected, false);
          e.set(kFlagNoteConflict, false);  // the note it clashed with went with the highlight
          continue;
        }
        if (options_.askFirst && !options_.manual) {
          e.set(kFlagRemovalDeferred, true);
          ++stats.deferred;
          continue;
        }
        RemovalAction a;
        a.ordinal = locals[static_cast<size_t>(l)].ordinal;
        a.fp = e.localFp;
        a.remoteId = e.remoteId;
        a.note = map.noteOf(e);
        a.colour = e.localColour;
        removals.push_back(std::move(a));
        map.kill(i);
        ++removedCount;
        ++stats.removed;
      }
    }
  }

  // New creates (or local-only records).
  for (size_t l = 0; l < locals.size(); ++l) {
    if (!localNeedsAnchor_[l] || localDone_[l]) continue;
    const LocalRec& local = locals[l];
    const Anchor& a = anchors_[l];
    // R1: the text first. When the store changed under a sliced reconcile (a clipping removed in the list),
    // the record is not the one snapshotted: nothing is written for it now; the next reconcile anchors it.
    std::string text;
    if (a.ok && (!texts.localText(local, text) || text.empty())) continue;
    // F5: added_at is the clipping's own time; a clipping without one (no clock when it was made) takes
    // this sync's time, and waits when there is none either (BookFusion keeps added_at as sent, and S2
    // needs it to recognise its own POST).
    const uint32_t addedAt = local.timestamp != 0 ? local.timestamp : options_.now;
    if (a.ok && addedAt == 0) continue;
    int index = localEntry_[l];
    if (index < 0) {
      if (!a.ok && a.reason == Reason::None) continue;
      map.entries.push_back(MapEntry{});
      index = static_cast<int>(map.entries.size() - 1);
    }
    MapEntry& e = map.entries[static_cast<size_t>(index)];
    e.localFp = local.fp;
    e.placerVersion = kPlacerVersion;
    if (a.ok) {
      if (a.stripped) {
        // OFF-3: BookFusion's quote is the chapter text, without CrossInk's list markers and cell labels.
        std::string stripped;
        if (stripLayoutMarkers(text, stripped) && !stripped.empty()) text = std::move(stripped);
      }
      e.state = PairState::Creating;
      e.reason = Reason::None;
      e.remoteId = 0;
      e.chapter = a.chapter;
      e.bfStart = a.u16Start;
      e.bfEnd = a.u16End;
      e.addedAt = addedAt;
      e.baseNote = kUnknown;  // R4: set to the note of the first POST that goes out
      e.set(kFlagAttempted, false);
      e.set(kFlagSending, false);
      e.set(kFlagAwaitList, false);
      e.set(kFlagNoteSent, false);
      e.set(kFlagQuoteUnique, a.unique);
      EntryText& t = map.textOf(e);
      t.quote = std::move(text);
      t.prefix = a.prefix;
      t.suffix = a.suffix;
      texts.chapterTitle(local.spine, t.title);
      if (t.title.size() > kMaxTitleBytes) t.title.resize(utf8Prefix(t.title.data(), t.title.size(), kMaxTitleBytes));
      ++stats.queued;
    } else if (a.tried) {
      if (e.state == PairState::Creating && map.noteOf(e).empty()) e.state = PairState::LocalOnly;
      if (e.state != PairState::Creating) {
        e.state = PairState::LocalOnly;
        e.reason = a.reason;
      }
      ++stats.localUnplaced;
    }
  }

  // Imports, and remote highlights this book cannot place.
  if (options_.haveList) {
    size_t room = options_.maxClippings > options_.storeCount ? options_.maxClippings - options_.storeCount : 0;
    room += removedCount;
    for (size_t r = 0; r < remotes.size(); ++r) {
      const Place& p = places_[r];
      if (!p.tried || remoteDone_[r]) continue;
      int index = remoteEntry_[r];
      if (index >= 0 && map.entries[static_cast<size_t>(index)].state == PairState::Paired) continue;  // restore
      const RemoteRec& remote = remotes[r];
      if (p.placed) {
        // M1: the highlight is already here under another id (a duplicate on BookFusion): never imported.
        bool duplicate = false;
        for (size_t l = 0; l < locals.size() && !duplicate; ++l) {
          const LocalRec& local = locals[l];
          duplicate = local.spine == p.spine && local.hasRange() && local.srcStart == p.range.fwStart &&
                      local.srcEnd == p.range.fwEnd && localEntry_[l] >= 0;
        }
        if (duplicate) {
          if (index < 0) {
            map.entries.push_back(MapEntry{});
            index = static_cast<int>(map.entries.size() - 1);
          }
          MapEntry& e = map.entries[static_cast<size_t>(index)];
          e.state = PairState::Alias;
          e.remoteId = remote.id;
          e.localFp = 0;
          remoteDone_[r] = 1;
          ++stats.aliased;
          continue;
        }
        if (imports.size() < room) {
          importRemote(static_cast<uint32_t>(r), index, false, texts);
          continue;
        }
        if (index < 0) {
          map.entries.push_back(MapEntry{});
          index = static_cast<int>(map.entries.size() - 1);
        }
        MapEntry& e = map.entries[static_cast<size_t>(index)];
        if (e.state != PairState::RemoteSkippedFull) ++stats.skippedFull;  // CONC-3: told once
        e.state = PairState::RemoteSkippedFull;
        e.remoteId = remote.id;
        e.localFp = 0;
        e.remoteUpdatedAt = remote.updatedAt;
        continue;
      }
      if (index < 0) {
        map.entries.push_back(MapEntry{});
        index = static_cast<int>(map.entries.size() - 1);
      }
      MapEntry& e = map.entries[static_cast<size_t>(index)];
      e.state = PairState::RemoteUnplaced;
      e.remoteId = remote.id;
      e.localFp = 0;
      e.reason = p.reason == Reason::None ? Reason::NotFound : p.reason;
      e.remoteUpdatedAt = remote.updatedAt;
      e.placerVersion = kPlacerVersion;
      e.chapter = remote.chapter;
      ++stats.unplaced;
    }
    if (complete) ++map.header.listGen;
  }
}

}  // namespace hl
}  // namespace bookfusion
