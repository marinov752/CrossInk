// Reconcile and push, end to end against a fake BookFusion list (crafted text, no user data).

#include <ArduinoJson.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "BfhlPush.h"
#include "BfhlPushLog.h"
#include "BfhlReconcile.h"
#include "BfhlTestSupport.h"

using namespace bookfusion;
using namespace bookfusion::hl;

namespace {

constexpr uint64_t kBook = 11;
constexpr const char* kScope = "00112233445566aa";
// Chapter 0: BMP text, no whitespace between tags, so fw == u16 here.
const char* kCh0 = "<p>The quick brown fox jumps over the lazy dog.</p><p>One cat and another cat.</p>";
// Chapter 1: hidden script before the text (u16 = fw + 4).
const char* kCh1 = "<script>abcd</script><p>Second chapter text here.</p>";

struct RemoteH {
  uint32_t id;
  uint16_t chapter;
  uint32_t start, end;
  std::string quote, note, color;
  uint32_t updated = 1700000000;
  bool offsets = true;
  uint32_t added = 1704067200;  // 2024-01-01T00:00:00Z; a POST keeps the added_at it was sent
};

struct LocalC {
  std::string text;
  uint16_t spine;
  uint32_t srcStart, srcEnd;
  uint32_t ts;
  std::string key;
};

std::vector<std::string> wrapChapters(const std::vector<std::string>& bodies) {
  std::vector<std::string> out;
  for (const std::string& body : bodies) out.push_back(bfhltest::xhtml(body.c_str()));
  return out;
}

class World : public TextSource {
 public:
  World() : World({kCh0, kCh1}) {}
  explicit World(const std::vector<std::string>& bodies)
      : source(wrapChapters(bodies)), chapters(static_cast<int>(bodies.size())) {
    map.header.bookId = kBook;
    map.header.accountId = 5;
  }
  int deferAfterSteps = -1;  // > 0: Reconciler::deferRest() after that many steps (a spent time budget)
  uint32_t editionFp = 77;   // fingerprint of the book file (another value: the file was replaced)
  bool rejectPatches = false;  // BookFusion answers every PATCH with a 4xx (nothing changes there)
  // Called after each reconcile step: the user acting in the clipping list while a sliced reconcile runs.
  std::function<void(int step)> midway;

  // --- fake BookFusion ---------------------------------------------------------------------------------
  std::vector<RemoteH> server;
  uint32_t nextId = 1000;
  std::string listJson() const {
    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    for (const RemoteH& r : server) {
      JsonObject o = arr.add<JsonObject>();
      o["id"] = r.id;
      o["book_id"] = kBook;
      o["chapter_index"] = r.chapter;
      if (r.offsets) {
        o["start_offset"] = r.start;
        o["end_offset"] = r.end;
      }
      o["quote_text"] = r.quote;
      o["quote_prefix"] = "";
      o["quote_suffix"] = "";
      if (!r.note.empty()) o["note"] = r.note;
      if (!r.color.empty()) o["color"] = r.color;
      char ts[21];
      formatIsoUtc(r.updated, ts);
      o["updated_at"] = ts;
      formatIsoUtc(r.added, ts);
      o["added_at"] = ts;
    }
    std::string out;
    serializeJson(doc, out);
    return out;
  }
  RemoteH* find(uint32_t id) {
    for (RemoteH& r : server) {
      if (r.id == id) return &r;
    }
    return nullptr;
  }

  // --- device -------------------------------------------------------------------------------------------
  bfhltest::StringSource source;
  bfhltest::IdentityChapters chapters;
  std::vector<LocalC> local;
  Map map;
  std::vector<uint64_t> evidence;
  std::string list;
  ListParser parser;
  ReconcileStats last;
  std::vector<RecoveryNote> recoveries;

  void addLocal(const std::string& text, uint16_t spine, uint32_t start, uint32_t end, uint32_t ts = 1600000000) {
    local.push_back(LocalC{text, spine, start, end, ts, ""});
  }
  uint64_t fpOf(size_t i) const { return localFingerprint(local[i].ts, local[i].spine, local[i].text); }
  void removeLocal(size_t i, bool withEvidence) {
    if (withEvidence) evidence.push_back(fpOf(i));
    local.erase(local.begin() + static_cast<long>(i));
  }

  std::vector<LocalRec> localRecs() const {
    std::vector<LocalRec> out;
    for (size_t i = 0; i < local.size(); ++i) {
      const LocalC& c = local[i];
      LocalRec r;
      r.fp = localFingerprint(c.ts, c.spine, c.text);
      describeLocalText(r, c.text);  // the quote digest and, for list or table text, the stripped one
      r.srcStart = c.srcStart;
      r.srcEnd = c.srcEnd;
      r.timestamp = c.ts;
      r.ordinal = static_cast<uint16_t>(i);
      r.spine = c.spine;
      r.textLength = static_cast<uint16_t>(c.text.size());
      char scope[17];
      const uint32_t id = importIdFromKey(c.key.data(), c.key.size(), scope);
      if (id != 0) {
        r.kind = std::string(scope) == kScope ? LocalKind::OurImport : LocalKind::ForeignImport;
        r.importId = id;
      }
      out.push_back(r);
    }
    return out;
  }

  // TextSource
  bool remoteTexts(const RemoteRec& remote, RemoteTexts& out) override {
    MemorySource src(list.data(), list.size());
    return parser.readTexts(src, remote.fileOffset, out);
  }
  // As the firmware: the snapshot record's text, unless the store changed under a sliced reconcile.
  bool localText(const LocalRec& rec, std::string& out) override {
    if (rec.ordinal >= local.size()) return false;
    out = local[rec.ordinal].text;
    return fpOf(rec.ordinal) == rec.fp;
  }
  void chapterTitle(int, std::string& out) override { out = "Chapter"; }

  // Reconcile with (haveList) or without the current server list; applies imports and removals.
  void reconcile(bool haveList = true, bool manual = false, bool askFirst = false, size_t maxClippings = 224,
                 bool complete = true) {
    EXPECT_TRUE(parser.begin());
    list = listJson();
    std::vector<RemoteRec> remotes;
    ListStats stats;
    if (haveList) {
      MemorySource src(list.data(), list.size());
      stats = parser.parse(
          src, kBook, [](void* ctx, const RemoteRec& r) { static_cast<std::vector<RemoteRec>*>(ctx)->push_back(r); },
          &remotes);
    }
    std::vector<LocalRec> locals = localRecs();
    Reconciler::Options o;
    o.haveList = haveList;
    o.listComplete = complete && stats.complete();
    o.manual = manual;
    o.askFirst = askFirst;
    o.now = 1750000000;
    o.editionFp = editionFp;
    o.storeCount = local.size();
    o.maxClippings = maxClippings;
    memcpy(o.scope, kScope, 17);
    auto rec = std::make_unique<Reconciler>();
    const std::vector<uint64_t> snapshot = evidence;  // evidence written meanwhile is kept for the next sync
    if (rec->begin(map, locals, remotes, snapshot, o)) {
      int guard = 0;
      while (rec->step(source, chapters, *this) && ++guard < 100) {
        if (guard == deferAfterSteps) rec->deferRest();
        if (midway) midway(guard);
      }
    }
    last = rec->stats;
    recoveries = rec->recoveries;
    // Apply like the firmware (commit): removals found by fingerprint, then imports appended.
    for (const RemovalAction& r : rec->removals) {
      for (size_t i = 0; i < local.size(); ++i) {
        if (fpOf(i) == r.fp) {
          local.erase(local.begin() + static_cast<long>(i));
          break;
        }
      }
    }
    for (const ImportAction& a : rec->imports) {
      local.push_back(LocalC{a.text, a.spine, a.place.fwStart, a.place.fwEnd, a.timestamp,
                             importKey(kScope, remotes[a.remote].id)});
      EXPECT_EQ(fpOf(local.size() - 1), a.fp);
    }
    // As the firmware's commit(): only records a decision used are consumed.
    if (rec->evidenceApplied()) evidence.erase(evidence.begin(), evidence.begin() + static_cast<long>(snapshot.size()));
    map.compact();
  }

  // One push job against the fake server. `loseReplies`: POSTs land but their reply is lost. `presence`:
  // false when the reader reconciles the same list next (S4: it is counted there). `totalCount`: the
  // search's total-count header (kServerCount: BookFusion's own count, as it sends it; -1: no usable
  // header; any other number than the list's size: an incomplete list).
  static constexpr long kServerCount = -2;
  BookPush push(bool loseReplies = false, bool presence = true, long totalCount = kServerCount) {
    EXPECT_TRUE(parser.begin());
    BookPush p;
    buildPush(map, kBook, p);
    list = listJson();
    MemorySource src(list.data(), list.size());
    scanList(parser, src, p, true, totalCount == kServerCount ? static_cast<long>(server.size()) : totalCount);
    for (Op& op : p.ops) {
      const Send send = decideOp(op, p.listComplete);
      if (send == Send::None) continue;
      JsonDocument body;
      if (op.bodyLength) deserializeJson(body, p.bodies.data() + op.bodyOffset, op.bodyLength);
      ++p.sent;
      if (send == Send::Post) {
        RemoteH r;
        r.id = nextId++;
        r.chapter = body["chapter_index"].as<uint16_t>();
        r.start = body["start_offset"].as<uint32_t>();
        r.end = body["end_offset"].as<uint32_t>();
        r.quote = body["quote_text"].as<std::string>();
        r.note = body["note"] | "";
        r.color = body["color"] | "";
        const char* added = body["added_at"] | "";
        uint32_t addedAt = 0;
        if (parseIsoUtc(added, std::strlen(added), addedAt)) r.added = addedAt;
        server.push_back(r);
        if (loseReplies) {
          op.result = OpResult::LostReply;
        } else {
          op.result = OpResult::Created;
          op.remoteId = r.id;
        }
      } else if (send == Send::Patch && rejectPatches) {
        op.result = OpResult::Rejected;
      } else if (send == Send::Patch) {
        RemoteH* r = find(op.remoteId);
        if (!r) {
          op.result = OpResult::Gone;
          continue;
        }
        if (body["note"].is<const char*>()) r->note = body["note"].as<std::string>();
        if (body["color"].is<const char*>()) r->color = body["color"].as<std::string>();
        ++r->updated;
        op.result = OpResult::Done;
      } else if (send == Send::Delete) {
        const auto before = server.size();
        server.erase(
            std::remove_if(server.begin(), server.end(), [&](const RemoteH& r) { return r.id == op.remoteId; }),
            server.end());
        op.result = server.size() < before ? OpResult::Done : OpResult::Gone;
      }
    }
    applyPush(map, p, presence);
    return p;
  }

  int entryFor(size_t localIndex) const { return map.findLocal(fpOf(localIndex)); }
  size_t localIndexOf(const std::string& text) const {
    for (size_t i = 0; i < local.size(); ++i) {
      if (local[i].text == text) return i;
    }
    return SIZE_MAX;
  }
  const MapEntry& entry(size_t localIndex) const { return map.entries[static_cast<size_t>(entryFor(localIndex))]; }
  void setLocalNote(size_t localIndex, const std::string& note) {
    int e = entryFor(localIndex);
    ASSERT_GE(e, 0);
    map.setNote(map.entries[static_cast<size_t>(e)], note);
    ++map.header.generation;
  }
};

}  // namespace

TEST(BfhlSync, ImportsARemoteHighlightAndThenStaysQuiet) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "a note", "#ffff33"});
  w.reconcile();
  EXPECT_EQ(w.last.imported, 1u);
  EXPECT_EQ(w.last.verified, 1u);
  ASSERT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.local[0].text, "quick brown");
  EXPECT_EQ(w.local[0].srcStart, 4u);
  EXPECT_EQ(w.local[0].srcEnd, 15u);
  const MapEntry& e = w.entry(0);
  EXPECT_EQ(e.state, PairState::Paired);
  EXPECT_EQ(e.remoteId, 1u);
  EXPECT_EQ(w.map.noteOf(e), "a note");
  EXPECT_EQ(e.localColour, 0xFFFF33u);

  w.reconcile();
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.last.notesPulled, 0u);
  EXPECT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.push().ops.size(), 0u);
}

TEST(BfhlSync, ImportPlacesAcrossHiddenTextAndReadsTheChapterOnce) {
  World w;
  // Chapter 1: "Second chapter text here." starts at u16 4 (script "abcd" is counted by BookFusion).
  w.server.push_back(RemoteH{1, 1, 4, 10, "Second", "", ""});
  w.server.push_back(RemoteH{2, 1, 19, 23, "text", "", ""});
  w.reconcile();
  EXPECT_EQ(w.last.imported, 2u);
  EXPECT_EQ(w.last.passes, 1u);
  ASSERT_EQ(w.local.size(), 2u);
  EXPECT_EQ(w.local[0].srcStart, 0u);
  EXPECT_EQ(w.local[0].srcEnd, 6u);
  EXPECT_EQ(w.local[1].srcStart, 15u);
}

