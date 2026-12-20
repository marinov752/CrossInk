#include "BookFusionHighlights.h"

#if CROSSINK_BOOKFUSION

#include <Arduino.h>
#include <ArduinoJson.h>
#include <BfhlList.h>
#include <BfhlMap.h>
#include <BfhlText.h>
#include <BookFusionBookState.h>
#include <BookFusionEpubSource.h>
#include <BookFusionSidecar.h>
#include <BookFusionStore.h>
#include <Epub.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <TrustedTime.h>
#include <Utf8.h>

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "BookFusionClippingNotes.h"
#include "BookFusionHighlightsIo.h"
#include "BookFusionSyncLog.h"
#include "BookFusionSyncService.h"
#include "BookFusionSyncWorker.h"
#include "ClippingStore.h"
#include "clippings/ClippingIdentity.h"
#include "sync/SyncFiles.h"

namespace bookfusion {
namespace hlsync {
namespace {

constexpr const char* TAG = "BFHL";
constexpr uint32_t kMaxMapBytes = 2 * 1024 * 1024;
constexpr size_t kMaxEvidenceBytes = 16 * 1024;
constexpr size_t kEvidenceBytes = 16;
constexpr char kJobName[] = "highlights";
constexpr int kMaxAsideCopies = 4;  // b<id>.map.bad, .bad1 ... .bad3: copies of a damaged map kept per book

void logLine(uint64_t bookId, int http, const char* decision);

uint32_t nowEpoch() {
  const int64_t now = trustedtime::trustedNow();
  return now > 0 && now < INT64_C(0xFFFFFFFF) ? static_cast<uint32_t>(now) : 0;
}

// ---- state files ----------------------------------------------------------------------------------

// One copy of a map (the file, its backup or its temp file) read from start to end: could it be read, and if
// so, does its checksum hold (hl::StoredCopy).
hl::StoredCopy readCopy(const std::string& path) {
  if (!Storage.exists(path.c_str())) return hl::StoredCopy::Absent;
  io::FileSource source;
  if (!source.open(path)) return hl::StoredCopy::Unreadable;
  const hl::StoredCopy copy = hl::checkStoredCopy(source, source.size(), &SyncFiles::crc);
  source.close();
  return copy;
}

// Reads b<bookId>.map. `map` is empty unless Loaded. The result tells a file that is not there from one that
// could not be read now (Unavailable: the file may be fine), one that is damaged and one a later firmware
// wrote (hl::MapFile); only the first may be replaced by a new map.
hl::MapFile loadMap(const uint64_t bookId, hl::Map& map) {
  map.clear();
  const std::string path = io::statePath(bookId, "map");
  SyncFiles::Reader reader(path.c_str());
  bool missing = false;
  if (reader.open(&missing) == SyncFiles::Reader::Source::None) {
    if (missing) return hl::MapFile::Missing;
    // SyncFiles fails the same way for a file it could not open, a read that came back short and a wrong
    // checksum. Only the last is damage (the file would be moved aside and the book would start over), so
    // each copy is read once more here: a read error leaves the map where it is.
    reader.close();
    const hl::MapFile file = hl::unopenedMapFile(readCopy(path), readCopy(path + ".bak"), readCopy(path + ".tmp"));
    if (file == hl::MapFile::Unavailable) LOG_ERR(TAG, "Highlight map of book %" PRIu64 ": read error", bookId);
    return file;
  }
  uint32_t length = 0;
  if (!reader.pod(length)) return reader.atEnd() ? hl::MapFile::Damaged : hl::MapFile::Unavailable;
  if (length == 0 || length > kMaxMapBytes) return hl::MapFile::Damaged;
  // From here the checksum of the file held: a failure to bring it into memory says nothing about the file.
  auto blob = makeUniqueNoThrow<uint8_t[]>(length);
  if (!blob || !reader.read(blob.get(), length)) return hl::MapFile::Unavailable;
  switch (map.read(blob.get(), length)) {
    case hl::MapDecode::Ok:
      return hl::MapFile::Loaded;
    case hl::MapDecode::Unsupported:
      return hl::MapFile::Unsupported;
    case hl::MapDecode::Corrupt:
      break;
  }
  map.clear();
  return hl::MapFile::Damaged;
}

// Moves a damaged map, with its backup and temp file, out of the way under the first free ".bad" name, so no
// later save rotates it out (SyncFiles keeps one backup: the second save would delete it). The bytes stay on
// the SD card for recovery. True when no file of the map is left in place.
bool setMapAside(const uint64_t bookId) {
  const std::string path = io::statePath(bookId, "map");
  static const char* const kParts[] = {"", ".bak", ".tmp"};
  char suffix[8] = {};
  bool found = false;
  for (int n = 0; n < kMaxAsideCopies && !found; ++n) {
    if (n == 0) {
      snprintf(suffix, sizeof(suffix), ".bad");
    } else {
      snprintf(suffix, sizeof(suffix), ".bad%d", n);
    }
    found = true;
    for (const char* part : kParts) found = found && !Storage.exists((path + part + suffix).c_str());
  }
  if (!found) {
    LOG_ERR(TAG, "Damaged highlight map of book %" PRIu64 " stays in place: no free name", bookId);
    return false;
  }
  bool ok = true;
  for (const char* part : kParts) {
    const std::string from = path + part;
    if (!Storage.exists(from.c_str())) continue;
    ok = Storage.rename(from.c_str(), (from + suffix).c_str()) && ok;
  }
  LOG_ERR(TAG, "Damaged highlight map of book %" PRIu64 " %s as b%" PRIu64 ".map%s", bookId,
          ok ? "kept aside" : "NOT fully moved aside", bookId, suffix);
  return ok;
}

bool saveMap(const uint64_t bookId, const hl::Map& map) {
  std::string blob;
  if (!map.encode(blob)) return false;
  Storage.mkdir(kDir);
  const std::string path = io::statePath(bookId, "map");
  SyncFiles::Writer writer(path.c_str());
  const uint32_t length = static_cast<uint32_t>(blob.size());
  const bool ok = writer.open() && writer.pod(length) && writer.write(blob.data(), blob.size()) && writer.commit();
  if (!ok) LOG_ERR(TAG, "Highlight map not saved: %" PRIu64, bookId);
  return ok;
}

// What the file was when a map was opened: the baseline of the M3 check in commit().
struct MapOrigin {
  hl::MapFile file = hl::MapFile::Unavailable;
  uint32_t generation = 0;
  int64_t accountId = 0;
};

// The map of `bookId` for the signed-in account. True: `map` may be used and saved. A new map is begun only
// when there is no file, or the file is another account's (without pairs nothing can be deleted, and imports
// and natives are re-paired by key and anchors). False: the map cannot be read; the caller reads nothing from
// it and writes nothing (notes typed on the device, pending deletions and the pairs exist only in this file,
// and an empty map saved over it would lose them). A damaged file is moved aside as b<id>.map.bad first, so
// the NEXT open finds no file and starts over while the bytes stay on the card; a file that could not be read
// just now, or one a later firmware wrote, is left exactly where it is.
bool openMap(const uint64_t bookId, hl::Map& map, MapOrigin* origin = nullptr) {
  const int64_t account = BOOKFUSION_STORE.getAccountId();
  hl::MapFile file = loadMap(bookId, map);
  hl::MapOpen open = hl::mapOpenPolicy(file, map.header, account, bookId);
  if (open == hl::MapOpen::SetAside) {
    // Read once more before the file is renamed: a single bad read is not damage.
    file = loadMap(bookId, map);
    open = hl::mapOpenPolicy(file, map.header, account, bookId);
    if (open == hl::MapOpen::SetAside) {
      logLine(bookId, 0, setMapAside(bookId) ? "hl:map_set_aside" : "hl:map_set_aside_failed");
      open = hl::MapOpen::Refuse;
    }
  }
  if (origin) {
    origin->file = file;
    origin->generation = file == hl::MapFile::Loaded ? map.header.generation : 0;
    origin->accountId = file == hl::MapFile::Loaded ? map.header.accountId : 0;
  }
  switch (open) {
    case hl::MapOpen::Use:
      return true;
    case hl::MapOpen::StartOver:
      if (file != hl::MapFile::Missing) LOG_INF(TAG, "Highlight map of book %" PRIu64 " starts over", bookId);
      map.clear();
      map.header.accountId = account;
      map.header.bookId = bookId;
      return true;
    case hl::MapOpen::SetAside:
    case hl::MapOpen::Refuse:
      break;
  }
  LOG_ERR(TAG, "Highlight map of book %" PRIu64 " not readable (%d): left as it is", bookId, static_cast<int>(file));
  map.clear();
  return false;
}

// ---- pending.bin (the books with work to send; rules in BfhlMap.h) -------------------------------------------

enum class PendingFile : uint8_t { Ok, Missing, Unreadable };

// Set when the list on SD may miss a book (a write failed): the next read rebuilds it from the maps.
bool& pendingStale() {
  static bool stale = false;
  return stale;
}

PendingFile loadPending(std::vector<uint64_t>& out) {
  out.clear();
  const std::string path = io::pendingPath();
  SyncFiles::Reader reader(path.c_str());
  bool missing = false;
  if (reader.open(&missing) == SyncFiles::Reader::Source::None) {
    return missing ? PendingFile::Missing : PendingFile::Unreadable;
  }
  uint8_t head[2] = {};
  if (!reader.read(head, sizeof(head))) return PendingFile::Unreadable;
  const size_t count = static_cast<size_t>(head[0]) | (static_cast<size_t>(head[1]) << 8);
  if (count > hl::kMaxPendingBooks) return PendingFile::Unreadable;
  std::string payload(2 + count * 8, '\0');
  payload[0] = static_cast<char>(head[0]);
  payload[1] = static_cast<char>(head[1]);
  if (count != 0 && !reader.read(&payload[2], count * 8)) return PendingFile::Unreadable;
  if (!reader.atEnd()) return PendingFile::Unreadable;
  return hl::decodePending(reinterpret_cast<const uint8_t*>(payload.data()), payload.size(), out)
             ? PendingFile::Ok
             : PendingFile::Unreadable;
}

bool writePending(const std::vector<uint64_t>& ids) {
  const std::string path = io::pendingPath();
  if (ids.empty()) {
    SyncFiles::removeAll(path.c_str());
    return true;
  }
  std::string payload;
  hl::encodePending(ids, payload);
  Storage.mkdir(kDir);
  SyncFiles::Writer writer(path.c_str());
  const bool ok = writer.open() && writer.write(payload.data(), payload.size()) && writer.commit();
  if (!ok) LOG_ERR(TAG, "pending.bin not saved");
  return ok;
}

// A-M3: the list rebuilt from the b<id>.map files: this account's maps that have work to send, and maps that
// could not be read just now (their delivery finds out). Nothing is renamed or written here. False when the
// directory could not be listed to its end (a partial list would drop books).
bool rebuildPending(std::vector<uint64_t>& out) {
  out.clear();
  if (!Storage.exists(kDir)) return true;
  std::vector<uint64_t> books;
  {
    HalFile directory = Storage.open(kDir);
    if (!directory || !directory.isDirectory()) {
      directory.close();
      return false;
    }
    char name[40];  // "b<20 digits>.map" is 25 bytes; longer names are not maps
    for (HalFile entry = directory.openNextFile(); entry; entry = directory.openNextFile()) {
      const bool isFile = !entry.isDirectory();
      const size_t length = entry.getName(name, sizeof(name));
      entry.close();
      uint64_t id = 0;
      if (!isFile || length == 0 || length >= sizeof(name) || !hl::mapFileBookId(name, id)) continue;
      if (books.size() < hl::kMaxPendingBooks) books.push_back(id);
    }
    const bool complete = !directory.allocationFailed() && !directory.iterationFailed();
    directory.close();
    if (!complete) return false;
  }
  const int64_t account = BOOKFUSION_STORE.getAccountId();
  hl::Map map;
  for (const uint64_t id : books) {
    const hl::MapFile file = loadMap(id, map);
    const bool work = file == hl::MapFile::Loaded && map.header.accountId == account && map.header.bookId == id &&
                      map.hasPushWork();
    if (work || file == hl::MapFile::Unavailable) hl::pendingAdd(out, id);
  }
  map.clear();
  LOG_INF(TAG, "pending.bin rebuilt from %u maps: %u with work", static_cast<unsigned>(books.size()),
          static_cast<unsigned>(out.size()));
  return true;
}

// The books with work to send. A list that cannot be read, or one a failed write left behind, is rebuilt from
// the maps and written back; it is never read as "nothing to send".
void readPending(std::vector<uint64_t>& out) {
  const PendingFile file = loadPending(out);
  if (file != PendingFile::Unreadable && !pendingStale()) return;
  std::vector<uint64_t> rebuilt;
  if (!rebuildPending(rebuilt)) {
    LOG_ERR(TAG, "pending.bin not readable and not rebuilt (the directory could not be listed)");
    return;  // what was read (maybe nothing) stands for now; the next read tries again
  }
  logLine(0, 0, file == PendingFile::Unreadable ? "hl:pending_rebuilt:unreadable" : "hl:pending_rebuilt:stale");
  out = rebuilt;
  pendingStale() = !writePending(out);
}

// Lists or unlists a book. False when the list on SD could not be updated (then it is rebuilt at the next read).
bool setPending(const uint64_t bookId, const bool pending) {
  std::vector<uint64_t> ids;
  readPending(ids);
  const bool changed = pending ? hl::pendingAdd(ids, bookId) : hl::pendingRemove(ids, bookId);
  if (!changed) return true;
  if (writePending(ids)) return true;
  pendingStale() = true;
  return false;
}

// After a delivery: a book that still has work goes to the back (a book whose ops keep failing does not starve
// the others), one that has none leaves. One write, so the book is never off the list in between.
void settlePending(const uint64_t bookId, const bool stillHasWork) {
  std::vector<uint64_t> ids;
  readPending(ids);
  const bool changed = stillHasWork ? hl::pendingToBack(ids, bookId) : hl::pendingRemove(ids, bookId);
  if (changed && !writePending(ids)) pendingStale() = true;
}

// B-M4: "not before" after a 429 / 503. Two clocks: unix seconds in busy.bin (holds across a sleep, needs a
// trusted clock) and millis() in RAM (holds without a clock, until the device sleeps).
struct BusyState {
  bool loaded = false;
  uint32_t notBefore = 0;  // unix seconds, 0: none
  bool ramSet = false;
  unsigned long ramUntilMs = 0;
};
BusyState& busyState() {
  static BusyState state;
  return state;
}

void loadBusy(BusyState& state) {
  if (state.loaded) return;
  state.loaded = true;
  const std::string path = io::busyPath();
  SyncFiles::Reader reader(path.c_str());
  uint32_t value = 0;
  if (reader.open() != SyncFiles::Reader::Source::None && reader.pod(value)) state.notBefore = value;
}

void setServerBusy(const uint32_t seconds) {
  BusyState& state = busyState();
  state.loaded = true;
  state.ramSet = true;
  state.ramUntilMs = millis() + static_cast<unsigned long>(seconds) * 1000UL;
  const uint32_t now = nowEpoch();
  if (now == 0) return;  // no clock: the RAM deadline is all there is
  state.notBefore = now + seconds;
  Storage.mkdir(kDir);
  const std::string path = io::busyPath();
  SyncFiles::Writer writer(path.c_str());
  if (!writer.open() || !writer.pod(state.notBefore) || !writer.commit()) LOG_ERR(TAG, "busy.bin not saved");
}

// BookFusion answered a later sync (hl::serverBusyOver): the wait is forgotten, with its file.
void clearServerBusy() {
  BusyState& state = busyState();
  loadBusy(state);
  if (!state.ramSet && state.notBefore == 0) return;
  state.ramSet = false;
  state.notBefore = 0;
  SyncFiles::removeAll(io::busyPath().c_str());
  logLine(0, 0, "hl:server_busy_over");
}

// Deletion evidence: 16-byte records appended by the ClippingStore hooks (zeroed records are consumed
// ones). Returns the bytes read so a commit consumes only those (a deletion made during a sliced reconcile
// is kept).
size_t readEvidence(const uint64_t bookId, std::vector<uint64_t>& out) {
  out.clear();
  const std::string path = io::statePath(bookId, "rm");
  if (!Storage.exists(path.c_str())) return 0;
  HalFile file;
  if (!Storage.openFileForRead(TAG, path, file)) return 0;
  uint8_t record[kEvidenceBytes];
  size_t bytes = 0;
  while (file.read(record, sizeof(record)) == static_cast<int>(sizeof(record))) {
    bytes += sizeof(record);
    hl::Evidence evidence;
    if (hl::decodeEvidence(record, evidence)) out.push_back(evidence.fp);
  }
  file.close();
  return bytes;
}

// S10: consumed records are zeroed in place (no remove-and-rewrite window in which a crash loses the
// evidence of later deletions); the file goes once everything in it was consumed.
void consumeEvidence(const uint64_t bookId, const size_t bytes) {
  const std::string path = io::statePath(bookId, "rm");
  if (bytes == 0 || !Storage.exists(path.c_str())) return;
  HalFile file = Storage.open(path.c_str(), O_RDWR);
  if (!file) {
    LOG_ERR(TAG, "Deletion evidence not consumed");
    return;
  }
  const size_t size = file.size();
  if (size <= bytes) {
    file.close();
    Storage.remove(path.c_str());
    return;
  }
  static const uint8_t kZero[kEvidenceBytes] = {};
  bool ok = file.seek(0);
  for (size_t at = 0; ok && at + kEvidenceBytes <= bytes; at += kEvidenceBytes) {
    ok = file.write(kZero, sizeof(kZero)) == sizeof(kZero);
  }
  if (ok) file.sync();
  file.close();
  if (!ok) LOG_ERR(TAG, "Deletion evidence not consumed");
}

// Linked book with a highlight map: the only books whose deletions need evidence.
bool evidenceBook(const std::string& bookPath, uint64_t& bookId) {
  bookId = 0;
  if (bookPath.empty()) return false;
  sidecar::Info info;
  if (sidecar::read(bookPath.c_str(), info) != sidecar::ReadStatus::Linked) return false;
  if (!Storage.exists(io::statePath(info.bookId, "map").c_str())) return false;
  bookId = info.bookId;
  return true;
}

// Makes room for a line of `lineSize` bytes (kRecoveryMaxBytes). A rotation that fails only costs the cap:
// the line is still appended to the file as it is.
void rotateRecovery(const size_t lineSize) {
  HalFile current = Storage.open(kRecoveryFile, O_RDONLY);
  if (!current) return;
  const size_t size = current.size();
  current.close();
  if (size == 0 || size + lineSize <= kRecoveryMaxBytes) return;
  if (Storage.exists(kRecoveryOldFile) && !Storage.remove(kRecoveryOldFile)) {
    LOG_ERR(TAG, "Older recovery file not removed");
    return;
  }
  if (!Storage.rename(kRecoveryFile, kRecoveryOldFile)) {
    LOG_ERR(TAG, "Recovery file not rotated");
    return;
  }
  LOG_INF(TAG, "Recovery file rotated at %u bytes", static_cast<unsigned>(size));
}

// One JSON line in the recovery file, synced to SD. False when it is not there (the caller keeps what it
// would have removed).
bool appendRecovery(const uint64_t bookId, const char* kind, const uint32_t remoteId, const std::string* text,
                    const std::string& note, const uint32_t colour, const int spine) {
  JsonDocument doc;
  doc["at"] = nowEpoch();
  doc["kind"] = kind;
  doc["book_id"] = bookId;
  if (remoteId) doc["highlight_id"] = remoteId;
  if (spine >= 0) doc["spine"] = spine;
  if (text) doc["text"] = *text;
  if (!note.empty()) doc["note"] = note;
  char hex[8];
  if (hl::formatColour(colour, hex)) doc["color"] = hex;
  std::string line;
  if (doc.overflowed() || serializeJson(doc, line) == 0) {
    LOG_ERR(TAG, "Recovery line not built");
    return false;
  }
  line += '\n';
  Storage.mkdir(kRecoveryDir);
  rotateRecovery(line.size());
  HalFile file = Storage.open(kRecoveryFile, O_WRONLY | O_CREAT);
  const bool ok = file && file.seek(file.size()) &&
                  file.write(reinterpret_cast<const uint8_t*>(line.data()), line.size()) == line.size() && file.sync();
  if (file) file.close();
  if (!ok) LOG_ERR(TAG, "Recovery line not written");
  return ok;
}

bool scopeFor(const uint64_t bookId, char (&scope)[17]) {
  const std::string seed =
      "bookfusion:" + std::to_string(BOOKFUSION_STORE.getAccountId()) + ":" + std::to_string(bookId);
  return clippingSyncIdentity(0, seed, scope);
}

uint32_t editionOf(const SpineCfiMap& map) {
  const uint64_t fp = map.editionFingerprint();
  return static_cast<uint32_t>(fp ^ (fp >> 32));
}

bool storeHolds(const ClippingStore& store, const OpenBook& book) {
  return store.bookFusionReady() && store.bookFusionBookPath() == book.path;
}

// ---- reconcile adapters ---------------------------------------------------------------------------

class SpineChapters final : public hl::ChapterMap {
 public:
  explicit SpineChapters(const SpineCfiMap& map) : map_(map) {}
  int spineForChapter(const uint16_t chapter) const override {
    return chapter < map_.itemrefCount() ? map_.item(chapter).crossInkSpine : -1;
  }
  int chapterForSpine(const int spine) const override { return map_.itemrefForSpine(spine); }

