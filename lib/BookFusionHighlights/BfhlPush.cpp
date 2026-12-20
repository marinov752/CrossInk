#include "BfhlPush.h"

#include <ArduinoJson.h>

#include <algorithm>

#include "BfhlText.h"

namespace bookfusion {
namespace hl {
namespace {

// Tests only (setPushJsonAllocatorForTest()): the allocator of the request bodies.
ArduinoJson::Allocator* bodyAllocator = nullptr;

ArduinoJson::Allocator* jsonAllocator() {
  return bodyAllocator ? bodyAllocator : ArduinoJson::detail::DefaultAllocator::instance();
}

enum class Body : uint8_t {
  Ok,
  TooLarge,  // over kMaxBodyBytes: this text never fits
  NoMemory,  // the document or the buffer could not be allocated: nothing wrong with the text, tried again later
};

// Serializes `doc` as the body of `op`. B-L8: a document that ran out of memory holds only part of its fields
// and still serializes as valid JSON (a create without its quote, a PATCH without its note), so it is checked
// first, and the bytes written must be the bytes measured.
Body appendBody(JsonDocument& doc, BookPush& out, Op& op) {
  if (doc.overflowed()) return Body::NoMemory;
  const size_t before = out.bodies.size();
  const size_t length = measureJson(doc);
  if (length == 0) return Body::NoMemory;
  if (length > kMaxBodyBytes) return Body::TooLarge;
  out.bodies.resize(before + length + 1);
  const size_t written = serializeJson(doc, &out.bodies[before], length + 1);
  out.bodies.resize(before + length);
  if (written != length) {
    out.bodies.resize(before);
    return Body::NoMemory;
  }
  op.bodyOffset = static_cast<uint32_t>(before);
  op.bodyLength = static_cast<uint32_t>(length);
  return Body::Ok;
}

void setColour(JsonDocument& doc, const uint32_t colour) {
  char hex[8];
  if (formatColour(colour, hex)) {
    doc["color"] = hex;
  } else {
    doc["color"] = "";
  }
}

struct ScanContext {
  BookPush* push;
};

void onRemote(void* context, const RemoteRec& remote) {
  BookPush& push = *static_cast<ScanContext*>(context)->push;
  const auto it = std::lower_bound(push.claimed.begin(), push.claimed.end(), remote.id);
  if (it != push.claimed.end() && *it == remote.id) {
    push.present[static_cast<size_t>(it - push.claimed.begin())] = 1;
    for (Op& op : push.ops) {
      if ((op.kind == OpKind::Patch || op.kind == OpKind::Delete) && op.remoteId == remote.id) {
        op.present = true;
        op.remoteNote = remote.noteHash;
        op.remoteColour = remote.colour;
      }
    }
    return;
  }
  if (remote.has(kRemotePdf) || !remote.has(kRemoteHasChapter)) return;
  for (Op& op : push.ops) {
    if ((op.kind != OpKind::Create && op.kind != OpKind::AdoptDelete) || op.strong || remote.chapter != op.chapter) {
      continue;
    }
    // S2: a removed create deletes only its own POST: BookFusion keeps added_at as sent (to the second) and
    // nobody edited the note since. A highlight made elsewhere on the same passage is never ours to delete.
    if (op.kind == OpKind::AdoptDelete &&
        (op.addedAt == 0 || remote.addedAt != op.addedAt || remote.noteHash != op.expectNote)) {
      continue;
    }
    if (remote.has(kRemoteHasOffsets) && remote.start == op.start && remote.end == op.end) {
      op.strong = true;
      op.remoteId = remote.id;
      op.remoteNote = remote.noteHash;
      op.remoteColour = remote.colour;
      return;
    }
    if (!op.quoteUnique || remote.quoteHash != op.quoteHash || remote.quoteCps != op.quoteCps) continue;
    const uint32_t d = remote.has(kRemoteHasOffsets)
                           ? (remote.start > op.start ? remote.start - op.start : op.start - remote.start)
                           : UINT32_MAX - 1;
    if (d < op.weakDistance) {
      op.weakDistance = d;
      op.remoteId = remote.id;
      op.remoteNote = remote.noteHash;
      op.remoteColour = remote.colour;
    }
  }
}

}  // namespace

const char* opKindName(const OpKind kind) {
  switch (kind) {
    case OpKind::Create:
      return "create";
    case OpKind::AdoptDelete:
      return "adopt_delete";
    case OpKind::Patch:
      return "patch";
    case OpKind::Delete:
      return "delete";
  }
  return "?";
}

const char* opResultName(const OpResult result) {
  switch (result) {
    case OpResult::Pending:
      return "pending";
    case OpResult::Created:
      return "created";
    case OpResult::Adopted:
      return "adopted";
    case OpResult::LostReply:
      return "lost_reply";
    case OpResult::Rejected:
      return "rejected";
    case OpResult::Done:
      return "done";
    case OpResult::Gone:
      return "gone";
    case OpResult::SkippedConflict:
      return "skipped_conflict";
    case OpResult::SkippedEdited:
      return "skipped_edited";
    case OpResult::Dropped:
      return "dropped";
    case OpResult::Failed:
      return "failed";
  }
  return "?";
}

size_t buildPush(Map& map, const uint64_t bookId, BookPush& out, const size_t maxOps) {
  out = BookPush{};
  out.bookId = bookId;
  if (map.header.flags & kMapFlagEditionRefused) return 0;
  const bool checked = (map.header.flags & kMapFlagEditionChecked) != 0;
  // Claimed: ids a create must not adopt. Remote-only entries this device could not import (unplaced,
  // store full) are not: a local clipping of the same passage pairs with them instead of a duplicate (S8).
  for (const MapEntry& e : map.entries) {
    if (e.remoteId != 0 &&
        (e.state == PairState::Paired || e.state == PairState::RemoteDeleted || e.state == PairState::Alias)) {
      out.claimed.push_back(e.remoteId);
    }
  }
  std::sort(out.claimed.begin(), out.claimed.end());
  out.claimed.erase(std::unique(out.claimed.begin(), out.claimed.end()), out.claimed.end());
  out.present.assign(out.claimed.size(), 0);

  for (MapEntry& e : map.entries) {
    if (out.ops.size() >= maxOps) break;
    Op op;
    op.localFp = e.localFp;
    op.chapter = e.chapter;
    op.start = e.bfStart;
    op.end = e.bfEnd;
    if (e.state == PairState::Creating) {
      const EntryText* t = map.textPtr(e);
      if (e.has(kFlagLocalDeleted)) {
        if (!e.maybeSent() || !t || t->quote.empty()) continue;
        op.kind = OpKind::AdoptDelete;
        const Digest d = digestText(t->quote);
        op.quoteHash = d.hash;
        op.quoteCps = d.cps16();
        op.quoteUnique = e.has(kFlagQuoteUnique);
        op.addedAt = e.addedAt;
        // R4: the note of the POST that may have landed (a note edited since does not make it someone else's).
        op.expectNote = e.baseNote != kUnknown ? e.baseNote : noteHash(t->note);
        out.ops.push_back(op);
        continue;
      }
      if (!checked || !t || t->quote.empty()) continue;
      op.kind = OpKind::Create;
      op.addedAt = e.addedAt;
      const Digest d = digestText(t->quote);
      op.quoteHash = d.hash;
      op.quoteCps = d.cps16();
      op.quoteUnique = e.has(kFlagQuoteUnique);
      JsonDocument doc(jsonAllocator());
      doc["book_id"] = bookId;
      doc["quote_text"] = t->quote;
      doc["chapter_index"] = e.chapter;
      doc["start_offset"] = e.bfStart;
      doc["end_offset"] = e.bfEnd;
      doc["quote_prefix"] = t->prefix;
      doc["quote_suffix"] = t->suffix;
      char added[21];
      formatIsoUtc(e.addedAt, added);
      doc["added_at"] = added;
      if (!t->title.empty()) doc["chapter_title"] = t->title;
      op.sentNote = 0;
      if (!t->note.empty()) {
        doc["note"] = t->note;
        op.sentNote = noteHash(t->note);
      }
      if (e.has(kFlagColourSet) && e.localColour <= 0xFFFFFF) {
        setColour(doc, e.localColour);
        op.sentColour = e.localColour;
      }
      const Body body = appendBody(doc, out, op);
      if (body == Body::TooLarge) {
        e.state = PairState::LocalOnly;
        e.reason = Reason::Oversize;
        continue;
      }
      if (body != Body::Ok) continue;  // no memory now: the create stays as it is for the next delivery
      // R4: the note of the first POST that may land (a later one replaces it in applyPush once it went out).
      if (!e.maybeSent()) e.baseNote = op.sentNote;
      e.set(kFlagSending, true);
      out.ops.push_back(op);
      continue;
    }
    if (e.state != PairState::Paired || e.remoteId == 0) continue;
    op.remoteId = e.remoteId;
    op.expectNote = e.baseNote;
    op.expectColour = e.baseColour;
    if (e.has(kFlagLocalDeleted)) {
      op.kind = OpKind::Delete;
      out.ops.push_back(op);
      continue;
    }
    const bool noteDirty = e.baseNote != kUnknown && !e.has(kFlagNoteConflict) && !e.has(kFlagNoteReadOnly) &&
                           !e.has(kFlagNoteRejected) && map.localNoteHash(e) != e.baseNote;
    const bool colourDirty = e.has(kFlagColourSet) && e.baseColour != kUnknown && e.localColour != e.baseColour &&
                             (e.localColour <= 0xFFFFFF || e.localColour == kColourNone);
    if (!noteDirty && !colourDirty) continue;
    // R2: BookFusion side-stepped this PATCH; the reconcile of the next list decides (merge or pull).
    if (e.has(kFlagAwaitList)) continue;
    op.kind = OpKind::Patch;
    JsonDocument doc(jsonAllocator());
    if (noteDirty) {
      doc["note"] = map.noteOf(e);
      op.sentNote = map.localNoteHash(e);
    }
    if (colourDirty) {
      setColour(doc, e.localColour);
      op.sentColour = e.localColour;
    }
    if (appendBody(doc, out, op) != Body::Ok) continue;
    out.ops.push_back(op);
  }
  return out.ops.size();
}

uint32_t retryAfterSeconds(const char* header, const size_t length) {
  const long seconds = parseTotalCount(header, length);  // one plain number, or -1
  if (seconds < 0) return kBusyDefaultSeconds;
  if (static_cast<unsigned long>(seconds) < kBusyMinSeconds) return kBusyMinSeconds;
  if (static_cast<unsigned long>(seconds) > kBusyMaxSeconds) return kBusyMaxSeconds;
  return static_cast<uint32_t>(seconds);
}

void setPushJsonAllocatorForTest(void* allocator) { bodyAllocator = static_cast<ArduinoJson::Allocator*>(allocator); }

void scanList(ListParser& parser, ByteSource& source, BookPush& push, const bool httpOk, const long totalCount,
              const ListParser::StopFn stop, void* stopContext) {
  push.scanned = true;
  push.totalCount = totalCount;
  if (!httpOk) {
    push.listComplete = false;
    return;
  }
  ScanContext ctx{&push};
  push.list = parser.parse(source, push.bookId, &onRemote, &ctx, kMaxRemote, stop, stopContext);
  push.listComplete = listComplete(push.list, totalCount);
  // One remote id goes to one create at most (strong matches first).
  for (size_t i = 0; i < push.ops.size(); ++i) {
    Op& a = push.ops[i];
    if (a.remoteId == 0 || (a.kind != OpKind::Create && a.kind != OpKind::AdoptDelete)) continue;
    for (size_t j = i + 1; j < push.ops.size(); ++j) {
      Op& b = push.ops[j];
      if (b.remoteId != a.remoteId || (b.kind != OpKind::Create && b.kind != OpKind::AdoptDelete)) continue;
      Op& loser = (b.strong && !a.strong) ? a : b;
      loser.remoteId = 0;
      loser.strong = false;
      if (&loser == &a) break;
    }
  }
}

Send decideOp(Op& op, const bool listComplete) {
  switch (op.kind) {
    case OpKind::Create:
      if (!listComplete) return Send::None;
      if (op.remoteId != 0) {
        op.result = OpResult::Adopted;
        return Send::None;
      }
      return Send::Post;
    case OpKind::AdoptDelete:
      if (!listComplete) return Send::None;
      if (op.remoteId != 0) return Send::Delete;
      op.result = OpResult::Dropped;
      return Send::None;
    case OpKind::Patch: {
      if (!op.present) {
        if (listComplete) op.result = OpResult::Gone;
        return Send::None;
      }
      const bool noteMoved = op.sentNote != kUnknown && op.remoteNote != op.expectNote;
      const bool colourMoved = op.sentColour != kUnknown && op.remoteColour != op.expectColour;
      if (noteMoved || colourMoved) {
        op.result = OpResult::SkippedConflict;
        return Send::None;
      }
      return Send::Patch;
    }
    case OpKind::Delete:
      if (!listComplete) return Send::None;
      if (!op.present) {
        op.result = OpResult::Gone;
        return Send::None;
      }
      if ((op.expectNote != kUnknown && op.remoteNote != op.expectNote) ||
          (op.expectColour != kUnknown && op.remoteColour != op.expectColour)) {
        op.result = OpResult::SkippedEdited;
        return Send::None;
      }
      return Send::Delete;
  }
  return Send::None;
}

bool applyPush(Map& map, const BookPush& push, const bool presence) {
  bool changed = false;
  for (const Op& op : push.ops) {
    const bool local = op.kind == OpKind::Create || op.kind == OpKind::AdoptDelete;
    const int index = local ? map.findLocal(op.localFp) : map.findRemote(op.remoteId);
    if (index < 0) continue;
    MapEntry& e = map.entries[static_cast<size_t>(index)];
    if (local && e.state != PairState::Creating) continue;
    const bool attempted = e.has(kFlagAttempted);  // an earlier POST may have landed
    if (op.kind == OpKind::Create && e.has(kFlagSending)) {
      // S2: Attempted only when the POST went out (a failed request may still have landed).
      e.set(kFlagSending, false);
      if (op.result == OpResult::LostReply || op.result == OpResult::Failed) {
        e.set(kFlagAttempted, true);
        e.baseNote = op.sentNote;  // R4: the note of the latest POST that may have landed
      }
      changed = true;
    }
    switch (op.result) {
      case OpResult::Created:
      case OpResult::Adopted: {
        e.state = PairState::Paired;
        e.reason = Reason::None;
        e.remoteId = op.remoteId;
        e.missCount = 0;
        e.set(kFlagAttempted, false);
        e.set(kFlagSending, false);
        e.set(kFlagQuoteUnique, false);
        e.set(kFlagFresh, true);
        map.dropPayload(e);
        e.set(kFlagAwaitList, false);
        e.set(kFlagNoteRejected, false);
        if (op.result == OpResult::Created) {
          e.baseNote = op.sentNote == kUnknown ? 0 : op.sentNote;
          e.baseColour = op.sentColour;  // kUnknown when none was sent: learned from the next list
          e.set(kFlagNoteSent, e.baseNote != 0);
        } else {
          // C2/S1: an adopted pair learns its base from BookFusion only when both sides agree; otherwise it
          // stays unknown and the next reconcile pulls (local empty) or merges (both set) the notes. R4: our
          // own earlier POST (BookFusion holds the note it carried) has that note as its base, so a note
          // edited here since is PATCHed, not merged with itself.
          const uint32_t mine = map.localNoteHash(e);
          const bool ownPost = attempted && e.baseNote != kUnknown && e.baseNote == op.remoteNote;
          e.baseNote = ownPost ? op.remoteNote : (mine == op.remoteNote ? mine : kUnknown);
          e.set(kFlagNoteSent, ownPost && op.remoteNote != 0);
          e.baseColour = (!e.has(kFlagColourSet) || e.localColour == op.remoteColour) ? op.remoteColour : kUnknown;
          // The adopted id may have had a remote-only entry (not imported here): this pair replaces it.
          for (size_t k = 0; k < map.entries.size(); ++k) {
            const MapEntry& other = map.entries[k];
            if (k != static_cast<size_t>(index) && other.remoteId == op.remoteId && other.localFp == 0 &&
                (other.state == PairState::RemoteUnplaced || other.state == PairState::RemoteSkippedFull)) {
              map.kill(k);
            }
          }
        }
        changed = true;
        break;
      }
      case OpResult::LostReply:
        break;
      case OpResult::Rejected:
        if (op.kind == OpKind::Create) {
          e.state = PairState::LocalOnly;
          e.reason = Reason::Rejected;
          map.dropPayload(e);
        } else if (op.kind == OpKind::Patch) {
          // The note BookFusion refused stays on the device and the base stays what both sides last agreed
          // on: with the local note as the base, the next list would read the unchanged note on BookFusion
          // as an edit there and pull it back over this one. The mark keeps the same text from being sent
          // again (a note edited meanwhile is a new text and goes out).
          if (op.sentNote != kUnknown && map.localNoteHash(e) == op.sentNote) e.set(kFlagNoteRejected, true);
          if (op.sentColour != kUnknown) e.baseColour = e.localColour;
        } else {
          e.set(kFlagLocalDeleted, false);
        }
        changed = true;
        break;
      case OpResult::Done:
        if (op.kind == OpKind::Patch) {
          if (op.sentNote != kUnknown) {
            e.baseNote = op.sentNote;
            e.set(kFlagNoteSent, op.sentNote != 0);
          }
          if (op.sentColour != kUnknown) e.baseColour = op.sentColour;
        } else {
          e.state = PairState::RemoteDeleted;
          e.remoteId = op.remoteId;
          e.localFp = 0;
          e.set(kFlagLocalDeleted, false);
          map.setNote(e, std::string());
          map.dropPayload(e);
        }
        changed = true;
        break;
      case OpResult::Gone:
        if (op.kind == OpKind::Delete && !op.present) {
          // Absent from the list of this job (not a 404 to the DELETE itself): one such list, maybe an
          // empty or stale reply, does not cancel the deletion, or the next good list would bring the
          // highlight back. The second complete list without the id settles it. When the reader reads
          // the list of this job next (`presence` false), that reconcile counts it instead.
          if (presence) {
            if (e.missCount < UINT8_MAX) ++e.missCount;
            if (e.missCount >= 2) map.kill(static_cast<size_t>(index));
            changed = true;
          }
        } else if (op.kind == OpKind::Delete || op.kind == OpKind::AdoptDelete) {
          map.kill(static_cast<size_t>(index));  // 404 to the DELETE: gone for certain
          changed = true;
        } else if (op.kind == OpKind::Patch) {
          // R2: deleted on BookFusion: the deletion rules of the reconcile (or the edit-wins re-create)
          // settle it; until then the PATCH is not built again for every delivery.
          e.set(kFlagAwaitList, true);
          changed = true;
        }
        break;
      case OpResult::Dropped:
        // Nothing to adopt in this list. The create may still have landed (a stale or empty reply): the
        // deletion waits for a second list before it is given up (the reconcile does not count these).
        if (e.missCount < UINT8_MAX) ++e.missCount;
        if (e.missCount >= 2) map.kill(static_cast<size_t>(index));
        changed = true;
        break;
      case OpResult::SkippedEdited:
        e.set(kFlagLocalDeleted, false);
        changed = true;
        break;
      case OpResult::SkippedConflict:
        // R2: the note or colour moved on BookFusion too: the next reconcile with a list merges or pulls.
        e.set(kFlagAwaitList, true);
        changed = true;
        break;
      case OpResult::Failed:
      case OpResult::Pending:
        break;
    }
  }

  // Presence from a complete, plausible list (the same deletion safety as the reconcile).
  if (presence && push.scanned && push.listComplete) {
    uint16_t eligible = 0;
    uint16_t missing = 0;
    for (const MapEntry& e : map.entries) {
      if (e.state != PairState::Paired || e.has(kFlagFresh) || e.localFp == 0) continue;
      const auto it = std::lower_bound(push.claimed.begin(), push.claimed.end(), e.remoteId);
      if (it == push.claimed.end() || *it != e.remoteId) continue;
      ++eligible;
      if (!push.present[static_cast<size_t>(it - push.claimed.begin())]) ++missing;
    }
    const bool suspicious = (push.list.kept == 0 && eligible >= 1) || (eligible >= 3 && missing == eligible) ||
                            (missing >= 5 && 2u * missing > eligible);
    if (!suspicious) {
      for (size_t i = 0; i < map.entries.size(); ++i) {
        MapEntry& e = map.entries[i];
        const auto it = std::lower_bound(push.claimed.begin(), push.claimed.end(), e.remoteId);
        if (e.remoteId == 0 || it == push.claimed.end() || *it != e.remoteId) continue;
        const bool isPresent = push.present[static_cast<size_t>(it - push.claimed.begin())] != 0;
        if (e.state == PairState::Paired && e.localFp != 0 && !e.has(kFlagLocalDeleted)) {
          if (isPresent) {
            e.missCount = 0;
            e.set(kFlagFresh, false);
          } else if (e.has(kFlagFresh)) {
            e.set(kFlagFresh, false);
          } else if (e.missCount < UINT8_MAX) {
            ++e.missCount;
          }
          changed = true;
        } else if (!isPresent && (e.state == PairState::RemoteDeleted || e.state == PairState::RemoteUnplaced ||
                                  e.state == PairState::RemoteSkippedFull)) {
          map.kill(i);
          changed = true;
        }
      }
    }
    ++map.header.listGen;
    changed = true;
  }
  if (changed) map.compact();
  return changed;
}

PushCounts countPush(const BookPush& push) {
  PushCounts c;
  for (const Op& op : push.ops) {
    switch (op.result) {
      case OpResult::Created:
        ++c.created;
        break;
      case OpResult::Adopted:
        ++c.adopted;
        break;
      case OpResult::Done:
        if (op.kind == OpKind::Patch) {
          ++c.patched;
        } else {
          ++c.deleted;
        }
        break;
      case OpResult::Gone:
        if (op.kind != OpKind::Patch) ++c.deleted;
        break;
      case OpResult::Dropped:
        ++c.deleted;
        break;
      case OpResult::SkippedConflict:
      case OpResult::SkippedEdited:
        ++c.skipped;
        break;
      case OpResult::Rejected:
        ++c.rejected;
        break;
      case OpResult::Failed:
        ++c.failed;
        break;
      case OpResult::Pending:
      case OpResult::LostReply:
        ++c.pending;
        break;
    }
  }
  return c;
}

DeliveryOutcome deliveryOutcome(const int searchStatus, const BookPush& push) {
  if (searchStatus <= 0 || searchStatus == 401) return DeliveryOutcome::NotCounted;
  const bool ok = searchStatus >= 200 && searchStatus < 300;
  const PushCounts c = countPush(push);
  const unsigned progress =
      static_cast<unsigned>(c.created) + c.adopted + c.patched + c.deleted + c.skipped + c.rejected;
  const bool stalled = ok && !push.listComplete && progress == 0 && c.pending > 0;
  return (!ok || c.failed != 0 || stalled) ? DeliveryOutcome::Failed : DeliveryOutcome::Succeeded;
}

}  // namespace hl
}  // namespace bookfusion