TEST(BfhlSync, CreatesWithContextAndAdoptsAfterALostReply) {  // R5
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  EXPECT_EQ(w.last.queued, 1u);
  const MapEntry& c = w.entry(0);
  ASSERT_EQ(c.state, PairState::Creating);
  EXPECT_EQ(c.bfStart, 35u);
  EXPECT_EQ(c.bfEnd, 43u);
  EXPECT_EQ(w.map.textPtr(c)->prefix, " quick brown fox jumps over the ");  // 32 units
  EXPECT_EQ(w.map.textPtr(c)->suffix, ".One cat and another cat.");

  BookPush first = w.push(/*loseReplies=*/true);
  ASSERT_EQ(first.ops.size(), 1u);
  EXPECT_EQ(first.ops[0].result, OpResult::LostReply);
  EXPECT_EQ(w.server.size(), 1u);
  EXPECT_TRUE(w.entry(0).has(kFlagAttempted));

  BookPush second = w.push();
  ASSERT_EQ(second.ops.size(), 1u);
  EXPECT_EQ(second.ops[0].result, OpResult::Adopted);
  EXPECT_EQ(second.sent, 0u);  // no second POST
  EXPECT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.entry(0).state, PairState::Paired);
  EXPECT_EQ(w.entry(0).remoteId, w.server[0].id);
}

TEST(BfhlSync, CreatePlacedBySearchStillSendsItsContext) {  // F2
  // No source range (an older clipping), and a stale range that no longer covers the text: both are placed
  // by their unique quote, and a context pass reads the prefix and suffix around the found range.
  World w;
  w.addLocal("lazy dog", 0, UINT32_MAX, UINT32_MAX, 1600000001);
  w.addLocal("jumps over", 0, 2, 12, 1600000002);
  w.reconcile();
  EXPECT_EQ(w.last.queued, 2u);
  EXPECT_EQ(w.last.passes, 2u);  // the search pass and one context pass for both
  const MapEntry& a = w.entry(0);
  ASSERT_EQ(a.state, PairState::Creating);
  EXPECT_EQ(a.bfStart, 35u);
  EXPECT_EQ(a.bfEnd, 43u);
  EXPECT_EQ(w.map.textPtr(a)->prefix, " quick brown fox jumps over the ");
  EXPECT_EQ(w.map.textPtr(a)->suffix, ".One cat and another cat.");
  const MapEntry& b = w.entry(1);
  ASSERT_EQ(b.state, PairState::Creating);
  EXPECT_EQ(b.bfStart, 20u);
  EXPECT_EQ(b.bfEnd, 30u);
  EXPECT_EQ(w.map.textPtr(b)->prefix, "The quick brown fox ");
  EXPECT_EQ(w.map.textPtr(b)->suffix, " the lazy dog.One cat and anothe");
}

TEST(BfhlSync, ANoteAddedBeforeTheFirstSyncGoesOutWithTheCreate) {  // F3
  // The clipping list's editor stores a note for a clipping no sync has seen as a LocalOnly entry.
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  MapEntry entry;
  entry.localFp = w.fpOf(0);
  entry.state = PairState::LocalOnly;
  entry.reason = Reason::None;
  w.map.entries.push_back(entry);
  w.map.setNote(w.map.entries.back(), "typed on the device");
  ++w.map.header.generation;
  w.reconcile();
  EXPECT_EQ(w.last.queued, 1u);
  ASSERT_EQ(w.entry(0).state, PairState::Creating);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "typed on the device");
  EXPECT_EQ(w.map.textPtr(w.entry(0))->quote, "lazy dog");
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].note, "typed on the device");
  EXPECT_EQ(w.entry(0).state, PairState::Paired);
  EXPECT_EQ(w.entry(0).baseNote, noteHash("typed on the device"));
  EXPECT_EQ(w.push().ops.size(), 0u);  // nothing left to send
}

TEST(BfhlSync, ADeferredContextPassKeepsTheAnchor) {
  World w;
  w.addLocal("lazy dog", 0, UINT32_MAX, UINT32_MAX);
  w.deferAfterSteps = 2;  // the time budget runs out after the search pass
  w.reconcile(/*haveList=*/false);
  EXPECT_EQ(w.last.queued, 1u);
  EXPECT_EQ(w.last.deferredWork, 0u);
  const MapEntry& c = w.entry(0);
  ASSERT_EQ(c.state, PairState::Creating);
  EXPECT_EQ(c.bfStart, 35u);
  EXPECT_TRUE(w.map.textPtr(c)->prefix.empty());  // sent without context rather than never
}

TEST(BfhlSync, AdoptsAMatchingRemoteInsteadOfCreating) {
  World w;
  w.server.push_back(RemoteH{7, 0, 35, 43, "lazy dog", "remote note", ""});
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  EXPECT_EQ(w.last.adopted, 1u);
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.entry(0).remoteId, 7u);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "remote note");  // C2: learned, not overwritten
  EXPECT_EQ(w.push().ops.size(), 0u);
}

TEST(BfhlSync, ConcurrentNoteEditsMergeOnceAndThenAreStable) {  // R4, C1
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "base", ""});
  w.reconcile();
  w.setLocalNote(0, "local edit");
  w.server[0].note = "remote edit";
  w.reconcile();
  EXPECT_EQ(w.last.merged, 1u);
  const std::string merged = "local edit\n[BookFusion] remote edit";
  EXPECT_EQ(w.map.noteOf(w.entry(0)), merged);

  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].kind, OpKind::Patch);
  EXPECT_EQ(p.ops[0].result, OpResult::Done);
  EXPECT_EQ(w.server[0].note, merged);

  w.reconcile();
  EXPECT_EQ(w.last.merged, 0u);
  EXPECT_EQ(w.last.notesPulled, 0u);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), merged);
  EXPECT_EQ(w.push().ops.size(), 0u);
}

TEST(BfhlSync, NoteEditsFlowBothWays) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.setLocalNote(0, "mine");
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(w.server[0].note, "mine");
  w.server[0].note = "theirs";
  w.reconcile();
  EXPECT_EQ(w.last.notesPulled, 1u);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "theirs");
  w.setLocalNote(0, "");  // clearing a note is an edit too
  w.push();
  EXPECT_EQ(w.server[0].note, "");
}

TEST(BfhlSync, ColourEditsFlowBothWays) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", "#ffff33"});
  w.reconcile();
  MapEntry& e = w.map.entries[static_cast<size_t>(w.entryFor(0))];
  e.localColour = 0x00AA66;
  e.set(kFlagColourSet, true);
  w.push();
  EXPECT_EQ(w.server[0].color, "#00aa66");
  w.server[0].color = "#ff3300";
  w.reconcile();
  EXPECT_EQ(w.entry(0).localColour, 0xFF3300u);
  EXPECT_EQ(w.push().ops.size(), 0u);
}

TEST(BfhlSync, LocalDeletionWithEvidenceDeletesRemotely) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.removeLocal(0, /*withEvidence=*/true);
  w.reconcile();
  EXPECT_EQ(w.last.restored, 0u);
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].kind, OpKind::Delete);
  EXPECT_TRUE(w.server.empty());
  w.reconcile();
  EXPECT_TRUE(w.local.empty());
  EXPECT_TRUE(w.map.entries.empty());
}

TEST(BfhlSync, UnknownBaseNeverUndoesADeletion) {  // C2
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "their note", ""});
  w.addLocal("quick brown", 0, 4, 15);
  w.reconcile();  // adopted: bases are learned from the remote
  ASSERT_EQ(w.last.adopted, 1u);
  MapEntry& e = w.map.entries[static_cast<size_t>(w.entryFor(0))];
  e.baseNote = kUnknown;  // as if the base had never been learned
  e.baseColour = kUnknown;
  w.removeLocal(0, true);
  w.reconcile();
  EXPECT_EQ(w.last.restored, 0u);
  EXPECT_TRUE(w.local.empty());
  w.push();
  EXPECT_TRUE(w.server.empty());
}

TEST(BfhlSync, EditOnBookFusionWinsOverALocalDeletion) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.removeLocal(0, true);
  w.server[0].note = "edited there";
  w.reconcile();
  EXPECT_EQ(w.last.restored, 1u);
  ASSERT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_EQ(w.server.size(), 1u);
}

TEST(BfhlSync, VanishedClippingWithoutEvidenceIsRestored) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.removeLocal(0, /*withEvidence=*/false);  // e.g. the clippings file was lost
  w.reconcile();
  EXPECT_EQ(w.last.restored, 1u);
  EXPECT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.server.size(), 1u);
}

TEST(BfhlSync, RemoteDeletionNeedsTwoCompleteListsAndWritesRecovery) {  // R3
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "n", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 3u);
  w.server.erase(w.server.begin());
  w.reconcile();
  EXPECT_EQ(w.last.removed, 0u);
  EXPECT_EQ(w.local.size(), 3u);
  w.reconcile(true, false, false, 224, /*complete=*/false);  // a partial list changes nothing
  EXPECT_EQ(w.last.removed, 0u);
  w.reconcile();
  EXPECT_EQ(w.last.removed, 1u);
  EXPECT_EQ(w.local.size(), 2u);
}

TEST(BfhlSync, SuspiciousListsRemoveNothing) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  const auto saved = w.server;
  w.server.clear();
  // S6: a manual sync does not override a suspicious list (an empty or cut list is not a user's decision):
  // neither the first lists, manual or not, nor any number of automatic ones remove anything.
  w.reconcile();
  EXPECT_TRUE(w.last.suspicious);
  EXPECT_EQ(w.last.removed, 0u);
  w.reconcile(true, /*manual=*/true);
  EXPECT_TRUE(w.last.suspicious);
  EXPECT_EQ(w.last.removed, 0u);
  EXPECT_EQ(w.last.deferred, 0u);
  for (int i = 0; i < 6; ++i) {
    w.reconcile();
    EXPECT_TRUE(w.last.suspicious);
    EXPECT_EQ(w.last.removed, 0u);
  }
  EXPECT_EQ(w.local.size(), 3u);
  // The list was wrong after all: everything is as before.
  w.server = saved;
  w.reconcile();
  EXPECT_FALSE(w.last.suspicious);
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.local.size(), 3u);
  EXPECT_EQ(w.map.header.suspiciousStreak, 0u);
}

// B-M6: every highlight of the book was deleted in a BookFusion app. The list is "suspicious" each time, so
// before nothing was ever removed. The third identical list asks once; a manual sync after it removes them.
TEST(BfhlSync, TheSameSuspiciousListAsksOnceThenAManualSyncRemoves) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "kept note", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  w.server.clear();
  w.reconcile();
  EXPECT_EQ(w.last.deferred, 0u);
  w.reconcile();
  EXPECT_EQ(w.last.deferred, 0u);
  w.reconcile();  // the third identical list: the question ("deleted there, sync now to remove: 3")
  EXPECT_TRUE(w.last.suspicious);
  EXPECT_EQ(w.last.deferred, 3u);
  EXPECT_EQ(w.last.removed, 0u);
  w.reconcile();  // asked once: later automatic syncs stay quiet and still remove nothing
  EXPECT_TRUE(w.last.suspicious);
  EXPECT_EQ(w.last.deferred, 0u);
  EXPECT_EQ(w.last.removed, 0u);
  ASSERT_EQ(w.local.size(), 3u);
  w.reconcile(true, /*manual=*/true);  // the answer
  EXPECT_FALSE(w.last.suspicious);
  EXPECT_EQ(w.last.removed, 3u);
  EXPECT_TRUE(w.local.empty());
  EXPECT_EQ(w.map.header.suspiciousStreak, 0u);
  EXPECT_FALSE(w.map.hasPushWork());  // removed here only: nothing is sent to BookFusion
  w.reconcile();
  EXPECT_FALSE(w.last.suspicious);
  EXPECT_EQ(w.last.removed, 0u);
}

// B-M6 (B-M8 of the task list): the book's only highlight, deleted on the phone.
TEST(BfhlSync, TheOnlyHighlightDeletedOnBookFusionCanBeRemoved) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 1u);
  w.server.clear();
  for (int i = 0; i < 2; ++i) {
    w.reconcile(true, /*manual=*/true);  // manual syncs count as lists but do not answer before the question
    EXPECT_EQ(w.last.removed, 0u);
    EXPECT_EQ(w.last.deferred, 0u);
  }
  w.reconcile(true, /*manual=*/true);  // the third list is the question, also on a manual sync
  EXPECT_EQ(w.last.deferred, 1u);
  EXPECT_EQ(w.last.removed, 0u);
  ASSERT_EQ(w.local.size(), 1u);
  w.reconcile(true, /*manual=*/true);
  EXPECT_EQ(w.last.removed, 1u);
  EXPECT_TRUE(w.local.empty());
}