 private:
  const SpineCfiMap& map_;
};

class Texts final : public hl::TextSource {
 public:
  Texts(const Epub& epub, ClippingStore& store, hl::ListParser* parser, io::FileSource* list)
      : epub_(epub), store_(store), parser_(parser), list_(list) {}
  bool remoteTexts(const hl::RemoteRec& remote, hl::RemoteTexts& out) override {
    return parser_ && list_ && parser_->readTexts(*list_, remote.fileOffset, out);
  }
  // The text of the snapshot record, unless the store changed under the sliced reconcile.
  bool localText(const hl::LocalRec& local, std::string& out) override {
    const Clipping* clip = store_.clippingAt(local.ordinal);
    if (!clip || !store_.readClippingText(local.ordinal, out)) return false;
    return hl::localFingerprint(clip->timestamp, clip->spineIndex, out) == local.fp;
  }
  void chapterTitle(const int spine, std::string& out) override {
    out.clear();
    const int toc = epub_.getTocIndexForSpineIndex(spine);
    if (toc >= 0) out = epub_.getTocItem(toc).title;
  }

 private:
  const Epub& epub_;
  ClippingStore& store_;
  hl::ListParser* parser_;
  io::FileSource* list_;
};

struct SnapshotContext {
  std::vector<hl::LocalRec>* out;
  const char* scope;
};

void addLocal(void* context, const size_t index, const Clipping& clip, const std::string& key,
              const std::string& text) {
  auto* ctx = static_cast<SnapshotContext*>(context);
  hl::LocalRec rec;
  rec.fp = hl::localFingerprint(clip.timestamp, clip.spineIndex, text);
  hl::describeLocalText(rec, text);
  if (clippingHasSourceRange(clip)) {
    rec.srcStart = clip.sourceStart;
    rec.srcEnd = clip.sourceEnd;
  }
  rec.timestamp = clip.timestamp;
  rec.ordinal = static_cast<uint16_t>(index);
  rec.spine = clip.spineIndex;
  rec.textLength = static_cast<uint16_t>(text.size());
  rec.paragraph = clip.paragraphIndex;
  rec.tableSelection = clip.tableSelection != UINT16_MAX;
  char scope[17] = {};
  const uint32_t id = hl::importIdFromKey(key.data(), key.size(), scope);
  if (id != 0) {
    rec.kind = std::strcmp(scope, ctx->scope) == 0 ? hl::LocalKind::OurImport : hl::LocalKind::ForeignImport;
    rec.importId = id;
  }
  ctx->out->push_back(rec);
}

void addRemote(void* context, const hl::RemoteRec& record) {
  static_cast<std::vector<hl::RemoteRec>*>(context)->push_back(record);
}

struct Session {
  uint64_t bookId = 0;
  bool manual = false;
  bool haveList = false;
  bool parsing = false;  // the list is still being read (a slice per reader loop)
  bool listComplete = false;
  long totalCount = -1;
  MapOrigin origin;
  size_t evidenceBytes = 0;
  char scope[17] = {};
  hl::Map map;
  std::vector<hl::LocalRec> locals;
  std::vector<hl::RemoteRec> remotes;
  std::vector<uint64_t> evidence;
  hl::ListParser parser;
  io::FileSource list;
  hl::ListStats listStats;
  hl::Reconciler rec;
  hl::PushCounts pushed;
};

std::unique_ptr<Session>& activeSession() {
  static std::unique_ptr<Session> session;
  return session;
}

char messageBuffer[96];

void logLine(const uint64_t bookId, const int http, const char* decision) {
  const net::HeapSample heap = net::sampleHeap();
  synclog::append(kJobName, bookId, http, decision, heap, heap);
}

// Begins the reconcile once the inputs are complete. False (with `why`) when nothing can run.
bool startReconcile(Session& s, const OpenBook& book, const ClippingStore& store, const char*& why) {
  hl::Reconciler::Options options;
  options.haveList = s.haveList;
  options.listComplete = s.listComplete;
  options.manual = s.manual;
  options.askFirst = BOOKFUSION_STORE.askBeforeJumping();
  options.now = nowEpoch();
  options.editionFp = editionOf(book.map);
  options.storeCount = store.clippingCount();
  std::memcpy(options.scope, s.scope, sizeof(options.scope));
  if (!s.rec.begin(s.map, s.locals, s.remotes, s.evidence, options)) {
    why = s.map.header.flags & hl::kMapFlagEditionRefused ? "other_copy" : "begin";
    return false;
  }
  return true;
}

void finishList(Session& s) {
  s.parsing = false;
  s.listStats = s.parser.stats();
  s.listComplete = hl::listComplete(s.listStats, s.totalCount);
}

// Builds the inputs. With a list, the list is read in slices by stepReconcile() (CONC-5: 2000 highlights
// are not parsed in one reader loop); without one the reconcile begins here. nullptr (with `why`) when
// nothing can run.
std::unique_ptr<Session> prepare(const Epub& epub, OpenBook& book, ClippingStore& store, const bool haveList,
                                 const bool manual, const long totalCount, const char*& why) {
  (void)epub;
  why = nullptr;
  auto session = makeUniqueNoThrow<Session>();
  if (!session) {
    why = "oom";
    return nullptr;
  }
  Session& s = *session;
  s.bookId = book.bookId;
  s.manual = manual;
  s.haveList = haveList;
  s.totalCount = totalCount;
  if (!scopeFor(book.bookId, s.scope)) {
    why = "scope";
    return nullptr;
  }
  if (!openMap(book.bookId, s.map, &s.origin)) {
    why = "map_unreadable";
    return nullptr;
  }
  s.locals.reserve(store.clippingCount());
  SnapshotContext snapshot{&s.locals, s.scope};
  if (!store.bookFusionVisit(addLocal, &snapshot)) {
    why = "local_read";
    return nullptr;
  }
  s.evidenceBytes = readEvidence(book.bookId, s.evidence);
  if (!haveList) {
    if (!startReconcile(s, book, store, why)) return nullptr;
    return session;
  }
  if (!s.parser.begin()) {
    why = "oom";
    return nullptr;
  }
  if (!s.list.open(io::statePath(book.bookId, "lst"))) {
    why = "list_read";
    return nullptr;
  }
  s.parsing = s.parser.start(s.list, book.bookId);
  if (!s.parsing) {
    // Empty ("[]") or unreadable: the stats tell which (an unreadable list is incomplete).
    finishList(s);
    if (!startReconcile(s, book, store, why)) return nullptr;
  }
  return session;
}

bool advance(Session& s, const Epub& epub, OpenBook& book, ClippingStore& store) {
  EpubChapterSource source(epub);
  SpineChapters chapters(book.map);
  Texts texts(epub, store, s.haveList ? &s.parser : nullptr, s.haveList ? &s.list : nullptr);
  return s.rec.step(source, chapters, texts);
}

struct RemovalContext {
  const std::vector<hl::RemovalAction>* removals;
  std::vector<uint16_t>* indexes;
  uint64_t bookId;
  size_t kept;  // removals left out: no recovery line
};

// Resolves removals by fingerprint (the store may have changed since the snapshot) and writes their
// recovery lines first, so a removed clipping is on SD before it leaves the store (R3). A clipping whose
// line could not be written stays (S9); its pair is re-created by the next reconcile.
void resolveRemoval(void* context, const size_t index, const Clipping& clip, const std::string&,
                    const std::string& text) {
  auto* ctx = static_cast<RemovalContext*>(context);
  const uint64_t fp = hl::localFingerprint(clip.timestamp, clip.spineIndex, text);
  for (const hl::RemovalAction& removal : *ctx->removals) {
    if (removal.fp != fp) continue;
    if (appendRecovery(ctx->bookId, "removed", removal.remoteId, &text, removal.note, removal.colour,
                       clip.spineIndex)) {
      ctx->indexes->push_back(static_cast<uint16_t>(index));
    } else {
      ++ctx->kept;
    }
    return;
  }
}

// Applies a finished reconcile: clippings first (one rewrite), then the map, evidence and pending.bin.
bool commit(Session& s, const Epub& epub, ClippingStore& store, bool& storeChanged) {
  storeChanged = false;
  {
    // M3: another writer (a push result or a local edit) changed the map since the snapshot: this
    // result is dropped and the next sync redoes it from the new map. A read that fails now is not
    // "unchanged" either: the result is saved only over the very file it started from.
    hl::Map onDisk;
    const hl::MapFile now = loadMap(s.bookId, onDisk);
    if (!hl::mapStillCurrent(s.origin.file, s.origin.generation, s.origin.accountId, now, onDisk.header)) {
      const bool readable = now == hl::MapFile::Loaded || now == hl::MapFile::Missing;
      logLine(s.bookId, 0, readable ? "hl:skip:map_changed" : "hl:skip:map_unreadable");
      return false;
    }
  }
  std::vector<uint16_t> removeIndexes;
  if (!s.rec.removals.empty()) {
    RemovalContext context{&s.rec.removals, &removeIndexes, s.bookId, 0};
    if (!store.bookFusionVisit(resolveRemoval, &context)) return false;
    if (context.kept) {
      // S9: no clipping leaves without its recovery line; the whole result waits for the next sync.
      logLine(s.bookId, 0, "hl:skip:recovery");
      return false;
    }
  }
  std::vector<ClippingStore::BookFusionImport> imports;
  imports.reserve(s.rec.imports.size());
  std::string title;
  for (const hl::ImportAction& action : s.rec.imports) {
    if (action.remote >= s.remotes.size()) continue;
    ClippingStore::BookFusionImport item;
    Clipping& clip = item.clipping;
    clip.spineIndex = action.spine;
    clip.sourceStart = action.place.fwStart;
    clip.sourceEnd = action.place.fwEnd;
    // OFF-1: no layout here, so the page is a position in the chapter, in thousandths (pageCount 1001 makes
    // the reader scale it to its own pages: approximateRelayoutPage) and the source range is found around
    // it. The mapper's paragraph count is not the reader's paragraph index: none is stored.
    const uint32_t permille =
        action.fwTotal
            ? std::min<uint32_t>(
                  1000, static_cast<uint32_t>(
                            (static_cast<uint64_t>(action.place.fwStart) * 1000 + action.fwTotal / 2) / action.fwTotal))
            : 0;
    clip.pageCount = 1001;
    clip.startPage = clip.endPage = static_cast<uint16_t>(permille);
    clip.paragraphIndex = UINT16_MAX;
    clip.timestamp = action.timestamp;
    clip.tableSelection = UINT16_MAX;
    title.clear();
    const int toc = epub.getTocIndexForSpineIndex(action.spine);
    if (toc >= 0) title = epub.getTocItem(toc).title;
    snprintf(clip.chapterTitle, sizeof(clip.chapterTitle), "%s", title.c_str());
    clip.chapterTitle[utf8SafeTruncateBuffer(clip.chapterTitle, static_cast<int>(strlen(clip.chapterTitle)))] = '\0';
    item.text = action.text;
    item.key = hl::importKey(s.scope, s.remotes[action.remote].id);
    imports.push_back(std::move(item));
  }
  for (const hl::RecoveryNote& note : s.rec.recoveries) {
    if (!note.replaced) {
      // A note too long to merge stays on BookFusion unchanged; this line is a convenience copy.
      (void)appendRecovery(s.bookId, "note", note.remoteId, nullptr, note.note, hl::kColourNone, -1);
    } else if (!appendRecovery(s.bookId, "note_replaced", note.remoteId, nullptr, note.note, hl::kColourNone, -1)) {
      // Interop F2: a note of this device that an edit elsewhere replaced; this line may be its only copy, so
      // nothing is applied without it (as S9).
      logLine(s.bookId, 0, "hl:skip:recovery");
      return false;
    }
  }
  if (!removeIndexes.empty() || !imports.empty()) {
    if (!store.bookFusionApply(removeIndexes, imports, std::string(s.scope) + "bf")) return false;
    storeChanged = true;
  }
  s.map.compact();
  // A-M3: listed before the map that gives the book work is saved (a power cut in between leaves it listed).
  const bool work = s.map.hasPushWork();
  if (work) setPending(s.bookId, true);
  if (!saveMap(s.bookId, s.map)) return false;
  // B-L8: only records a decision used. A reconcile that stopped at "another copy of the book" did not look
  // at them, and consuming them would turn the deletions into restores once the right copy is back.
  if (s.evidenceBytes && s.rec.evidenceApplied()) consumeEvidence(s.bookId, s.evidenceBytes);
  if (!work) setPending(s.bookId, false);
  return true;
}

void logStats(const Session& s, const char* what) {
  const hl::ReconcileStats& st = s.rec.stats;
  // A list cut at kMaxRemote highlights is its own outcome ("list_too_large"), not just "partial".
  const char* list = "";
  if (s.haveList && s.listStats.truncated) {
    list = " list_too_large";
  } else if (s.haveList && !s.listComplete) {
    list = " partial";
  } else if (st.suspicious) {
    list = " suspicious";
  }
  char decision[104];
  snprintf(decision, sizeof(decision), "hl:%s i%u r%u m%u n%u q%u d%u u%u l%u f%u e%u w%u%s", what, st.imported,
           st.removed, st.merged, st.notesPulled, st.queued, st.deferred, st.unplaced, st.localUnplaced, st.skippedFull,
           st.editionRefused ? 1U : 0U, st.deferredWork, list);
  logLine(s.bookId, 0, decision);
}

const char* resultMessage(const Session& s) {
  const hl::ReconcileStats& st = s.rec.stats;
  if (st.editionRefused) return tr(STR_BOOKFUSION_HL_OTHER_COPY);
  if (st.skippedFull) return tr(STR_BOOKFUSION_HL_FULL);
  if (st.deferred) {
    snprintf(messageBuffer, sizeof(messageBuffer), tr(STR_BOOKFUSION_HL_DELETE_WAITING_FORMAT),
             static_cast<unsigned>(st.deferred));
    return messageBuffer;
  }
  if (s.manual && st.suspicious) return tr(STR_BOOKFUSION_HL_SUSPICIOUS);
  const unsigned changes =
      st.imported + st.restored + st.removed + st.notesPulled + st.coloursPulled + st.merged + s.pushed.changes();
  const unsigned unplaced = static_cast<unsigned>(st.unplaced) + st.localUnplaced;
  if (s.manual && unplaced) {
    snprintf(messageBuffer, sizeof(messageBuffer), tr(STR_BOOKFUSION_HL_UNPLACED_FORMAT), unplaced);
    return messageBuffer;
  }
  if (changes == 0) return nullptr;  // the position step already reported this sync
  snprintf(messageBuffer, sizeof(messageBuffer), tr(STR_BOOKFUSION_HL_SYNCED_FORMAT), changes);
  return messageBuffer;
}

// CONC-11: list files of jobs that ended without their main-task half (a crash, a reboot in a job) are
// removed once per boot, before the first highlight job (no job runs then).
void removeStaleLists() {
  static bool done = false;
  if (done) return;
  done = true;
  if (!Storage.exists(kDir)) return;
  const auto names = Storage.listFiles(kDir);
  for (const auto& name : names) {
    const char* n = name.c_str();
    const size_t length = std::strlen(n);
    if (length > 4 && std::strcmp(n + length - 4, ".lst") == 0) {
      Storage.remove((std::string(kDir) + "/" + n).c_str());
    }
  }
}

}  // namespace

// ---- public, main task ----------------------------------------------------------------------------

bool enabled() { return BOOKFUSION_STORE.isSignedIn() && BOOKFUSION_STORE.getSyncHighlights(); }

bool eligible(const Epub& epub, const OpenBook& book) {
  if (book.identity != sidecar::ReadStatus::Linked || book.bookId == 0 || !book.stateReady || !book.mapReady ||
      !book.map.valid()) {
    return false;
  }
  // S3: stage 1 found the id gone, or refused BookFusion's position as another copy of the book: the
  // highlights of this book wait with it.
  if (book.state.notFound || book.state.refused) return false;
  // m9: a split book's spine items are not the EPUB's own chapters.
  EpubChapterSource source(epub);
  return !source.isSplitBook();
}

bool wantsFollowUp(const OpenBook& book) {
  return enabled() && book.identity == sidecar::ReadStatus::Linked && book.bookId != 0 && !book.state.notFound &&
         !book.state.refused;
}

std::unique_ptr<NetWork> buildReaderWork(const Epub& epub, OpenBook& book, ClippingStore& store, const bool manual,
                                         const bool allowPush) {
  // A pull reconcile still running holds this book's list file open: it is redone next time.
  endSession();
  if (!enabled() || !eligible(epub, book) || !storeHolds(store, book)) return nullptr;
  removeStaleLists();
  if (manual) refreshOutbox(epub, book, store, kManualBudgetMs);
  auto work = makeUniqueNoThrow<NetWork>();
  if (!work) return nullptr;
  work->manual = manual;
  NetBook& entry = work->books[0];
  entry.bookId = book.bookId;
  entry.keepList = true;
  if (allowPush) {
    hl::Map map;
    // An unreadable map sends nothing; the reconcile after the list reports it.
    if (openMap(book.bookId, map) && map.hasPushWork() && hl::buildPush(map, book.bookId, entry.work) > 0) {
      // M2/S2: the Sending marks are on SD before any POST can land.
      entry.push = saveMap(book.bookId, map);
      if (!entry.push) entry.work = hl::BookPush();
    }
  }
  work->count = 1;
  return work;
}

size_t attachPending(NetJob& job, const bool manual) {
  if (!enabled()) return 0;
  removeStaleLists();
  std::vector<uint64_t> ids;
  readPending(ids);
  if (ids.empty()) return 0;
  auto work = makeUniqueNoThrow<NetWork>();
  auto state = makeUniqueNoThrow<BookState>();
  if (!work || !state) return 0;
  std::vector<uint64_t> idle;
  for (const uint64_t id : ids) {
    if (work->count >= kMaxNetBooks) break;
    // S3: a book stage 1 found gone or refused as another copy sends nothing (its reader open decides).
    const bookstate::LoadStatus status = bookstate::load(id, *state);
    if (status == bookstate::LoadStatus::Unavailable) continue;
    if (status == bookstate::LoadStatus::Loaded && (state->notFound || state->refused)) {
      idle.push_back(id);
      continue;
    }
    hl::Map map;
    // Not readable: nothing is sent and nothing rewritten; the book stays listed.
    if (!openMap(id, map)) continue;
    // CONC-10: a book whose deliveries keep failing waits for its next open or a manual sync.
    if (!manual && map.header.pushFailures >= kMaxAutoFailures) continue;
    NetBook& entry = work->books[work->count];
    if (!map.hasPushWork() || hl::buildPush(map, id, entry.work) == 0) {
      entry = NetBook();
      idle.push_back(id);
      continue;
    }
    if (!saveMap(id, map)) {
      entry = NetBook();
      continue;
    }
    entry.bookId = id;
    entry.push = true;
    ++work->count;
  }
  for (const uint64_t id : idle) setPending(id, false);
  if (work->count == 0) return 0;
  const size_t count = work->count;
  job.hl = std::move(work);
  return count;
}

void applyNet(NetJob& job) {
  if (!job.hl) return;
  NetWork& work = *job.hl;
  if (work.unauthorized) BFSYNC.markNeedsRelink();
  for (uint8_t i = 0; i < work.count && i < kMaxNetBooks; ++i) {
    NetBook& entry = work.books[i];
    const hl::PushCounts counts = hl::countPush(entry.work);
    hl::Map map;
    // The results are applied only to a map that was read. With an unreadable one nothing is saved: creates
    // that went out stay marked as "may have landed" in the file (saved before the job) and are adopted
    // later; a PATCH or DELETE is decided again from the next list.
    const bool readable = entry.push && openMap(entry.bookId, map);
    if (entry.push && !readable) logLine(entry.bookId, entry.searchStatus, "hl:skip:map_unreadable");
    if (readable) {
      // S4: a list the reader reconciles next (or a newer one from this job) is counted there, once.
      hl::applyPush(map, entry.work, !(entry.keepList && entry.listSaved));
      ++map.header.generation;  // a reconcile that began before this result must not overwrite it (M3)
      // CONC-10: only an answer from BookFusion counts (not a job that never got to this book, a lost
      // connection or a revoked token). DEV-1: a delivery an incomplete list held back entirely counts as failed.
      switch (hl::deliveryOutcome(entry.searchStatus, entry.work)) {
        case hl::DeliveryOutcome::Failed:
          if (map.header.pushFailures < UINT8_MAX) ++map.header.pushFailures;
          break;
        case hl::DeliveryOutcome::Succeeded:
          map.header.pushFailures = 0;
          break;
        case hl::DeliveryOutcome::NotCounted:
          break;
      }
      // Re-queued at the back, in one write (A-M3: never off the list while it has work).
      if (saveMap(entry.bookId, map)) settlePending(entry.bookId, map.hasPushWork());
    }
    // "list_too_large": more than hl::kMaxRemote highlights, or a reply over kMaxListBytes (BookFusion has
    // no second page, so this is where it ends: the book's highlights are not created or deleted from here).
    const bool tooLarge = entry.listTooLarge || (entry.push && entry.work.list.truncated);
    char decision[96];
    snprintf(decision, sizeof(decision), "hl:push c%u a%u p%u d%u s%u x%u f%u w%u%s", counts.created, counts.adopted,
             counts.patched, counts.deleted, counts.skipped, counts.rejected, counts.failed, counts.pending,
             tooLarge ? " list_too_large" : (entry.push && !entry.work.listComplete ? " partial" : ""));
    const char* listOnly = entry.listSaved ? "hl:list" : (tooLarge ? "hl:list_too_large" : "hl:no_list");
    logLine(entry.bookId, entry.searchStatus, entry.push ? decision : listOnly);
    if (!entry.keepList || !entry.listSaved) Storage.remove(io::statePath(entry.bookId, "lst").c_str());
  }
  if (work.lowMemory) logLine(0, net::kLowMemory, "hl:low_memory");
  if (work.busySeconds != 0) {
    // B-M4: BookFusion asked to be left alone: automatic syncs wait (serverBusy()).
    setServerBusy(work.busySeconds);
    char decision[40];
    snprintf(decision, sizeof(decision), "hl:server_busy wait=%us", static_cast<unsigned>(work.busySeconds));
    logLine(0, 0, decision);
  } else {
    // Only a manual sync gets here while automatic ones wait: its answer shows BookFusion is back.
    for (uint8_t i = 0; i < work.count && i < kMaxNetBooks; ++i) {
      if (hl::serverBusyOver(work.busySeconds, work.books[i].searchStatus)) {
        clearServerBusy();
        break;
      }
    }
  }
}

const char* beginReaderReconcile(const NetJob& job, const Epub& epub, OpenBook& book, ClippingStore& store) {
  endSession();
  if (!job.hl || job.hl->count == 0) return nullptr;
  const NetWork& work = *job.hl;
  const NetBook& entry = work.books[0];
  const std::string listPath = io::statePath(entry.bookId, "lst");
  if (entry.bookId != book.bookId || !entry.listSaved || !eligible(epub, book) || !storeHolds(store, book)) {
    Storage.remove(listPath.c_str());
    if (work.manual && !entry.listSaved) return tr(STR_BOOKFUSION_HL_FAILED);
    return nullptr;
  }
  const char* why = nullptr;
  auto session = prepare(epub, book, store, true, work.manual, entry.totalCount, why);
  if (!session) {
    Storage.remove(listPath.c_str());
    char decision[40];
    snprintf(decision, sizeof(decision), "hl:skip:%s", why ? why : "?");
    logLine(book.bookId, entry.searchStatus, decision);
    if (!work.manual) return nullptr;
    return why && std::strcmp(why, "other_copy") == 0 ? tr(STR_BOOKFUSION_HL_OTHER_COPY) : tr(STR_BOOKFUSION_HL_FAILED);
  }
  session->pushed = hl::countPush(entry.work);
  activeSession() = std::move(session);
  return nullptr;
}

bool reconcileActive() { return activeSession() != nullptr; }

bool stepReconcile(const Epub& epub, OpenBook& book, ClippingStore& store, const bool canApply, const char*& message,
                   bool& manual) {
  message = nullptr;
  auto& session = activeSession();
  if (!session) return false;
  Session& s = *session;
  manual = s.manual;
  if (!enabled() || s.bookId != book.bookId || !storeHolds(store, book)) {
    endSession();
    return false;
  }
  if (s.parsing) {
    // CONC-5: the list is read a slice per loop (a 2000-highlight list does not stall the reader).
    if (s.parser.step(addRemote, &s.remotes, kParseSlice)) return false;
    finishList(s);
    const char* why = nullptr;
    if (!startReconcile(s, book, store, why)) {
      char decision[40];
      snprintf(decision, sizeof(decision), "hl:skip:%s", why ? why : "?");
      logLine(s.bookId, 0, decision);
      if (s.manual) {
        message = why && std::strcmp(why, "other_copy") == 0 ? tr(STR_BOOKFUSION_HL_OTHER_COPY)
                                                             : tr(STR_BOOKFUSION_HL_FAILED);
      }
      endSession();
    }
    return false;
  }
  if (!s.rec.done()) {
    // m10: one step per call. A chapter pass streams one spine item and cannot be cut shorter.
    advance(s, epub, book, store);
    if (!s.rec.done()) return false;
  }
  if (!canApply) return false;  // a clipping jump is pending: its index must not move
  bool changed = false;
  const bool ok = commit(s, epub, store, changed);
  logStats(s, ok ? "pull" : "pull_failed");
  message = ok ? resultMessage(s) : (s.manual ? tr(STR_BOOKFUSION_HL_FAILED) : nullptr);
  // Outcomes the user has to act on also go to the Settings status line after an automatic sync (R6).
  manual = s.manual || (ok && (s.rec.stats.editionRefused || s.rec.stats.skippedFull || s.rec.stats.deferred));
  endSession();
  return changed;
}

void endSession() {
  auto& session = activeSession();
  if (!session) return;
  const uint64_t bookId = session->bookId;
  session->list.close();
  session.reset();
  Storage.remove(io::statePath(bookId, "lst").c_str());
}

bool refreshOutbox(const Epub& epub, OpenBook& book, ClippingStore& store, const uint32_t budgetMs) {
  if (!enabled() || !eligible(epub, book) || !storeHolds(store, book)) return false;
  // A book with no highlight state and no clippings has nothing to send.
  if (store.clippingCount() == 0 && !Storage.exists(io::statePath(book.bookId, "map").c_str())) return false;
  endSession();  // an unfinished pull is redone next time
  const char* why = nullptr;
  auto session = prepare(epub, book, store, false, false, -1, why);
  if (!session) {
    if (why && std::strcmp(why, "other_copy") != 0) {
      char decision[40];
      snprintf(decision, sizeof(decision), "hl:skip:%s", why);
      logLine(book.bookId, 0, decision);
    }
    return false;
  }
  Session& s = *session;
  // CONC-8: chapter passes until the time budget is spent (a pass cannot be cut). What was anchored is
  // queued now; the records not reached wait for the next sync.
  const unsigned long start = millis();
  while (advance(s, epub, book, store)) {
    if (millis() - start >= budgetMs) s.rec.deferRest();
  }
  if (!s.rec.done()) return false;
  bool changed = false;
  if (!commit(s, epub, store, changed)) return false;
  if (s.rec.stats.queued || !s.evidence.empty() || s.rec.stats.deferredWork) logStats(s, "outbox");
  return s.map.hasPushWork();
}

void dropLists(const NetJob& job) {
  if (!job.hl) return;
  for (uint8_t i = 0; i < job.hl->count && i < kMaxNetBooks; ++i) {
    Storage.remove(io::statePath(job.hl->books[i].bookId, "lst").c_str());
  }
}

bool serverBusy() {
  BusyState& state = busyState();
  loadBusy(state);
  if (state.ramSet) {
    if (static_cast<long>(state.ramUntilMs - millis()) > 0) return true;
    state.ramSet = false;
  }
  if (state.notBefore == 0) return false;
  if (hl::serverBusyAt(nowEpoch(), state.notBefore)) return true;
  if (nowEpoch() != 0) {
    // Over (or not a time this device would have stored): forgotten, with its file.
    state.notBefore = 0;
    SyncFiles::removeAll(io::busyPath().c_str());
  }
  return false;
}

bool hasPending() {
  std::vector<uint64_t> ids;
  readPending(ids);
  return !ids.empty();
}

uint64_t evidenceFor(const ClippingStore& store, const Clipping& clipping) {
  uint64_t bookId = 0;
  if (!evidenceBook(store.bookFusionBookPath(), bookId)) return 0;
  std::string text;
  if (!store.readClippingText(clipping, text)) return 0;
  return hl::localFingerprint(clipping.timestamp, clipping.spineIndex, text);
}

void evidenceForAll(const ClippingStore& store, std::vector<uint64_t>& out) {
  out.clear();
  uint64_t bookId = 0;
  if (!evidenceBook(store.bookFusionBookPath(), bookId)) return;
  out.reserve(store.clippingCount());
  store.bookFusionVisit(
      [](void* context, size_t, const Clipping& clip, const std::string&, const std::string& text) {
        static_cast<std::vector<uint64_t>*>(context)->push_back(
            hl::localFingerprint(clip.timestamp, clip.spineIndex, text));
      },
      &out);
}

std::string importKeyPrefix(const ClippingStore& store) {
  uint64_t bookId = 0;
  char scope[17];
  if (!evidenceBook(store.bookFusionBookPath(), bookId) || !scopeFor(bookId, scope)) return std::string();
  return std::string(scope) + "bf";
}

void noteRemoved(const std::string& bookPath, const uint64_t* fps, const size_t count) {
  if (!fps || count == 0) return;
  uint64_t bookId = 0;
  if (!evidenceBook(bookPath, bookId)) return;
  const std::string path = io::statePath(bookId, "rm");
  HalFile file = Storage.open(path.c_str(), O_WRONLY | O_CREAT);
  if (!file) {
    LOG_ERR(TAG, "Deletion evidence not written");
    return;
  }
  bool ok = file.size() + count * kEvidenceBytes <= kMaxEvidenceBytes && file.seek(file.size());
  hl::Evidence evidence;
  evidence.epoch = nowEpoch();
  uint8_t record[kEvidenceBytes];
  for (size_t i = 0; ok && i < count; ++i) {
    if (fps[i] == 0) continue;
    evidence.fp = fps[i];
    hl::encodeEvidence(evidence, record);
    ok = file.write(record, sizeof(record)) == sizeof(record);
  }
  file.close();
  if (!ok) LOG_ERR(TAG, "Deletion evidence not written");
}

const char* deliveryText(const NetJob& job) {
  if (!job.hl) return nullptr;
  const NetWork& work = *job.hl;
  if (work.unauthorized) return tr(STR_BOOKFUSION_RELINK_NEEDED);
  unsigned changes = 0;
  for (uint8_t i = 0; i < work.count && i < kMaxNetBooks; ++i) {
    const NetBook& entry = work.books[i];
    const hl::PushCounts counts = hl::countPush(entry.work);
    if (entry.searchStatus < 200 || entry.searchStatus >= 300 || counts.failed || counts.pending) {
      return tr(STR_BOOKFUSION_HL_FAILED);
    }
    changes += counts.changes();
  }
  if (changes == 0) return nullptr;
  // R9: the same text as a manual sync in the reader (Home and "Sync & sleep" deliveries too).
  snprintf(messageBuffer, sizeof(messageBuffer), tr(STR_BOOKFUSION_HL_SYNCED_FORMAT), changes);
  return messageBuffer;
}

}  // namespace hlsync

// ---- clipping notes (BookFusionClippingNotes.h) ----------------------------------------------------------

static_assert(kMaxClippingNoteBytes == hl::kMaxTextBytes, "the note editor's limit is the map's note limit");
static_assert(kMaxEditableNoteBytes <= kMaxClippingNoteBytes, "an edited note fits the map");

bool readClippingNote(const ClippingStore& store, const size_t index, ClippingNote& out) {
  out = ClippingNote();
  if (!hlsync::enabled() || !store.bookFusionReady()) return false;
  const Clipping* clip = store.clippingAt(index);
  if (!clip) return false;
  sidecar::Info info;
  if (sidecar::read(store.bookFusionBookPath().c_str(), info) != sidecar::ReadStatus::Linked || info.bookId == 0) {
    return false;
  }
  std::string text;
  if (!store.readClippingText(index, text) || text.empty()) return false;
  out.bookId = info.bookId;
  out.fp = hl::localFingerprint(clip->timestamp, clip->spineIndex, text);
  out.shown = true;

  // R6/S3: a book stage 1 found gone or refused, or whose highlights are another copy, shows its notes only.
  bool writable = true;
  auto state = makeUniqueNoThrow<BookState>();
  const bookstate::LoadStatus status =
      state ? bookstate::load(info.bookId, *state) : bookstate::LoadStatus::Unavailable;
  if (status == bookstate::LoadStatus::Unavailable ||
      (status == bookstate::LoadStatus::Loaded && (state->notFound || state->refused))) {
    writable = false;
  }
  hl::Map map;
  // An unreadable map: its notes are not known, so none is shown and none can be typed over them.
  if (!hlsync::openMap(info.bookId, map)) return true;
  if (map.header.flags & hl::kMapFlagEditionRefused) writable = false;

  const int found = map.findLocal(out.fp);
  if (found >= 0) {
    const hl::MapEntry& e = map.entries[static_cast<size_t>(found)];
    out.note = map.noteOf(e);
    // R3/R5: a clipping BookFusion does not have keeps its note here (still editable); a note BookFusion cut
    // short, a multi-line one or one longer than the editor shows is edited on BookFusion.
    const hl::NoteAccess access = hl::noteAccess(map, e, kMaxEditableNoteBytes);
    out.deviceOnly = access.deviceOnly;
    out.editable = writable && access.editable;
    return true;
  }
  // No pair yet: a clipping made here (or by a CrossPoint/KOReader sync) gets one when a note is saved;
  // an import whose pair is not in the map (another account, or a lost map) waits for the next sync.
  std::string key;
  if (!writable || clip->tableSelection != UINT16_MAX || !store.bookFusionKey(index, key)) return true;
  out.editable = hl::importIdFromKey(key.data(), key.size()) == 0;
  out.create = out.editable;
  return true;
}

bool saveClippingNote(const ClippingNote& target, const std::string& note) {
  if (!target.editable || target.bookId == 0 || target.fp == 0 || !hlsync::enabled()) return false;
  if (note.size() > kMaxEditableNoteBytes) return false;
  hl::Map map;
  if (!hlsync::openMap(target.bookId, map)) return false;  // never a new map over one that cannot be read
  if (map.header.flags & hl::kMapFlagEditionRefused) return false;
  int index = map.findLocal(target.fp);
  if (index < 0) {
    if (!target.create) return false;
    if (note.empty()) return true;
    // Anchored and created (with this note) by the next sync, or paired with BookFusion's copy (R5).
    hl::MapEntry entry;
    entry.localFp = target.fp;
    entry.state = hl::PairState::LocalOnly;
    entry.reason = hl::Reason::None;
    map.entries.push_back(entry);
    index = static_cast<int>(map.entries.size() - 1);
  }
  hl::MapEntry& e = map.entries[static_cast<size_t>(index)];
  if (map.noteOf(e) == note) return true;
  // Checked again on the map as it is now: a sync that ran while the keyboard was open may have put the note
  // in conflict (BookFusion holds a longer one) or made it read-only; saving would send this text over it.
  if (!hl::noteAccess(map, e, kMaxEditableNoteBytes).editable || !hl::editLocalNote(map, e, note)) return false;
  // M3: a pull reconcile of this book that began before this edit drops its result (the next sync redoes it).
  ++map.header.generation;
  // A-M3: listed before the map with the edit is saved.
  if (map.hasPushWork()) hlsync::setPending(target.bookId, true);
  if (!hlsync::saveMap(target.bookId, map)) return false;
  LOG_INF(hlsync::TAG, "Note edited on the device: book %" PRIu64, target.bookId);
  return true;
}

}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