// B-M6: only lists that agree count. A different number missing, or a good list in between, starts over.
TEST(BfhlSync, SuspiciousListsThatDisagreeNeverAsk) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.server.push_back(RemoteH{4, 0, 47, 54, "One cat", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 4u);
  const auto saved = w.server;
  for (int round = 0; round < 3; ++round) {
    w.server.clear();  // 4 missing
    w.reconcile();
    w.reconcile();
    EXPECT_EQ(w.last.deferred, 0u);
    w.server = saved;  // a good list: the count starts over
    w.reconcile();
    EXPECT_FALSE(w.last.suspicious);
    EXPECT_EQ(w.map.header.suspiciousStreak, 0u);
  }
  w.server.clear();
  w.reconcile();
  w.reconcile();
  EXPECT_EQ(w.map.header.suspiciousStreak, 2u);
  // A different suspicious list (an empty one that still counts 4, then one PDF-only list with none of ours):
  // the number missing is the same here, so make it differ by pairing one more highlight first.
  w.server = saved;
  w.server.push_back(RemoteH{5, 1, 4, 10, "Second", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 5u);
  w.server.clear();  // 5 missing now
  w.reconcile();
  EXPECT_EQ(w.map.header.suspiciousStreak, 1u);
  w.reconcile(true, /*manual=*/true);
  EXPECT_EQ(w.last.removed, 0u);
  EXPECT_EQ(w.local.size(), 5u);
}

// B-M6: a note typed here on a highlight that was deleted there is never lost to the removal: the edit wins
// and the highlight is created again with it (before, such a note was never sent at all).
TEST(BfhlSync, ANoteTypedOnAHighlightDeletedThereSurvivesTheConfirmedRemoval) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.server.clear();
  w.setLocalNote(0, "typed after it was deleted there");
  for (int i = 0; i < 3; ++i) {
    w.reconcile();
    w.push();
  }
  EXPECT_TRUE(w.server.empty());  // nothing went out so far: the old behaviour for good
  w.reconcile(true, /*manual=*/true);
  EXPECT_EQ(w.last.removed, 0u);
  ASSERT_EQ(w.local.size(), 1u);
  EXPECT_TRUE(w.recoveries.empty());
  w.reconcile(false);  // anchors the create
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].quote, "quick brown");
  EXPECT_EQ(w.server[0].note, "typed after it was deleted there");
  EXPECT_EQ(w.local.size(), 1u);
}

TEST(BfhlSync, AskFirstDefersRemoteDeletionsToAManualSync) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  w.server.pop_back();
  w.reconcile(true, false, true);
  w.reconcile(true, false, true);
  EXPECT_EQ(w.last.deferred, 1u);
  EXPECT_EQ(w.local.size(), 3u);
  w.reconcile(true, true, true);
  EXPECT_EQ(w.last.removed, 1u);
  EXPECT_EQ(w.local.size(), 2u);
}

TEST(BfhlSync, LocalNoteEditWinsOverARemoteDeletion) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  w.setLocalNote(0, "keep me");
  w.server.erase(w.server.begin());
  w.reconcile();
  w.reconcile();
  EXPECT_EQ(w.last.removed, 0u);
  EXPECT_EQ(w.entry(0).state, PairState::Creating);
  w.reconcile(false);  // the exit refresh computes the anchors again
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].result, OpResult::Created);
  EXPECT_EQ(w.server.back().note, "keep me");
}

TEST(BfhlSync, RepeatedTextIsNotWeaklyAdoptedAcrossVerifiedRanges) {  // M4
  World w;
  // "One cat and another cat.": first "cat" at fw 48..51, second at 64..67 (chapter 0 is 44 cps + 4).
  w.server.push_back(RemoteH{1, 0, 48, 51, "cat", "", ""});
  w.addLocal("cat", 0, 64, 67);
  w.reconcile();
  EXPECT_EQ(w.last.adopted, 0u);
  EXPECT_EQ(w.last.imported, 1u);
  EXPECT_EQ(w.last.queued, 1u);
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].result, OpResult::Created);  // not adopted by quote: "cat" is not unique
  EXPECT_EQ(w.server.size(), 2u);
}

TEST(BfhlSync, DifferentEditionRefusesAllWrites) {  // R6, M5
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "not in this book", "", ""});
  w.server.push_back(RemoteH{2, 9, 0, 5, "chapter nine", "", ""});
  w.server.push_back(RemoteH{3, 0, 4, 15, "also missing", "", ""});
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  EXPECT_TRUE(w.last.editionRefused);
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.last.queued, 0u);
  EXPECT_TRUE(w.map.header.flags & kMapFlagEditionRefused);
  EXPECT_EQ(w.push().ops.size(), 0u);
  w.reconcile(false);  // the exit refresh does not queue creates for a refused book
  EXPECT_EQ(w.last.queued, 0u);
}

TEST(BfhlSync, RelocatedHighlightsDoNotVouchForTheEdition) {  // M5, OFF-2
  World w;
  w.server.push_back(RemoteH{1, 0, 100, 111, "quick brown", "", ""});  // stale offsets, unique quote
  w.server.push_back(RemoteH{2, 0, 0, 3, "lazy dog", "", ""});
  w.reconcile();
  EXPECT_TRUE(w.last.editionRefused);  // every offset failed here: another copy
  EXPECT_EQ(w.last.verified, 0u);
  EXPECT_EQ(w.last.imported, 0u);
}

TEST(BfhlSync, ARelocationAmongVerifiedOffsetsIsStillPlaced) {  // M5
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.server.push_back(RemoteH{4, 0, 0, 4, "fox", "", ""});  // stale offsets, unique quote
  w.reconcile();
  EXPECT_FALSE(w.last.editionRefused);
  EXPECT_EQ(w.last.verified, 3u);
  EXPECT_EQ(w.last.relocated, 1u);
  EXPECT_EQ(w.last.imported, 4u);
}

TEST(BfhlSync, DeletedWhileTheCreateWasInFlightIsDeletedRemotely) {  // M2
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.push(/*loseReplies=*/true);  // the POST landed, the reply did not
  ASSERT_EQ(w.server.size(), 1u);
  w.removeLocal(0, true);
  w.reconcile(false);  // the exit refresh: no list
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].kind, OpKind::AdoptDelete);
  EXPECT_TRUE(w.server.empty());
  EXPECT_TRUE(w.map.entries.empty() || w.map.entries[0].state == PairState::RemoteDeleted);
}

TEST(BfhlSync, DeletedWhileTheCreateWasInFlightIsNotImportedBack) {  // M2, with a list first
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.push(/*loseReplies=*/true);
  w.removeLocal(0, true);
  w.reconcile();
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_TRUE(w.local.empty());
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].kind, OpKind::Delete);
  EXPECT_TRUE(w.server.empty());
}

TEST(BfhlSync, NeverSentCreateIsDroppedWithoutNetwork) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile(false);
  w.removeLocal(0, true);
  w.reconcile(false);
  EXPECT_TRUE(w.map.entries.empty());
  EXPECT_EQ(w.push().ops.size(), 0u);
}

TEST(BfhlSync, SecondLocalCopyOfAPairedHighlightIsAnAlias) {  // M1
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.addLocal("quick brown", 0, 4, 15, 1650000000);  // e.g. the same highlight via the CrossPoint server
  w.reconcile();
  EXPECT_EQ(w.last.aliased, 1u);
  EXPECT_EQ(w.last.queued, 0u);
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_EQ(w.server.size(), 1u);
}

TEST(BfhlSync, ImportsStopWhenTheStoreIsFull) {  // m7
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile(true, false, false, /*maxClippings=*/1);
  EXPECT_EQ(w.last.imported, 1u);
  EXPECT_EQ(w.last.skippedFull, 1u);
  w.reconcile(true, false, false, 2);
  EXPECT_EQ(w.last.imported, 1u);
  EXPECT_EQ(w.local.size(), 2u);
}

TEST(BfhlSync, ForeignImportsAreNeverPushed) {
  World w;
  w.local.push_back(LocalC{"lazy dog", 0, 35, 43, 1600000000, "ffeeddccbbaa9988bf55"});
  w.reconcile(false);
  EXPECT_EQ(w.last.queued, 0u);
  EXPECT_EQ(w.push().ops.size(), 0u);
}

TEST(BfhlSync, OurImportRepairsByKeyAfterALostMap) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.map.clear();
  w.map.header.bookId = kBook;
  w.reconcile();
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.entry(0).remoteId, 1u);
}

// ---- review round 2 (safety, offsets, concurrency) ---------------------------------------------------

TEST(BfhlSync, PushAdoptionKeepsTheRemoteNote) {  // S1
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();  // empty complete list: the edition is checked, the create queued
  ASSERT_EQ(w.entry(0).state, PairState::Creating);
  w.server.push_back(RemoteH{500, 0, 35, 43, "lazy dog", "phone note", ""});  // same passage, from the phone
  BookPush p1 = w.push();
  ASSERT_EQ(p1.ops.size(), 1u);
  EXPECT_EQ(p1.ops[0].result, OpResult::Adopted);
  EXPECT_EQ(p1.sent, 0u);
  w.reconcile();
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "phone note");
  w.push();
  ASSERT_NE(w.find(500), nullptr);
  EXPECT_EQ(w.find(500)->note, "phone note");
}

TEST(BfhlSync, OneListCountsOnceForARemoteDeletion) {  // S4, design 4.6 (2)
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.server.push_back(RemoteH{4, 0, 16, 19, "fox", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 4u);
  w.removeLocal(w.localIndexOf("fox"), true);
  w.reconcile(false);  // the exit refresh queues the DELETE; its delivery never runs
  w.server.erase(
      std::remove_if(w.server.begin(), w.server.end(), [](const RemoteH& r) { return r.id == 1 || r.id == 4; }),
      w.server.end());
  // The open follow-up keeps its list for the reader: the presence pass is left to that reconcile.
  BookPush p = w.push(false, /*presence=*/false);
  EXPECT_EQ(p.sent, 0u);
  w.reconcile();
  EXPECT_EQ(w.last.removed, 0u);
  EXPECT_NE(w.localIndexOf("quick brown"), SIZE_MAX);
  w.reconcile();  // a second list removes it
  EXPECT_EQ(w.last.removed, 1u);
}

TEST(BfhlSync, NeverSentCreateDoesNotDeleteAPhoneHighlightOnExit) {  // S2
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  {
    BookPush p;
    ASSERT_EQ(buildPush(w.map, kBook, p), 1u);  // attachPending: Sending saved; the job never sends
    EXPECT_TRUE(w.map.entries[0].has(kFlagSending));
    applyPush(w.map, p);
    EXPECT_FALSE(w.map.entries[0].maybeSent());
  }
  w.server.push_back(RemoteH{500, 0, 35, 43, "lazy dog", "phone note", ""});
  w.removeLocal(0, true);
  w.reconcile(false);
  w.push();
  EXPECT_NE(w.find(500), nullptr);
}

TEST(BfhlSync, NeverSentCreateDoesNotDeleteAPhoneHighlightOnOpen) {  // S2
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  {
    BookPush p;
    buildPush(w.map, kBook, p);
    applyPush(w.map, p);
  }
  w.server.push_back(RemoteH{500, 0, 35, 43, "lazy dog", "phone note", ""});
  w.removeLocal(0, true);
  w.reconcile();
  w.push();
  EXPECT_NE(w.find(500), nullptr);
}

TEST(BfhlSync, ALostCreateIsDeletedOnlyByItsOwnAddedAt) {  // S2
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.push(/*loseReplies=*/true);  // ours landed (added_at as sent)
  ASSERT_EQ(w.server.size(), 1u);
  w.server.push_back(RemoteH{500, 0, 35, 43, "lazy dog", "", ""});  // the same passage from the phone
  w.removeLocal(0, true);
  w.reconcile(false);
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].kind, OpKind::AdoptDelete);
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].id, 500u);
}

TEST(BfhlSync, ACrashAfterTheJobWasBuiltAdoptsTheLandedCreate) {  // S2: Sending survives a reboot
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  BookPush p;
  ASSERT_EQ(buildPush(w.map, kBook, p), 1u);  // saved with Sending, then the POST lands and the device dies
  RemoteH landed{900, 0, 35, 43, "lazy dog", "", ""};
  landed.added = w.local[0].ts;
  w.server.push_back(landed);
  w.reconcile();
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.entry(0).state, PairState::Paired);
  EXPECT_EQ(w.entry(0).remoteId, 900u);
  EXPECT_FALSE(w.entry(0).maybeSent());
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_EQ(w.server.size(), 1u);
}

TEST(BfhlSync, RestoreAfterARemoteNoteEditTakesTheNewNote) {  // S7
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "first thought", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 1u);
  w.removeLocal(0, true);
  w.find(1)->note = "second thought";
  ++w.find(1)->updated;
  w.reconcile();
  EXPECT_EQ(w.last.restored, 1u);
  EXPECT_EQ(w.last.merged, 0u);
  w.push();
  EXPECT_EQ(w.find(1)->note, "second thought");
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "second thought");
}

TEST(BfhlSync, DeletingOneOfTwoCopiesOnBookFusionKeepsTheHighlight) {  // S5
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 3u);
  w.server.push_back(RemoteH{9, 0, 4, 15, "quick brown", "", ""});  // the same highlight again
  w.reconcile();
  EXPECT_EQ(w.last.aliased, 1u);
  w.server.erase(w.server.begin());  // the older copy is deleted on the web
  for (int i = 0; i < 3; ++i) {
    w.reconcile();
    EXPECT_EQ(w.last.removed, 0u);
    EXPECT_EQ(w.last.imported, 0u);
  }
  const size_t kept = w.localIndexOf("quick brown");
  ASSERT_NE(kept, SIZE_MAX);
  EXPECT_EQ(w.entry(kept).remoteId, 9u);
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_NE(w.find(9), nullptr);
}

TEST(BfhlSync, NoCreateBeforeAnEditionVerdict) {  // S3
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "not in this book", "", ""});
  w.server.push_back(RemoteH{2, 9, 0, 5, "chapter nine", "", ""});
  w.server.push_back(RemoteH{3, 0, 4, 15, "also missing", "", ""});
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile(false);  // the first exit refresh of this book: no list, no verdict
  EXPECT_FALSE(w.map.hasPushWork());
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_EQ(w.server.size(), 3u);
  w.reconcile();
  EXPECT_TRUE(w.last.editionRefused);
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_EQ(w.server.size(), 3u);
}

TEST(BfhlSync, ACutListThatVerifiedNothingIsNoVerdict) {  // S3
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile(true, false, false, 224, /*complete=*/false);
  EXPECT_FALSE(w.map.header.flags & kMapFlagEditionChecked);
  EXPECT_EQ(w.push().ops.size(), 0u);
  w.reconcile();
  EXPECT_TRUE(w.map.header.flags & kMapFlagEditionChecked);
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].result, OpResult::Created);
}

TEST(BfhlSync, AChangedFileNeedsANewVerdict) {  // S3
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  ASSERT_TRUE(w.map.header.flags & kMapFlagEditionChecked);
  w.map.header.editionFp = 12345;  // the verdict was for another file
  w.reconcile(false);
  EXPECT_FALSE(w.map.header.flags & kMapFlagEditionChecked);
  EXPECT_EQ(w.push().ops.size(), 0u);
}

TEST(BfhlSync, ASkippedFullRemoteIsAdoptedNotDuplicated) {  // S8
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile(true, false, false, /*maxClippings=*/1);
  ASSERT_EQ(w.last.skippedFull, 1u);
  w.addLocal("lazy dog", 0, 35, 43, 1650000000);
  w.reconcile(false);
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].result, OpResult::Adopted);
  EXPECT_EQ(w.server.size(), 2u);
  w.reconcile(true, false, false, 224);
  EXPECT_EQ(w.last.imported, 0u);  // the skipped entry went with the adoption
  EXPECT_EQ(w.local.size(), 2u);
}

TEST(BfhlSync, AFullStoreIsNotRetriedOrReportedEveryTime) {  // CONC-3
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 1, 4, 10, "Second", "", ""});
  w.reconcile(true, false, false, /*maxClippings=*/1);
  EXPECT_EQ(w.last.imported, 1u);
  EXPECT_EQ(w.last.skippedFull, 2u);
  w.reconcile(true, false, false, 1);
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.last.skippedFull, 0u);  // told once
  EXPECT_EQ(w.last.passes, 0u);       // nothing to place while the store is full
  w.reconcile(true, false, false, 2);
  EXPECT_EQ(w.last.imported, 1u);
  EXPECT_EQ(w.local.size(), 2u);
}

TEST(BfhlSync, EditionVerdictIgnoresRelocations) {  // OFF-2
  World w(
      {"<p>Alpha bravo charlie.</p><p>Delta echo foxtrot.</p><p>Golf hotel india.</p>"
       "<p>Juliet kilo lima.</p><p>Mike november oscar.</p>"});
  // Every quote is in this file, none where its offsets say: another edition.
  w.server.push_back(RemoteH{101, 0, 16, 21, "bravo", "", ""});
  w.server.push_back(RemoteH{102, 0, 36, 48, "echo foxtrot", "", ""});
  w.server.push_back(RemoteH{103, 0, 54, 59, "hotel", "", ""});
  w.server.push_back(RemoteH{104, 0, 73, 82, "kilo lima", "", ""});
  w.addLocal("november", 0, 78, 86);
  w.reconcile();
  EXPECT_TRUE(w.last.editionRefused);
  EXPECT_EQ(w.last.verified, 0u);
  EXPECT_EQ(w.last.queued, 0u);
  EXPECT_EQ(w.push().ops.size(), 0u);
}

TEST(BfhlSync, ListAndNumberMarkersInClipTextStillCreate) {  // OFF-3
  World w({"<ul><li>First item</li><li>Second item</li></ul><ol><li>Alpha</li><li>Beta</li></ol>"});
  w.addLocal("\xE2\x80\xA2 First item\n\xE2\x80\xA2 Second item", 0, 0, 21);
  w.addLocal("Alpha\n2. Beta", 0, 21, 30, 1600000001);
  w.reconcile();
  EXPECT_EQ(w.last.localUnplaced, 0u);
  EXPECT_EQ(w.last.queued, 2u);
  BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 2u);
  ASSERT_EQ(w.server.size(), 2u);
  EXPECT_EQ(w.server[0].quote, "First item\nSecond item");  // what BookFusion has in the file
  EXPECT_EQ(w.server[1].quote, "Alpha\nBeta");
  w.reconcile();
  EXPECT_EQ(w.last.imported, 0u);  // our own creates pair, nothing comes back
  EXPECT_EQ(w.local.size(), 2u);
}

TEST(BfhlSync, ASpentTimeBudgetLeavesTheRestForLater) {  // CONC-8
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.addLocal("chapter text", 1, 7, 19, 1600000001);
  w.reconcile();  // checked, both queued
  ASSERT_EQ(w.last.queued, 2u);
  w.push();
  ASSERT_EQ(w.server.size(), 2u);
  w.addLocal("quick brown", 0, 4, 15, 1600000002);
  w.addLocal("Second", 1, 0, 6, 1600000003);
  w.deferAfterSteps = 2;  // the work list, then one chapter pass
  w.reconcile(false);
  EXPECT_EQ(w.last.passes, 1u);
  EXPECT_EQ(w.last.queued, 1u);
  EXPECT_GE(w.last.deferredWork, 1u);
  EXPECT_EQ(w.last.localUnplaced, 0u);  // not reached is not "not found"
  w.deferAfterSteps = -1;
  w.reconcile(false);
  EXPECT_EQ(w.last.queued, 1u);
  w.push();
  EXPECT_EQ(w.server.size(), 4u);
}

// ---- final review (stage 2 before its first install) -------------------------------------------------

namespace {

long onServer(const World& w, const char* quote) {
  return static_cast<long>(
      std::count_if(w.server.begin(), w.server.end(), [quote](const RemoteH& r) { return r.quote == quote; }));
}

const MapEntry* entryOfFp(const World& w, uint64_t fp) {
  const int e = w.map.findLocal(fp);
  return e < 0 ? nullptr : &w.map.entries[static_cast<size_t>(e)];
}

}  // namespace

// R1: a clipping removed in the clipping list while the reader's sliced reconcile runs shifts the store; a
// new clipping anchored in that reconcile cannot read its text in decide(). Nothing is written for it then
// (before: a default entry, Paired without an id, later removed as "deleted on BookFusion"); the next
// reconcile creates it.
TEST(BfhlSync, AClippingRemovedDuringTheSlicedReconcileDoesNotLoseANewOne) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 1, 4, 10, "Second", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 3u);
  w.addLocal("lazy dog", 0, 35, 43, 1600000123);  // made on the device, never synced
  const uint64_t fp = w.fpOf(3);
  bool removed = false;
  w.midway = [&w, &removed](int step) {
    if (step != 2) return;  // after the chapter pass, before decide()
    w.removeLocal(w.localIndexOf("quick brown"), true);
    removed = true;
  };
  w.reconcile();
  w.midway = nullptr;
  ASSERT_TRUE(removed);
  EXPECT_EQ(w.last.queued, 0u);
  EXPECT_EQ(entryOfFp(w, fp), nullptr);  // no entry for a record that moved under the reconcile

  for (int round = 0; round < 3; ++round) {
    w.reconcile();
    w.push();
  }
  EXPECT_NE(w.localIndexOf("lazy dog"), SIZE_MAX);
  EXPECT_EQ(onServer(w, "lazy dog"), 1);
  EXPECT_EQ(onServer(w, "quick brown"), 0);  // the clipping removed meanwhile was deleted on BookFusion
  ASSERT_NE(entryOfFp(w, fp), nullptr);
  EXPECT_EQ(entryOfFp(w, fp)->state, PairState::Paired);
}

// R1: an entry an earlier build left Paired without a remote id is a clipping waiting for its create.
TEST(BfhlSync, AnUnpairedEntryIsCreatedAgainWithItsNote) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.addLocal("lazy dog", 0, 35, 43, 1600000123);
  MapEntry zombie;  // state Paired, remoteId 0
  zombie.localFp = w.fpOf(1);
  w.map.entries.push_back(zombie);
  w.map.setNote(w.map.entries.back(), "kept note");
  MapEntry orphan;  // the same without a clipping: dropped
  orphan.localFp = 12345;
  w.map.entries.push_back(orphan);
  for (int round = 0; round < 3; ++round) {
    w.reconcile();
    EXPECT_EQ(w.last.removed, 0u);
    w.push();
  }
  EXPECT_NE(w.localIndexOf("lazy dog"), SIZE_MAX);
  ASSERT_EQ(onServer(w, "lazy dog"), 1);
  const auto it =
      std::find_if(w.server.begin(), w.server.end(), [](const RemoteH& r) { return r.quote == "lazy dog"; });
  EXPECT_EQ(it->note, "kept note");
  EXPECT_EQ(w.map.findLocal(12345), -1);
}

// F1: a BookFusion highlight with two clippings here (its import and a copy made on the device). Removing
// the import keeps the highlight: the copy takes the pair over (no DELETE, nothing restored).
TEST(BfhlSync, RemovingOneOfTwoLocalCopiesKeepsTheHighlight) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "phone note", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 1u);
  w.addLocal("quick brown", 0, 4, 15, 1650000000);  // the same passage, highlighted on the device
  const uint64_t copyFp = w.fpOf(1);
  w.reconcile(false);  // exit: the copy is an alias
  EXPECT_EQ(w.last.aliased, 1u);
  EXPECT_EQ(w.push().ops.size(), 0u);

  w.removeLocal(0, true);  // the import row, in the clipping list
  w.reconcile(false);      // exit, no list
  EXPECT_EQ(w.last.takenOver, 1u);
  EXPECT_EQ(w.push().ops.size(), 0u);
  ASSERT_NE(w.find(1), nullptr);
  const MapEntry* pair = entryOfFp(w, copyFp);
  ASSERT_NE(pair, nullptr);
  EXPECT_EQ(pair->state, PairState::Paired);
  EXPECT_EQ(pair->remoteId, 1u);
  EXPECT_EQ(w.map.noteOf(*pair), "phone note");
  EXPECT_FALSE(w.map.hasPushWork());

  w.reconcile();  // reopen with a list: nothing restored, nothing written
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_NE(w.find(1), nullptr);
  EXPECT_TRUE(w.recoveries.empty());

  // The last copy removed: now BookFusion deletes it.
  w.removeLocal(0, true);
  w.reconcile(false);
  w.push();
  EXPECT_EQ(w.find(1), nullptr);
}

// F1 with a list, the created clipping removed and its copy left.
TEST(BfhlSync, RemovingTheCreatedClippingHandsTheHighlightToItsCopy) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43, 1600000001);
  w.reconcile();
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  w.addLocal("lazy dog", 0, 35, 43, 1600000002);
  w.reconcile();
  EXPECT_EQ(w.last.aliased, 1u);
  w.removeLocal(0, true);
  w.reconcile();  // reader open with a list
  EXPECT_EQ(w.last.takenOver, 1u);
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_EQ(w.server.size(), 1u);
}

// F1: an alias without the pair's anchors (an older build) is still found by its quote in a list.
TEST(BfhlSync, AnAnchorlessCopyTakesOverByItsQuoteInAList) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.addLocal("quick brown", 0, 4, 15, 1650000000);
  w.reconcile();
  ASSERT_EQ(w.last.aliased, 1u);
  for (MapEntry& e : w.map.entries) {
    if (e.state == PairState::Alias) e.chapter = 0, e.bfStart = 0, e.bfEnd = 0;
  }
  w.removeLocal(0, true);
  w.reconcile();
  EXPECT_EQ(w.last.takenOver, 1u);
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_NE(w.find(1), nullptr);
  EXPECT_EQ(w.local.size(), 1u);
}

// F1: removing the copy itself never touches BookFusion.
TEST(BfhlSync, RemovingTheCopyLeavesThePairAlone) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.addLocal("quick brown", 0, 4, 15, 1650000000);
  w.reconcile(false);
  w.removeLocal(1, true);
  w.reconcile(false);
  EXPECT_EQ(w.last.takenOver, 0u);
  EXPECT_EQ(w.push().ops.size(), 0u);
  w.reconcile();
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_NE(w.find(1), nullptr);
  EXPECT_EQ(w.local.size(), 1u);
}

// R2: a note PATCH BookFusion side-stepped (the note moved there too) is not built again for every
// automatic delivery; the next reconcile with a list keeps both notes and sends them.
TEST(BfhlSync, ASideSteppedNotePatchWaitsForTheNextList) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "base", ""});
  w.reconcile();
  w.setLocalNote(0, "edited on the device");
  w.find(1)->note = "edited on the Kindle";
  ++w.find(1)->updated;
  ASSERT_TRUE(w.map.hasPushWork());
  const BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].result, OpResult::SkippedConflict);
  EXPECT_FALSE(w.map.hasPushWork());  // no Wi-Fi for every later exit or sleep
  EXPECT_EQ(w.push().ops.size(), 0u);
  w.reconcile();  // the next open
  EXPECT_EQ(w.last.merged, 1u);
  EXPECT_TRUE(w.map.hasPushWork());
  w.push();
  EXPECT_EQ(w.find(1)->note, "edited on the device\n[BookFusion] edited on the Kindle");
  EXPECT_FALSE(w.map.hasPushWork());
}

// R2: the same for a note edited here on a highlight deleted elsewhere; the lists settle it (the edit wins:
// the clipping is created again with its note).
TEST(BfhlSync, ANoteEditOnAHighlightDeletedElsewhereWaitsForTheLists) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  w.setLocalNote(w.localIndexOf("quick brown"), "my thought");
  w.server.erase(w.server.begin());
  const BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].result, OpResult::Gone);
  EXPECT_FALSE(w.map.hasPushWork());
  EXPECT_EQ(w.push().ops.size(), 0u);
  for (int round = 0; round < 3; ++round) {
    w.reconcile();
    w.push();
  }
  ASSERT_EQ(onServer(w, "quick brown"), 1);
  const auto it =
      std::find_if(w.server.begin(), w.server.end(), [](const RemoteH& r) { return r.quote == "quick brown"; });
  EXPECT_EQ(it->note, "my thought");
  EXPECT_NE(w.localIndexOf("quick brown"), SIZE_MAX);
}

// DEV-1: a list that stays incomplete holds every create back; such a delivery counts towards the backoff.
TEST(BfhlSync, ADeliveryAnIncompleteListHeldBackCountsAsFailed) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  ASSERT_TRUE(w.map.hasPushWork());
  const BookPush held = w.push(false, true, /*totalCount=*/5000);
  EXPECT_FALSE(held.listComplete);
  EXPECT_EQ(held.sent, 0u);
  EXPECT_EQ(deliveryOutcome(200, held), DeliveryOutcome::Failed);
  EXPECT_EQ(deliveryOutcome(401, held), DeliveryOutcome::NotCounted);
  EXPECT_EQ(deliveryOutcome(0, held), DeliveryOutcome::NotCounted);
  EXPECT_TRUE(w.map.hasPushWork());
  const BookPush done = w.push();
  EXPECT_EQ(done.sent, 1u);
  EXPECT_EQ(deliveryOutcome(200, done), DeliveryOutcome::Succeeded);
  EXPECT_EQ(deliveryOutcome(503, done), DeliveryOutcome::Failed);
  const BookPush idle = w.push(false, true, 5000);  // nothing to do: not a failure
  EXPECT_EQ(deliveryOutcome(200, idle), DeliveryOutcome::Succeeded);
}

// B-M7: one highlight with a note too large for the list buffer no longer blocks the book: the others are
// imported, a new clipping is created, a deletion goes out; the large one is kept as "cannot be shown here",
// is not imported, not deleted, and not taken for a deletion on BookFusion.
TEST(BfhlSync, OneOversizeHighlightDoesNotBlockTheBook) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 20, 25, "jumps", std::string(ListParser::kDefaultElementCap + 100, 'x'), ""});
  w.server.push_back(RemoteH{3, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile();
  EXPECT_EQ(w.last.imported, 2u);
  EXPECT_EQ(w.last.unplaced, 1u);
  EXPECT_FALSE(w.last.editionRefused);
  ASSERT_EQ(w.local.size(), 2u);
  const int big = w.map.findRemote(2);
  ASSERT_GE(big, 0);
  EXPECT_EQ(w.map.entries[static_cast<size_t>(big)].state, PairState::RemoteUnplaced);
  EXPECT_EQ(w.map.entries[static_cast<size_t>(big)].reason, Reason::Oversize);
  const int streams = w.source.streams;
  w.reconcile();  // nothing to retry: no chapter pass for it
  EXPECT_EQ(w.source.streams, streams);
  EXPECT_EQ(w.last.imported, 0u);

  w.addLocal("One cat", 0, 47, 54);                 // a create
  w.removeLocal(w.localIndexOf("lazy dog"), true);  // a DELETE
  w.reconcile(false);
  const BookPush p = w.push();
  EXPECT_TRUE(p.listComplete);
  EXPECT_EQ(p.sent, 2u);
  EXPECT_EQ(onServer(w, "One cat"), 1);
  EXPECT_EQ(onServer(w, "lazy dog"), 0);
  EXPECT_EQ(onServer(w, "jumps"), 1);
  for (int i = 0; i < 3; ++i) w.reconcile();
  EXPECT_EQ(onServer(w, "jumps"), 1);
  EXPECT_EQ(w.local.size(), 2u);
  EXPECT_GE(w.map.findRemote(2), 0);
}

// B-M7: a highlight imported while it was small stays paired when its note on BookFusion grows past the list
// buffer: it is still "there", so it is neither removed here nor restored a second time.
TEST(BfhlSync, APairedHighlightWhoseNoteGrewOversizeStaysPaired) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "short", ""});
  w.server.push_back(RemoteH{2, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 2u);
  w.find(1)->note = std::string(ListParser::kDefaultElementCap + 100, 'y');
  for (int i = 0; i < 3; ++i) {
    w.reconcile();
    EXPECT_EQ(w.last.removed, 0u);
    EXPECT_EQ(w.last.imported, 0u);
    EXPECT_EQ(w.local.size(), 2u);
  }
  const MapEntry& e = w.entry(w.localIndexOf("quick brown"));
  EXPECT_EQ(e.state, PairState::Paired);
  EXPECT_EQ(e.missCount, 0u);
  EXPECT_EQ(w.map.noteOf(e), "short");  // the long note could not be read: the old one stays, nothing is sent
  EXPECT_EQ(w.push().sent, 0u);
  EXPECT_EQ(w.find(1)->note.size(), ListParser::kDefaultElementCap + 100);
}

// B-L8: a pair's clipping went missing without a deletion record (so it would be restored) and the user
// highlighted the same passage again. Before: the old highlight came back as a second clipping and the new
// clipping was created as a second highlight on BookFusion. Now the new clipping takes the pair.
TEST(BfhlSync, ARehighlightOfAPassageWhoseClippingVanishedTakesThePair) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "its note", "#ffff33"});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 2u);
  w.removeLocal(w.localIndexOf("quick brown"), /*withEvidence=*/false);
  w.addLocal("quick brown", 0, 4, 15, 1600000555);
  w.reconcile();
  EXPECT_EQ(w.last.restored, 0u);
  EXPECT_EQ(w.last.imported, 0u);
  EXPECT_EQ(w.last.queued, 0u);
  EXPECT_EQ(w.last.takenOver, 1u);
  ASSERT_EQ(w.local.size(), 2u);
  const MapEntry& e = w.entry(w.localIndexOf("quick brown"));
  EXPECT_EQ(e.state, PairState::Paired);
  EXPECT_EQ(e.remoteId, 1u);
  EXPECT_EQ(w.map.noteOf(e), "its note");
  EXPECT_FALSE(e.has(kFlagImported));
  EXPECT_EQ(w.push().sent, 0u);
  w.reconcile(false);
  EXPECT_EQ(w.push().sent, 0u);
  w.reconcile();
  EXPECT_EQ(w.server.size(), 2u);
  EXPECT_EQ(onServer(w, "quick brown"), 1);
  EXPECT_EQ(w.local.size(), 2u);
  // Deleting the new clipping deletes the highlight, as for any pair.
  w.removeLocal(w.localIndexOf("quick brown"), true);
  w.reconcile(false);
  w.push();
  EXPECT_EQ(onServer(w, "quick brown"), 0);
}

// B-L8: the same when a note was typed on the new clipping before the sync: the note goes to the pair and
// is sent as an edit; nothing is duplicated, and a note BookFusion holds is merged, not overwritten.
TEST(BfhlSync, ARehighlightWithANoteTakesThePairAndKeepsBothNotes) {
  for (const bool remoteHasNote : {false, true}) {
    World w;
    w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", remoteHasNote ? "from BookFusion" : "", ""});
    w.reconcile();
    w.removeLocal(0, /*withEvidence=*/false);
    w.addLocal("quick brown", 0, 4, 15, 1600000555);
    MapEntry typed;  // as saveClippingNote(): a clipping without a pair gets a LocalOnly entry with its note
    typed.localFp = w.fpOf(0);
    typed.state = PairState::LocalOnly;
    w.map.entries.push_back(typed);
    w.map.setNote(w.map.entries.back(), "typed here");
    w.reconcile();
    EXPECT_EQ(w.last.restored, 0u);
    ASSERT_EQ(w.local.size(), 1u);
    w.push();
    w.reconcile();
    ASSERT_EQ(w.server.size(), 1u) << remoteHasNote;
    EXPECT_EQ(w.server[0].id, 1u);
    EXPECT_NE(w.server[0].note.find("typed here"), std::string::npos) << w.server[0].note;
    EXPECT_NE(w.map.noteOf(w.entry(0)).find("typed here"), std::string::npos);
    EXPECT_EQ(w.local.size(), 1u);
  }
}

// B-L8: with a deletion record it is a deletion followed by a new highlight, as before: the old one is
// deleted on BookFusion (with its note) and the new clipping is created.
TEST(BfhlSync, ADeletedThenRehighlightedPassageIsDeletedAndCreated) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "old note", ""});
  w.reconcile();
  w.removeLocal(0, /*withEvidence=*/true);
  w.addLocal("quick brown", 0, 4, 15, 1600000555);
  w.reconcile();
  EXPECT_EQ(w.last.takenOver, 0u);
  w.push();
  w.reconcile();
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_NE(w.server[0].id, 1u);
  EXPECT_EQ(w.server[0].note, "");
  EXPECT_EQ(w.local.size(), 1u);
}

// B-L8: a list that shows another copy of the book ends the reconcile before its decisions. The deletion
// records it was given must not be consumed, or the deletion becomes a restore once the right copy is back.
TEST(BfhlSync, ARefusedReconcileKeepsTheDeletionRecords) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 2u);
  w.removeLocal(w.localIndexOf("quick brown"), /*withEvidence=*/true);
  // Two highlights whose offsets and quotes are not in this file: the list speaks for another copy.
  w.server.push_back(RemoteH{8, 0, 500, 520, "text of another edition", "", ""});
  w.server.push_back(RemoteH{9, 1, 600, 630, "more text of another edition", "", ""});
  w.reconcile();
  ASSERT_TRUE(w.last.editionRefused);
  EXPECT_EQ(w.evidence.size(), 1u);  // kept
  w.push();
  EXPECT_EQ(onServer(w, "quick brown"), 1);  // nothing is sent for a refused book
  // The right file is back (another fingerprint) and the list is the book's own again.
  w.server.pop_back();
  w.server.pop_back();
  w.editionFp = 78;
  w.reconcile();
  EXPECT_FALSE(w.last.editionRefused);
  EXPECT_EQ(w.last.restored, 0u);
  EXPECT_TRUE(w.evidence.empty());  // used now
  EXPECT_EQ(w.local.size(), 1u);
  w.push();
  EXPECT_EQ(onServer(w, "quick brown"), 0);  // the deletion went out
  EXPECT_EQ(onServer(w, "lazy dog"), 1);
}

namespace {
// An ArduinoJson allocator that runs out after `budget` bytes.
class TightAllocator final : public ArduinoJson::Allocator {
 public:
  explicit TightAllocator(size_t budget) : left_(budget) {}
  void* allocate(size_t size) override {
    if (size > left_) return nullptr;
    left_ -= size;
    return malloc(size);
  }
  void deallocate(void* pointer) override { free(pointer); }
  void* reallocate(void* pointer, size_t size) override {
    if (size > left_) return nullptr;
    left_ -= size;
    return realloc(pointer, size);
  }

 private:
  size_t left_;
};
}  // namespace

// B-L8: a request body that could not be built whole (no memory for the JSON document) is never sent. Before,
// the part that fit was serialized as valid JSON: a create without its quote, or a PATCH without its note.
TEST(BfhlSync, ABodyThatCouldNotBeBuiltWholeIsNotSent) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.setLocalNote(0, std::string(600, 'n'));  // a PATCH
  w.addLocal("lazy dog", 0, 35, 43);          // a create
  w.reconcile(false);
  for (const size_t budget : {size_t{0}, size_t{64}, size_t{300}, size_t{700}}) {
    TightAllocator tight(budget);
    setPushJsonAllocatorForTest(&tight);
    Map copy = w.map;
    BookPush p;
    buildPush(copy, kBook, p);
    setPushJsonAllocatorForTest(nullptr);
    for (const Op& op : p.ops) {
      JsonDocument body;
      ASSERT_FALSE(deserializeJson(body, p.bodies.data() + op.bodyOffset, op.bodyLength)) << budget;
      if (op.kind == OpKind::Create) {
        EXPECT_EQ(body["quote_text"].as<std::string>(), "lazy dog") << budget;
        EXPECT_TRUE(body["start_offset"].is<uint32_t>() && body["end_offset"].is<uint32_t>()) << budget;
        EXPECT_TRUE(body["book_id"].is<uint64_t>() && body["added_at"].is<const char*>()) << budget;
      } else {
        EXPECT_EQ(body["note"].as<std::string>(), std::string(600, 'n')) << budget;
      }
    }
    // A create that was left out is still a create (not given up as "too large"), and not marked as sent.
    const int e = copy.findLocal(w.fpOf(w.localIndexOf("lazy dog")));
    ASSERT_GE(e, 0);
    EXPECT_EQ(copy.entries[static_cast<size_t>(e)].state, PairState::Creating) << budget;
    const bool hasCreate =
        std::any_of(p.ops.begin(), p.ops.end(), [](const Op& op) { return op.kind == OpKind::Create; });
    EXPECT_EQ(copy.entries[static_cast<size_t>(e)].has(kFlagSending), hasCreate) << budget;
  }
  // With memory, both go out whole.
  const BookPush all = w.push();
  EXPECT_EQ(all.sent, 2u);
  EXPECT_EQ(w.find(1)->note, std::string(600, 'n'));
  EXPECT_EQ(onServer(w, "lazy dog"), 1);
}

// B-M4: how long to leave BookFusion alone after a 429 / 503.
TEST(BfhlSync, RetryAfterIsReadAsSecondsWithinLimits) {
  const auto seconds = [](const char* header) {
    return retryAfterSeconds(header, header ? std::strlen(header) : 0);
  };
  EXPECT_EQ(seconds("120"), 120u);
  EXPECT_EQ(seconds(" 600 "), 600u);
  EXPECT_EQ(seconds("0"), kBusyMinSeconds);
  EXPECT_EQ(seconds("5"), kBusyMinSeconds);
  EXPECT_EQ(seconds("86400"), kBusyMaxSeconds);
  EXPECT_EQ(seconds("999999999"), kBusyMaxSeconds);
  EXPECT_EQ(seconds(nullptr), kBusyDefaultSeconds);  // no header (or two)
  EXPECT_EQ(seconds(""), kBusyDefaultSeconds);
  EXPECT_EQ(seconds("Wed, 21 Oct 2026 07:28:00 GMT"), kBusyDefaultSeconds);  // the date form
  EXPECT_EQ(seconds("-5"), kBusyDefaultSeconds);
  EXPECT_EQ(seconds("soon"), kBusyDefaultSeconds);
  EXPECT_TRUE(serverBusyStatus(429));
  EXPECT_TRUE(serverBusyStatus(503));
  for (const int status : {200, 204, 400, 401, 404, 408, 422, 500, 502, 504, -1, 0}) {
    EXPECT_FALSE(serverBusyStatus(status)) << status;
  }
}

// B-M4: the stored "not before" holds automatic syncs back until it has passed, and never longer than the
// cap: a clock set back, a damaged value or no clock at all must not stop syncing for good.
TEST(BfhlSync, TheNotBeforeTimeHoldsOnlyUntilItPassesAndNeverPastTheCap) {
  const uint32_t now = 1800000000;
  EXPECT_TRUE(serverBusyAt(now, now + 1));
  EXPECT_TRUE(serverBusyAt(now, now + 120));
  EXPECT_TRUE(serverBusyAt(now, now + kBusyMaxSeconds));
  EXPECT_FALSE(serverBusyAt(now, now));
  EXPECT_FALSE(serverBusyAt(now, now - 1));
  EXPECT_FALSE(serverBusyAt(now, 0));
  EXPECT_FALSE(serverBusyAt(now, now + kBusyMaxSeconds + 1));  // the clock went back, or not a stored value
  EXPECT_FALSE(serverBusyAt(now, UINT32_MAX));
  EXPECT_FALSE(serverBusyAt(0, now + 120));  // no clock
}

// Review finding (2026-12-20, second pass): the wait is not kept once BookFusion answers a later (manual) sync.
TEST(BfhlSync, AnAnsweredSyncEndsTheWait) {
  EXPECT_TRUE(serverBusyOver(0, 200));
  EXPECT_TRUE(serverBusyOver(0, 299));
  // Another 429 / 503 in the same job: the wait it stored stands, whatever else was answered.
  EXPECT_FALSE(serverBusyOver(300, 200));
  // Nothing was answered: not sent, a lost connection, low memory, a revoked token, an error.
  for (const int status : {0, -1, -2, -3, 199, 300, 401, 404, 429, 500, 503}) {
    EXPECT_FALSE(serverBusyOver(0, status)) << status;
  }
}

// A-H1: a reconcile step starts only in a pause: nothing waiting to be handled, and the page up for a while.
TEST(BfhlSync, AReconcileStepWaitsForAPauseInReading) {
  const uint32_t shown = 100000;
  EXPECT_FALSE(reconcileStepAllowed(false, shown, shown));                         // the page just appeared
  EXPECT_FALSE(reconcileStepAllowed(false, shown + kReconcileIdleMs - 1, shown));  // still within a page-turn burst
  EXPECT_TRUE(reconcileStepAllowed(false, shown + kReconcileIdleMs, shown));
  EXPECT_TRUE(reconcileStepAllowed(false, shown + 60000, shown));
  // A key press or a queued page turn always goes first, however long the page has been up.
  EXPECT_FALSE(reconcileStepAllowed(true, shown + kReconcileIdleMs, shown));
  EXPECT_FALSE(reconcileStepAllowed(true, shown + 60000, shown));
  // Every page turn starts the wait again.
  const uint32_t turned = shown + 60000;
  EXPECT_FALSE(reconcileStepAllowed(false, turned + 200, turned));
  // millis() wrapping around does not stall the reconcile or let it in early.
  const uint32_t nearWrap = UINT32_MAX - 500;
  EXPECT_FALSE(reconcileStepAllowed(false, nearWrap + 1000, nearWrap));  // 1000 ms later (wrapped)
  EXPECT_TRUE(reconcileStepAllowed(false, nearWrap + 2000, nearWrap));
  EXPECT_TRUE(reconcileStepAllowed(false, 5, 0, 0));  // no wait asked for
}

// A-M4: nothing is decided from a highlight being absent unless BookFusion's count header says the list is
// whole: no header (or one that is not a number: -1) and a count that differs from the list, in either
// direction, hold every create and every DELETE back.
TEST(BfhlSync, CreatesAndDeletesNeedTheExactCountHeader) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 20, 25, "jumps", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 2u);
  w.addLocal("lazy dog", 0, 35, 43);                 // a create
  w.removeLocal(w.localIndexOf("jumps"), true);      // a DELETE
  w.reconcile(false);
  ASSERT_TRUE(w.map.hasPushWork());
  for (const long count : {-1L, 1L, 3L, 5000L}) {    // the server holds 2
    const BookPush held = w.push(false, true, count);
    EXPECT_FALSE(held.listComplete) << count;
    EXPECT_EQ(held.sent, 0u) << count;
    EXPECT_EQ(w.server.size(), 2u) << count;
    EXPECT_TRUE(w.map.hasPushWork()) << count;
  }
  const BookPush done = w.push();  // total-count: 2
  EXPECT_TRUE(done.listComplete);
  EXPECT_EQ(done.sent, 2u);
  ASSERT_EQ(w.server.size(), 2u);
  EXPECT_EQ(onServer(w, "lazy dog"), 1);
  EXPECT_EQ(onServer(w, "jumps"), 0);
}

// A-M4: the same for the presence check of a delivery: a list without a usable count does not count as a
// list a paired highlight was missing from.
TEST(BfhlSync, AListWithoutItsCountIsNoEvidenceOfARemoteDeletion) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 20, 25, "jumps", "", ""});
  w.server.push_back(RemoteH{3, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile();
  w.setLocalNote(w.localIndexOf("lazy dog"), "x");  // push work, so a delivery scans the list
  w.server.erase(w.server.begin());                 // "quick brown" is not in the next lists
  const uint32_t gen = w.map.header.listGen;
  w.push(false, true, -1);
  w.push(false, true, 3);
  EXPECT_EQ(w.map.header.listGen, gen);
  EXPECT_EQ(w.entry(w.localIndexOf("quick brown")).missCount, 0u);
  w.push();
  EXPECT_EQ(w.map.header.listGen, gen + 1);
  EXPECT_EQ(w.entry(w.localIndexOf("quick brown")).missCount, 1u);
}

// R4: a note edited after a create whose reply was lost is sent as an edit of the note that POST carried,
// not merged with it.
TEST(BfhlSync, ANoteEditedAfterALostCreateIsSentNotMerged) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.setLocalNote(0, "first");
  w.push(/*loseReplies=*/true);
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].note, "first");
  w.setLocalNote(0, "second");
  const BookPush adopted = w.push();
  ASSERT_EQ(adopted.ops.size(), 1u);
  EXPECT_EQ(adopted.ops[0].result, OpResult::Adopted);
  w.push();
  EXPECT_EQ(w.server[0].note, "second");
  w.reconcile();
  EXPECT_EQ(w.last.merged, 0u);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "second");
  EXPECT_EQ(w.push().ops.size(), 0u);
}

// R4, adopted by the reconcile instead of the push.
TEST(BfhlSync, ANoteEditedAfterALostCreateIsSentWhenAListAdoptsIt) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.setLocalNote(0, "first");
  w.push(/*loseReplies=*/true);
  w.setLocalNote(0, "second");
  w.reconcile();
  EXPECT_EQ(w.last.merged, 0u);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "second");
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].note, "second");
}

// R4: removed after that edit: its own POST is still recognised and deleted.
TEST(BfhlSync, ALostCreateWithAnEditedNoteIsStillDeletedAfterItsRemoval) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.setLocalNote(0, "first");
  w.push(/*loseReplies=*/true);
  w.setLocalNote(0, "second");
  w.removeLocal(0, true);
  w.reconcile(false);
  w.push();
  EXPECT_EQ(w.server.size(), 0u);
}

// Interop F2: a note this device sent, then replaced by another device (KOReader sends its own pending
// edit), is pulled; the recovery file keeps the replaced note unless the new one still contains it.
TEST(BfhlSync, ANoteThisDeviceSentIsKeptWhenAnotherDeviceReplacesIt) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.reconcile();
  w.setLocalNote(0, "device note");
  w.push();
  ASSERT_EQ(w.find(1)->note, "device note");
  w.find(1)->note = "kindle note";
  ++w.find(1)->updated;
  w.reconcile();
  EXPECT_EQ(w.last.notesPulled, 1u);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "kindle note");
  ASSERT_EQ(w.recoveries.size(), 1u);
  EXPECT_TRUE(w.recoveries[0].replaced);
  EXPECT_EQ(w.recoveries[0].remoteId, 1u);
  EXPECT_EQ(w.recoveries[0].note, "device note");

  w.find(1)->note = "kindle note, edited again";  // a note we did not send: nothing to keep
  w.reconcile();
  EXPECT_TRUE(w.recoveries.empty());

  w.setLocalNote(0, "device reply");
  w.push();
  w.find(1)->note = "device reply and more";  // still contains ours
  w.reconcile();
  EXPECT_EQ(w.last.notesPulled, 1u);
  EXPECT_TRUE(w.recoveries.empty());
}

// Interop F2: the same for the note a create carried.
TEST(BfhlSync, TheNoteOfACreateIsKeptWhenAnotherDeviceReplacesIt) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.setLocalNote(0, "sent with the create");
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  w.server[0].note = "replaced";
  ++w.server[0].updated;
  w.reconcile();
  ASSERT_EQ(w.recoveries.size(), 1u);
  EXPECT_TRUE(w.recoveries[0].replaced);
  EXPECT_EQ(w.recoveries[0].note, "sent with the create");
}

// Interop F3: KOReader's offsets fall short by the 4-byte characters before them in the same text node.
// Highlights whose quote occurs once, just there, neither verify nor refuse the book: they are imported.
TEST(BfhlSync, OffsetsShortenedByAnEmojiDoNotRefuseTheBook) {
  // u16: "Alpha " 0-6, the emoji 6-8, " beta " 8-14, "gamma" 14-19, " " 19, "delta" 20-25.
  World w({"<p>Alpha \xF0\x9F\x98\x80 beta gamma delta.</p>"});
  w.server.push_back(RemoteH{1, 0, 13, 18, "gamma", "", ""});  // one unit short
  w.server.push_back(RemoteH{2, 0, 19, 24, "delta", "", ""});
  w.reconcile();
  EXPECT_EQ(w.last.astralShifted, 2u);
  EXPECT_EQ(w.last.failed, 0u);
  EXPECT_FALSE(w.last.editionRefused);
  EXPECT_EQ(w.last.imported, 2u);
  EXPECT_NE(w.localIndexOf("gamma"), SIZE_MAX);
  EXPECT_NE(w.localIndexOf("delta"), SIZE_MAX);
}

// Interop F3: a shift larger than the astral characters before the quote is still evidence of another copy.
TEST(BfhlSync, OffsetsShiftedBeyondTheEmojiStillCountAgainstTheFile) {
  World w({"<p>Alpha \xF0\x9F\x98\x80 beta gamma delta.</p>"});
  w.server.push_back(RemoteH{1, 0, 11, 16, "gamma", "", ""});  // three units short, one emoji
  w.server.push_back(RemoteH{2, 0, 17, 22, "delta", "", ""});
  w.reconcile();
  EXPECT_EQ(w.last.astralShifted, 0u);
  EXPECT_EQ(w.last.failed, 2u);
  EXPECT_TRUE(w.last.editionRefused);
}

// Interop F5: a clipping without a time is sent with the sync's time, so its own lost POST is still
// recognised (S2 matches added_at).
TEST(BfhlSync, AClippingWithoutATimeIsSentWithTheSyncTime) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43, /*ts=*/0);
  w.reconcile();
  EXPECT_EQ(w.last.queued, 1u);
  EXPECT_EQ(w.entry(0).addedAt, 1750000000u);
  w.push(/*loseReplies=*/true);
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].added, 1750000000u);
  w.removeLocal(0, true);
  w.reconcile();
  w.push();
  EXPECT_EQ(w.server.size(), 0u);
  EXPECT_TRUE(w.local.empty());
}

// R3: a note typed for a clipping BookFusion then cannot take (its text is not in this file) stays editable
// and is labelled as kept on the device (before: "edit it on BookFusion", yet BookFusion never had it).
// Saving a new note tries the clipping again.
TEST(BfhlSync, ANoteOnAClippingBookFusionDoesNotHaveStaysEditableOnTheDevice) {
  World w;
  w.addLocal("words that are not in this chapter", 0, UINT32_MAX, UINT32_MAX);
  MapEntry typed;  // saveClippingNote() on a clipping no sync has seen
  typed.localFp = w.fpOf(0);
  typed.state = PairState::LocalOnly;
  typed.reason = Reason::None;
  w.map.entries.push_back(typed);
  editLocalNote(w.map, w.map.entries.back(), "typed on the device");
  NoteAccess access = noteAccess(w.map, w.entry(0), 280);
  EXPECT_TRUE(access.editable);
  EXPECT_FALSE(access.deviceOnly);
  w.reconcile();
  ASSERT_EQ(w.entry(0).state, PairState::LocalOnly);
  EXPECT_EQ(w.entry(0).reason, Reason::NotFound);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "typed on the device");
  access = noteAccess(w.map, w.entry(0), 280);
  EXPECT_TRUE(access.editable);
  EXPECT_TRUE(access.deviceOnly);
  EXPECT_TRUE(w.server.empty());
  // A new note: tried again (still not in this file), the note kept.
  editLocalNote(w.map, w.map.entries[static_cast<size_t>(w.entryFor(0))], "typed again");
  EXPECT_EQ(w.entry(0).reason, Reason::None);
  w.reconcile();
  EXPECT_EQ(w.entry(0).reason, Reason::NotFound);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "typed again");
}

// R3: a create BookFusion refused is tried again when its note is edited.
TEST(BfhlSync, EditingTheNoteOfARefusedClippingTriesItAgain) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  MapEntry& e = w.map.entries[static_cast<size_t>(w.entryFor(0))];
  ASSERT_EQ(e.state, PairState::Creating);
  e.state = PairState::LocalOnly;  // as applyPush() leaves a 4xx create
  e.reason = Reason::Rejected;
  w.map.dropPayload(e);
  EXPECT_TRUE(noteAccess(w.map, w.entry(0), 280).deviceOnly);
  w.reconcile();
  EXPECT_EQ(w.last.queued, 0u);  // a refused create is not retried by itself
  editLocalNote(w.map, w.map.entries[static_cast<size_t>(w.entryFor(0))], "why it matters");
  w.reconcile();
  EXPECT_EQ(w.last.queued, 1u);
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].note, "why it matters");
}

// R5: a note longer than the editor shows is edited on BookFusion; one that fits stays editable.
TEST(BfhlSync, ANoteLongerThanTheEditorShowsIsReadOnly) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", std::string(280, 'a'), ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", std::string(281, 'b'), ""});
  w.server.push_back(RemoteH{3, 0, 20, 25, "jumps", "two\nlines", ""});
  w.reconcile();
  EXPECT_TRUE(noteAccess(w.map, w.entry(w.localIndexOf("quick brown")), 280).editable);
  EXPECT_FALSE(noteAccess(w.map, w.entry(w.localIndexOf("lazy dog")), 280).editable);
  EXPECT_FALSE(noteAccess(w.map, w.entry(w.localIndexOf("jumps")), 280).editable);
  EXPECT_FALSE(noteAccess(w.map, w.entry(w.localIndexOf("lazy dog")), 280).deviceOnly);
}

// ---- Notes and highlights are never lost (review 2026-12-20, task 3) ---------------------------------------

// B-C4: a create that landed (reply lost) whose clipping then went missing WITHOUT a deletion record (the
// book file was moved, the record was not written): nothing proves the user deleted it, so BookFusion keeps
// the highlight and the clipping comes back.
TEST(BfhlSync, ALandedCreateIsNotDeletedWithoutADeletionRecordOnExit) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.push(/*loseReplies=*/true);  // the POST landed, the reply did not
  ASSERT_EQ(w.server.size(), 1u);
  w.removeLocal(0, /*withEvidence=*/false);
  w.reconcile(false);  // the exit refresh: no list
  const BookPush p = w.push();
  for (const Op& op : p.ops) {
    EXPECT_NE(op.kind, OpKind::AdoptDelete);
    EXPECT_NE(op.kind, OpKind::Delete);
  }
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(p.sent, 0u);  // adopted from the list: no second POST either
  w.reconcile();          // the next open restores the clipping ("no record means restore")
  EXPECT_EQ(w.last.restored, 1u);
  EXPECT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.push().ops.size(), 0u);
  EXPECT_EQ(w.server.size(), 1u);
}

TEST(BfhlSync, ALandedCreateIsNotDeletedWithoutADeletionRecordOnOpen) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.push(/*loseReplies=*/true);
  ASSERT_EQ(w.server.size(), 1u);
  w.removeLocal(0, /*withEvidence=*/false);
  w.reconcile();  // with a list
  EXPECT_EQ(w.last.restored, 1u);
  ASSERT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.local[0].text, "lazy dog");
  EXPECT_EQ(w.push().ops.size(), 0u);
  ASSERT_EQ(w.server.size(), 1u);
  w.reconcile();  // stable afterwards
  EXPECT_EQ(w.last.imported + w.last.restored + w.last.removed, 0u);
  EXPECT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.server.size(), 1u);
}

// ... and its note typed on the device survives the restore.
TEST(BfhlSync, ALandedCreateRestoredWithoutARecordKeepsItsNote) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.setLocalNote(0, "typed on the device");
  w.push(/*loseReplies=*/true);
  w.removeLocal(0, /*withEvidence=*/false);
  w.reconcile();
  ASSERT_EQ(w.local.size(), 1u);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "typed on the device");
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].note, "typed on the device");
}

// The deletion record is consumed by the exit refresh; the mark it left still deletes at the next open.
TEST(BfhlSync, ALandedCreateWithADeletionRecordIsStillDeletedAfterTheRecordWasConsumed) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.push(/*loseReplies=*/true);
  w.removeLocal(0, /*withEvidence=*/true);
  w.reconcile(false);  // consumes the record
  ASSERT_TRUE(w.evidence.empty());
  w.reconcile();  // adopts it as "deleted here"
  EXPECT_EQ(w.last.restored + w.last.imported, 0u);
  w.push();
  EXPECT_TRUE(w.server.empty());
  EXPECT_TRUE(w.local.empty());
}

// B-H5: a note edit BookFusion refused (4xx) stays on the device. It used to become the "agreed" note, so the
// next list looked like an edit on BookFusion and pulled the old note back over it.
TEST(BfhlSync, ARejectedNoteEditIsNotUndoneByTheNextList) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "base", ""});
  w.reconcile();
  w.setLocalNote(0, "edited here");
  w.rejectPatches = true;
  const BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].result, OpResult::Rejected);
  EXPECT_EQ(w.server[0].note, "base");
  EXPECT_FALSE(w.map.hasPushWork());  // not sent again by every exit or sleep
  EXPECT_EQ(w.push().ops.size(), 0u);
  for (int round = 0; round < 2; ++round) {
    w.reconcile();
    EXPECT_EQ(w.last.notesPulled, 0u);
    EXPECT_EQ(w.map.noteOf(w.entry(0)), "edited here");
    EXPECT_EQ(w.push().ops.size(), 0u);
  }
  EXPECT_TRUE(w.recoveries.empty());
  EXPECT_TRUE(noteAccess(w.map, w.entry(0), 280).editable);  // the user can still change it
  // A new edit is tried again.
  w.rejectPatches = false;
  EXPECT_TRUE(editLocalNote(w.map, w.map.entries[static_cast<size_t>(w.entryFor(0))], "edited again"));
  EXPECT_TRUE(w.map.hasPushWork());
  w.push();
  EXPECT_EQ(w.server[0].note, "edited again");
  w.reconcile();
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "edited again");
  EXPECT_FALSE(w.map.hasPushWork());
}

// ... and when the note also changes on BookFusion afterwards, both are kept (merged), nothing is dropped.
TEST(BfhlSync, ARejectedNoteEditIsMergedWithALaterEditOnBookFusion) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "base", ""});
  w.reconcile();
  w.setLocalNote(0, "edited here");
  w.rejectPatches = true;
  w.push();
  w.rejectPatches = false;
  w.server[0].note = "edited there";
  ++w.server[0].updated;
  w.reconcile();
  EXPECT_EQ(w.last.merged, 1u);
  EXPECT_EQ(w.last.notesPulled, 0u);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "edited here\n[BookFusion] edited there");
  w.push();
  EXPECT_EQ(w.server[0].note, "edited here\n[BookFusion] edited there");
}

// A note edited again while the refused PATCH was in flight is not held back by that refusal.
TEST(BfhlSync, ANoteEditedDuringARejectedPatchIsStillSent) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "base", ""});
  w.reconcile();
  w.setLocalNote(0, "first try");
  BookPush p;
  ASSERT_EQ(buildPush(w.map, kBook, p), 1u);
  w.setLocalNote(0, "second try");  // typed while the job runs
  p.ops[0].result = OpResult::Rejected;
  applyPush(w.map, p, false);
  EXPECT_TRUE(w.map.hasPushWork());
  w.push();
  EXPECT_EQ(w.server[0].note, "second try");
}

// B-H5: both sides edited a note and the merge does not fit: the long note stays on BookFusion, the short one
// on the device. The device must not offer to edit it: the next edit would be sent over the long note.
TEST(BfhlSync, ANoteInConflictIsReadOnlyAndNeverOverwritesBookFusion) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "base", ""});
  w.reconcile();
  w.setLocalNote(0, "short note typed here");
  const std::string longNote(4090, 'p');  // fits BookFusion, but not together with the local one
  w.server[0].note = longNote;
  ++w.server[0].updated;
  w.reconcile();
  ASSERT_EQ(w.last.noteConflicts, 1u);
  ASSERT_TRUE(w.entry(0).has(kFlagNoteConflict));
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "short note typed here");
  EXPECT_FALSE(noteAccess(w.map, w.entry(0), 280).editable);
  // Even a save that slips through (the editor was open during the sync) changes nothing.
  EXPECT_FALSE(editLocalNote(w.map, w.map.entries[static_cast<size_t>(w.entryFor(0))], "oops"));
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "short note typed here");
  EXPECT_FALSE(w.map.hasPushWork());
  EXPECT_EQ(w.push().ops.size(), 0u);
  w.reconcile();
  w.push();
  EXPECT_EQ(w.server[0].note, longNote);
  EXPECT_EQ(w.map.noteOf(w.entry(0)), "short note typed here");
  // Shortened on BookFusion: the two merge, and the device may edit again once that was sent.
  w.server[0].note = "shortened there";
  ++w.server[0].updated;
  w.reconcile();
  EXPECT_EQ(w.last.merged, 1u);
  EXPECT_FALSE(w.entry(0).has(kFlagNoteConflict));
  w.push();
  EXPECT_EQ(w.server[0].note, "short note typed here\n[BookFusion] shortened there");
}

// Review finding (2026-12-20, second pass): the conflict mark ends when both sides hold the same note again,
// not only when a pull or a merge replaces the device note. Otherwise the note stays read-only for good.
TEST(BfhlSync, ANoteConflictEndsWhenBookFusionTakesTheDeviceNote) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "base", ""});
  w.reconcile();
  w.setLocalNote(0, "short note typed here");
  w.server[0].note = std::string(4090, 'p');
  ++w.server[0].updated;
  w.reconcile();
  ASSERT_TRUE(w.entry(0).has(kFlagNoteConflict));
  ASSERT_FALSE(noteAccess(w.map, w.entry(0), 280).editable);
  // Settled on BookFusion with the very text the device holds.
  w.server[0].note = "short note typed here";
  ++w.server[0].updated;
  w.reconcile();
  EXPECT_FALSE(w.entry(0).has(kFlagNoteConflict));
  EXPECT_TRUE(noteAccess(w.map, w.entry(0), 280).editable);
  EXPECT_FALSE(w.map.hasPushWork());
  // The next edit on the device is an ordinary one.
  w.setLocalNote(0, "edited after the conflict");
  w.push();
  EXPECT_EQ(w.server[0].note, "edited after the conflict");
}

// The same when the highlight in conflict is deleted on BookFusion: the device note wins, the highlight is
// created again with it, and nothing is left to settle.
TEST(BfhlSync, ANoteConflictEndsWhenTheHighlightIsCreatedAgainWithTheDeviceNote) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "base", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});  // keeps the list from looking suspicious
  w.reconcile();
  w.setLocalNote(0, "short note typed here");
  w.server[0].note = std::string(4090, 'p');
  ++w.server[0].updated;
  w.reconcile();
  ASSERT_TRUE(w.entry(0).has(kFlagNoteConflict));
  w.server.erase(w.server.begin());
  w.reconcile();
  w.reconcile();       // the second list without it: the edit wins
  w.reconcile(false);  // anchors the create
  w.push();
  w.reconcile();
  ASSERT_EQ(w.server.size(), 2u);
  EXPECT_EQ(w.server[1].note, "short note typed here");
  EXPECT_EQ(w.entry(0).state, PairState::Paired);
  EXPECT_FALSE(w.entry(0).has(kFlagNoteConflict));
  EXPECT_TRUE(noteAccess(w.map, w.entry(0), 280).editable);
  EXPECT_FALSE(w.map.hasPushWork());
}

// B-H5: a deletion made on the device that has not reached BookFusion yet. One list without the highlight
// (an empty or stale reply) used to forget the deletion; the next good list then brought the highlight back.
TEST(BfhlSync, OneEmptyListDoesNotCancelAPendingDeleteAtOpen) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile();
  ASSERT_EQ(w.local.size(), 2u);
  w.removeLocal(w.localIndexOf("quick brown"), /*withEvidence=*/true);
  w.reconcile(false);  // the exit refresh queues the DELETE; its delivery never runs
  ASSERT_TRUE(w.map.hasPushWork());
  const std::vector<RemoteH> real = w.server;
  w.server.clear();  // one empty reply
  w.reconcile();
  EXPECT_TRUE(w.map.hasPushWork());  // the deletion is still pending
  w.server = real;
  w.reconcile();
  EXPECT_EQ(w.last.imported + w.last.restored, 0u);  // the deleted highlight does not come back
  EXPECT_EQ(w.local.size(), 1u);
  w.push();
  ASSERT_EQ(w.server.size(), 1u);  // ... and is deleted on BookFusion
  EXPECT_EQ(w.server[0].id, 2u);
}

TEST(BfhlSync, OneEmptyListDoesNotCancelAPendingDeleteInADelivery) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile();
  w.removeLocal(w.localIndexOf("quick brown"), /*withEvidence=*/true);
  w.reconcile(false);
  const std::vector<RemoteH> real = w.server;
  w.server.clear();
  const BookPush p = w.push();  // the exit delivery gets an empty list
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].kind, OpKind::Delete);
  EXPECT_EQ(p.ops[0].result, OpResult::Gone);
  EXPECT_TRUE(w.map.hasPushWork());
  w.server = real;
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].id, 2u);
  w.reconcile();
  EXPECT_EQ(w.last.imported + w.last.restored, 0u);
  EXPECT_EQ(w.local.size(), 1u);
}

// A highlight really gone on BookFusion too: the second complete list without it settles the deletion (no
// delivery repeats for ever).
TEST(BfhlSync, APendingDeleteIsDroppedAfterTwoListsWithoutTheHighlight) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile();
  w.removeLocal(w.localIndexOf("quick brown"), true);
  w.reconcile(false);
  w.server.erase(w.server.begin());  // deleted on the phone as well
  w.push();
  EXPECT_TRUE(w.map.hasPushWork());
  w.push();
  EXPECT_FALSE(w.map.hasPushWork());
  EXPECT_EQ(w.map.findRemote(1), -1);
  EXPECT_EQ(w.server.size(), 1u);
  // The same through two opens.
  World v;
  v.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  v.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  v.reconcile();
  v.removeLocal(v.localIndexOf("quick brown"), true);
  v.reconcile(false);
  v.server.erase(v.server.begin());
  v.reconcile();
  EXPECT_TRUE(v.map.hasPushWork());
  v.reconcile();
  EXPECT_FALSE(v.map.hasPushWork());
  EXPECT_EQ(v.map.findRemote(1), -1);
  EXPECT_EQ(v.local.size(), 1u);
}

// S4 still holds: the list of one job counts once, whether the push or the reader reads it.
TEST(BfhlSync, OneJobCountsOnceForAPendingDelete) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile();
  w.removeLocal(w.localIndexOf("quick brown"), true);
  w.reconcile(false);
  const std::vector<RemoteH> real = w.server;
  w.server.clear();
  w.push(false, /*presence=*/false);  // the open follow-up: the reader reconciles the same list next
  w.reconcile();
  EXPECT_TRUE(w.map.hasPushWork());
  w.server = real;
  w.push();
  ASSERT_EQ(w.server.size(), 1u);
  EXPECT_EQ(w.server[0].id, 2u);
}

// The same for a create that landed and was then deleted here: one list without it does not drop the
// deletion (the highlight would be imported back by the next good list).
TEST(BfhlSync, OneEmptyListDoesNotCancelTheDeleteOfALandedCreate) {
  World w;
  w.addLocal("lazy dog", 0, 35, 43);
  w.reconcile();
  w.push(/*loseReplies=*/true);
  ASSERT_EQ(w.server.size(), 1u);
  w.removeLocal(0, true);
  w.reconcile(false);
  const std::vector<RemoteH> real = w.server;
  w.server.clear();
  const BookPush p = w.push();
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].result, OpResult::Dropped);
  EXPECT_TRUE(w.map.hasPushWork());
  w.server = real;
  w.push();
  EXPECT_TRUE(w.server.empty());
  w.reconcile();
  EXPECT_TRUE(w.local.empty());
  // Never landed after all: two lists without it end the wait.
  World v;
  v.addLocal("lazy dog", 0, 35, 43);
  v.reconcile();
  v.push(/*loseReplies=*/true);
  v.removeLocal(0, true);
  v.reconcile(false);
  v.server.clear();
  v.push();
  EXPECT_TRUE(v.map.hasPushWork());
  v.push();
  EXPECT_FALSE(v.map.hasPushWork());
  EXPECT_TRUE(v.map.entries.empty());
}

// A DELETE BookFusion answers with 404 is proof: the pair goes at once.
TEST(BfhlSync, ADeleteAnsweredWith404SettlesAtOnce) {
  World w;
  w.server.push_back(RemoteH{1, 0, 4, 15, "quick brown", "", ""});
  w.server.push_back(RemoteH{2, 0, 35, 43, "lazy dog", "", ""});
  w.reconcile();
  w.removeLocal(w.localIndexOf("quick brown"), true);
  w.reconcile(false);
  BookPush p;
  ASSERT_EQ(buildPush(w.map, kBook, p), 1u);
  p.scanned = true;
  p.listComplete = true;
  p.ops[0].present = true;  // the list had it; it went between the list and the DELETE
  p.ops[0].result = OpResult::Gone;
  applyPush(w.map, p, false);
  EXPECT_FALSE(w.map.hasPushWork());
  EXPECT_EQ(w.map.findRemote(1), -1);
}

// Review B-L14: the sync.log line of a delivery was cut short in a 64-byte buffer once the counts grew.
TEST(BfhlPushLog, LongestDecisionLineFitsUncut) {
  PushCounts counts;
  counts.created = counts.adopted = counts.patched = counts.deleted = 65535;
  counts.skipped = counts.rejected = counts.failed = counts.pending = 65535;
  char line[kPushDecisionSize];
  const int needed = formatPushDecision(line, sizeof(line), counts, true);
  ASSERT_GT(needed, 0);
  EXPECT_LT(static_cast<size_t>(needed), sizeof(line));
  EXPECT_STREQ(line, "hl:push c65535 a65535 p65535 d65535 s65535 x65535 f65535 w65535 partial");
}

// The longest line there is: a list over the device's limits is named instead of "partial".
TEST(BfhlPushLog, LongestListTooLargeLineFitsUncut) {
  PushCounts counts;
  counts.created = counts.adopted = counts.patched = counts.deleted = 65535;
  counts.skipped = counts.rejected = counts.failed = counts.pending = 65535;
  char line[kPushDecisionSize];
  const int needed = formatPushDecision(line, sizeof(line), counts, true, true);
  ASSERT_GT(needed, 0);
  EXPECT_LT(static_cast<size_t>(needed), sizeof(line));
  EXPECT_STREQ(line, "hl:push c65535 a65535 p65535 d65535 s65535 x65535 f65535 w65535 list_too_large");
}

TEST(BfhlPushLog, DecisionLineNamesEachCountOnce) {
  PushCounts counts;
  counts.created = 1;
  counts.adopted = 2;
  counts.patched = 3;
  counts.deleted = 4;
  counts.skipped = 5;
  counts.rejected = 6;
  counts.failed = 7;
  counts.pending = 8;
  char line[kPushDecisionSize];
  formatPushDecision(line, sizeof(line), counts, false);
  EXPECT_STREQ(line, "hl:push c1 a2 p3 d4 s5 x6 f7 w8");
}
