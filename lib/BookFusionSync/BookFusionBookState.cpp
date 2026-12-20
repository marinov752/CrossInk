#include "BookFusionBookState.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <PersistableStore.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "BookFusionJson.h"

namespace bookfusion {

namespace {
constexpr char kPendingIndexPath[] = "/.crosspoint/bookfusion/pending.json";
constexpr char kLinkLogPath[] = "/.crosspoint/bookfusion/unlinked.json";
constexpr char kStateFilePrefix[] = "book_";
constexpr char kStateFileSuffix[] = ".json";
constexpr uint8_t kIndexSchemaVersion = 1;
// Live JSON memory for one small file; the file itself is capped at 4 KiB.
constexpr size_t kParseCap = 12 * 1024;
constexpr size_t kIdTextSize = 24;

enum class ReadStatus : uint8_t { Ok, Missing, Corrupt, Unavailable };

// Shared read path: recover an interrupted atomic write, then read and parse a
// small JSON file. `doc` must use a bounded allocator.
[[gnu::noinline]] ReadStatus readSmallDoc(const char* path, JsonDocument& doc) {
  if (!PersistableStoreBase::recoverAtomicFile(path)) {
    LOG_ERR("BFST", "Could not recover %s", path);
    return ReadStatus::Unavailable;
  }
  if (!Storage.exists(path)) return ReadStatus::Missing;
  std::string text;
  if (!json::readFileBounded("BFST", path, bookstate::kMaxStateFileBytes, text) || text.empty()) {
    LOG_ERR("BFST", "Unreadable or oversized %s", path);
    return ReadStatus::Corrupt;
  }
  JsonDocument everything;
  everything.set(true);
  const DeserializationError error = json::parse(doc, text.data(), text.size(), everything);
  if (error) {
    LOG_ERR("BFST", "Invalid JSON in %s (%s)", path, error.c_str());
    return ReadStatus::Corrupt;
  }
  if (!doc.is<JsonObjectConst>()) {
    LOG_ERR("BFST", "%s is not a JSON object", path);
    return ReadStatus::Corrupt;
  }
  return ReadStatus::Ok;
}

bool ensureStateDir() {
  if (Storage.exists(kStateDir)) return true;
  if (!Storage.mkdir(kStateDir)) {
    LOG_ERR("BFST", "Could not create %s", kStateDir);
    return false;
  }
  return true;
}

bool writeSmallDoc(const char* path, const JsonDocument& doc) {
  if (!ensureStateDir()) return false;
  if (!PersistableStoreBase::writeDocToFileAtomic(path, doc)) {
    LOG_ERR("BFST", "Could not write %s", path);
    return false;
  }
  return true;
}

// Optional string field: absent/null -> empty; otherwise it must be a string
// that fits. False marks the state corrupt.
bool readOptionalString(JsonVariantConst value, char* out, const size_t outSize) {
  out[0] = '\0';
  if (value.isNull()) return true;
  bool truncated = false;
  return json::copyString(value, out, outSize, &truncated) && !truncated;
}

bool readOptionalCfi(JsonVariantConst value, char* out, const size_t outSize) {
  if (!readOptionalString(value, out, outSize)) return false;
  return out[0] == '\0' || api::isValidCfi(out);
}

bool readOptionalBool(JsonVariantConst value, bool& out) {
  out = false;
  if (value.isNull()) return true;
  if (!value.is<bool>()) return false;
  out = value.as<bool>();
  return true;
}

bool readOptionalEpoch(JsonVariantConst value, int64_t& out) {
  out = 0;
  if (value.isNull()) return true;
  if (!value.is<int64_t>() || value.as<int64_t>() < 0) return false;
  out = value.as<int64_t>();
  return true;
}

bool readOptionalUint32(JsonVariantConst value, uint32_t& out) {
  out = 0;
  if (value.isNull()) return true;
  if (!value.is<uint32_t>()) return false;
  out = value.as<uint32_t>();
  return true;
}

bool readUnitInterval(JsonVariantConst value, const double high, double& out) {
  if (!value.is<double>()) return false;
  const double v = value.as<double>();
  if (!std::isfinite(v) || v < 0.0 || v > high) return false;
  out = v;
  return true;
}

// Kept out of line (here and below) so callers stay inside the 256-byte frame budget.
[[gnu::noinline]] bool readPending(JsonVariantConst value, PendingPush& out) {
  out.clear();
  if (value.isNull()) return true;
  if (!value.is<JsonObjectConst>()) return false;
  if (!readOptionalCfi(value["cfi"], out.cfi, sizeof(out.cfi)) || out.cfi[0] == '\0') return false;
  if (!value["chapterIndex"].is<uint16_t>()) return false;
  out.chapterIndex = value["chapterIndex"].as<uint16_t>();
  if (!readUnitInterval(value["ppib"], 1.0, out.pagePositionInBook)) return false;
  if (!readUnitInterval(value["percentage"], 100.0, out.percentage)) return false;
  if (!readOptionalEpoch(value["at"], out.capturedEpoch)) return false;
  out.present = true;
  return true;
}

[[gnu::noinline]] bool readEdition(JsonVariantConst value, bool& has, EditionFingerprint& out) {
  has = false;
  out = EditionFingerprint{};
  if (value.isNull()) return true;
  if (!value.is<JsonObjectConst>() || !value["itemrefs"].is<uint16_t>() || !value["idrefHash"].is<uint32_t>()) {
    return false;
  }
  out.itemrefCount = value["itemrefs"].as<uint16_t>();
  out.idrefHash = value["idrefHash"].as<uint32_t>();
  has = true;
  return true;
}

// Validates and copies every BookState field; false on the first bad one.
[[gnu::noinline]] bool readStateFields(JsonObjectConst doc, const uint64_t bookId, BookState& out) {
  uint64_t storedId = 0;
  bool ok = doc["v"].is<uint8_t>() && doc["v"].as<uint8_t>() == kBookStateSchemaVersion &&
            json::readBookId(doc["id"], storedId) && storedId == bookId;
  ok = ok && readOptionalString(doc["remoteUpdatedAt"], out.remoteUpdatedAt, sizeof(out.remoteUpdatedAt));
  ok = ok && readOptionalUint32(doc["remoteCfiHash"], out.remoteCfiHash);
  ok = ok && readOptionalCfi(doc["syncedCfi"], out.syncedCfi, sizeof(out.syncedCfi));
  ok = ok && readOptionalCfi(doc["syncedLocalCfi"], out.syncedLocalCfi, sizeof(out.syncedLocalCfi));
  ok = ok && readOptionalBool(doc["landPending"], out.landPending);
  ok = ok && readOptionalBool(doc["refused"], out.refused);
  ok = ok && readOptionalCfi(doc["refusedLocalCfi"], out.refusedLocalCfi, sizeof(out.refusedLocalCfi));
  // A refusal always names the refused write and the local position it was refused at.
  ok = ok && (!out.refused || (out.refusedLocalCfi[0] != '\0' && out.remoteUpdatedAt[0] != '\0'));
  if (!out.refused) out.refusedLocalCfi[0] = '\0';
  ok = ok && readPending(doc["pending"], out.pending);
  ok = ok && readOptionalBool(doc["conflict"], out.conflict);
  ok = ok && readOptionalBool(doc["notFound"], out.notFound);
  ok = ok && readEdition(doc["editionFp"], out.hasEditionFp, out.editionFp);
  ok = ok && readOptionalEpoch(doc["lastPullEpoch"], out.lastPullEpoch);
  return ok;
}

[[gnu::noinline]] void stateToJson(const BookState& state, const char* idText, JsonDocument& doc) {
  doc["v"] = kBookStateSchemaVersion;
  // Cast every char array: ArduinoJson reads `const char[N]` as an N-1 byte literal.
  doc["id"] = idText;
  if (state.remoteUpdatedAt[0]) doc["remoteUpdatedAt"] = static_cast<const char*>(state.remoteUpdatedAt);
  if (state.remoteCfiHash != 0) doc["remoteCfiHash"] = state.remoteCfiHash;
  if (state.syncedCfi[0]) doc["syncedCfi"] = static_cast<const char*>(state.syncedCfi);
  if (state.syncedLocalCfi[0]) doc["syncedLocalCfi"] = static_cast<const char*>(state.syncedLocalCfi);
  if (state.landPending) doc["landPending"] = true;
  if (state.refused) {
    doc["refused"] = true;
    doc["refusedLocalCfi"] = static_cast<const char*>(state.refusedLocalCfi);
  }
  if (state.pending.present) {
    JsonObject pending = doc["pending"].to<JsonObject>();
    pending["cfi"] = static_cast<const char*>(state.pending.cfi);
    pending["chapterIndex"] = state.pending.chapterIndex;
    pending["ppib"] = state.pending.pagePositionInBook;
    pending["percentage"] = state.pending.percentage;
    pending["at"] = state.pending.capturedEpoch;
  }
  if (state.conflict) doc["conflict"] = true;
  if (state.notFound) doc["notFound"] = true;
  if (state.hasEditionFp) {
    JsonObject edition = doc["editionFp"].to<JsonObject>();
    edition["itemrefs"] = state.editionFp.itemrefCount;
    edition["idrefHash"] = state.editionFp.idrefHash;
  }
  if (state.lastPullEpoch > 0) doc["lastPullEpoch"] = state.lastPullEpoch;
}

// ---- pending index (derived from the book_<id>.json files) -------------------

// Scratch for rebuilding the index from the state files: ~4.5 KiB, far above
// the 256-byte frame budget, so it lives on the heap for the (rare) rebuild.
struct PendingScan {
  uint64_t files[bookstate::kMaxScannedStates] = {};
  size_t fileCount = 0;
  uint64_t ids[bookstate::kMaxPendingIndex] = {};  // most recently captured first
  int64_t capturedAt[bookstate::kMaxPendingIndex] = {};
  size_t count = 0;
  BookState state;
};

// Exactly "book_<id>.json" as statePath() spells it (no .tmp/.bak, no leading zeros) -> id.
bool stateFileId(const char* name, uint64_t& id) {
  constexpr size_t kPrefixLength = sizeof(kStateFilePrefix) - 1;
  constexpr size_t kSuffixLength = sizeof(kStateFileSuffix) - 1;
  const size_t length = std::strlen(name);
  if (length <= kPrefixLength + kSuffixLength || length - kPrefixLength - kSuffixLength >= kIdTextSize) return false;
  if (std::strncmp(name, kStateFilePrefix, kPrefixLength) != 0 ||
      std::strcmp(name + length - kSuffixLength, kStateFileSuffix) != 0) {
    return false;
  }
  const size_t digits = length - kPrefixLength - kSuffixLength;
  char text[kIdTextSize];
  std::memcpy(text, name + kPrefixLength, digits);
  text[digits] = '\0';
  char canonical[kIdTextSize];
  return api::parseBookId(text, id) && api::formatBookId(id, canonical, sizeof(canonical)) == digits &&
         std::strcmp(canonical, text) == 0;
}

// Collects the ids of all book_<id>.json files. False when the directory
// cannot be listed to the end (a partial list would silently drop pushes).
[[gnu::noinline]] bool listStateFiles(PendingScan& scan) {
  scan.fileCount = 0;
  if (!Storage.exists(kStateDir)) return true;
  HalFile directory = Storage.open(kStateDir);
  if (!directory || !directory.isDirectory()) {
    directory.close();
    LOG_ERR("BFST", "Could not open %s", kStateDir);
    return false;
  }
  char name[40];  // our names are at most 25 bytes; longer ones are not ours
  bool capped = false;
  for (HalFile entry = directory.openNextFile(); entry; entry = directory.openNextFile()) {
    const bool isFile = !entry.isDirectory();
    const size_t length = entry.getName(name, sizeof(name));
    entry.close();
    uint64_t id = 0;
    if (!isFile || length == 0 || length >= sizeof(name) || !stateFileId(name, id)) continue;
    if (scan.fileCount == bookstate::kMaxScannedStates) {
      capped = true;
      break;
    }
    scan.files[scan.fileCount++] = id;
  }
  const bool complete = !directory.allocationFailed() && !directory.iterationFailed();
  directory.close();
  if (!complete) {
    LOG_ERR("BFST", "Listing %s failed", kStateDir);
    return false;
  }
  if (capped) {
    LOG_ERR("BFST", "Over %u book states: index rebuilt from the first ones", static_cast<unsigned>(scan.fileCount));
  }
  return true;
}

// Inserts by capture time (most recent first; ties keep scan order), keeping
// at most kMaxPendingIndex entries.
void keepRecent(PendingScan& scan, const uint64_t id, const int64_t capturedAt) {
  constexpr size_t kCapacity = bookstate::kMaxPendingIndex;
  size_t at = 0;
  while (at < scan.count && scan.capturedAt[at] >= capturedAt) ++at;
  if (at >= kCapacity) return;
  for (size_t i = scan.count < kCapacity ? scan.count : kCapacity - 1; i > at; --i) {
    scan.ids[i] = scan.ids[i - 1];
    scan.capturedAt[i] = scan.capturedAt[i - 1];
  }
  scan.ids[at] = id;
  scan.capturedAt[at] = capturedAt;
  if (scan.count < kCapacity) ++scan.count;
}

// Loads every listed state except `skipId` and keeps those with a push that
// may be delivered automatically.
[[gnu::noinline]] void collectPending(PendingScan& scan, const uint64_t skipId) {
  scan.count = 0;
  for (size_t i = 0; i < scan.fileCount; ++i) {
    const uint64_t id = scan.files[i];
    if (id == skipId || bookstate::load(id, scan.state) != bookstate::LoadStatus::Loaded) continue;
    if (scan.state.pending.present && !scan.state.notFound) keepRecent(scan, id, scan.state.pending.capturedEpoch);
  }
}

// Writes pending.json: `firstId` (0 = none) first, then `ids` without it.
[[gnu::noinline]] bool writeIndex(const uint64_t firstId, const uint64_t* ids, const size_t count) {
  JsonDocument next;
  next["v"] = kIndexSchemaVersion;
  JsonArray array = next["ids"].to<JsonArray>();
  char text[kIdTextSize];
  size_t kept = 0;
  if (firstId != 0 && api::formatBookId(firstId, text, sizeof(text)) > 0) {
    array.add(static_cast<const char*>(text));
    ++kept;
  }
  for (size_t i = 0; i < count && kept < bookstate::kMaxPendingIndex; ++i) {
    if (ids[i] == firstId || api::formatBookId(ids[i], text, sizeof(text)) == 0) continue;
    array.add(static_cast<const char*>(text));
    ++kept;
  }
  return writeSmallDoc(kPendingIndexPath, next);
}

// Removes an unrecoverable index and its transaction files (derived data:
// nothing is lost, the rebuild replaces it).
[[gnu::noinline]] bool discardIndexFiles() {
  const std::string backup = std::string(kPendingIndexPath) + ".bak";
  const std::string temporary = std::string(kPendingIndexPath) + ".tmp";
  bool ok = true;
  for (const char* file : {kPendingIndexPath, backup.c_str(), temporary.c_str()}) {
    if (Storage.exists(file) && !Storage.remove(file)) {
      LOG_ERR("BFST", "Could not remove %s", file);
      ok = false;
    }
  }
  return ok;
}

// The index is unreadable (Corrupt) or unrecoverable (Unavailable, then
// `discard`): rebuild it from the state files. `bookId` (0 = none) is skipped
// by the scan (its file is about to change) and listed first when `add`.
// The rebuilt ids are also copied to `out` when given.
[[gnu::noinline]] bool rebuildIndex(const uint64_t bookId, const bool add, const bool discard, uint64_t* out,
                                    const size_t capacity, size_t& outCount) {
  outCount = 0;
  LOG_ERR("BFST", "Rebuilding the pending index from the book states");
  const auto scan = makeUniqueNoThrow<PendingScan>();
  if (!scan) {
    LOG_ERR("BFST", "Out of memory for the pending index rebuild");
    return false;
  }
  if (!listStateFiles(*scan)) return false;
  collectPending(*scan, bookId);
  for (size_t i = 0; out && i < scan->count && outCount < capacity; ++i) out[outCount++] = scan->ids[i];
  if (discard && !discardIndexFiles()) return false;
  return writeIndex(add ? bookId : 0, scan->ids, scan->count);
}

// How updatePendingIndex() changes the entry of one book.
enum class IndexChange : uint8_t { Remove, AddFront, AddBack };

// Rewrites a readable (or missing) index with `bookId` moved to the front or
// the back, or removed.
[[gnu::noinline]] bool rewriteIndex(const JsonDocument& current, const bool readable, const uint64_t bookId,
                                    const IndexChange change) {
  JsonArrayConst existing;
  if (readable) existing = current["ids"].as<JsonArrayConst>();

  bool present = false;
  bool alreadyFirst = false;
  bool alreadyLast = false;
  size_t position = 0;
  for (JsonVariantConst value : existing) {
    uint64_t id = 0;
    const bool match = json::readBookId(value, id) && id == bookId;
    if (match) {
      present = true;
      alreadyFirst = position == 0;
    }
    alreadyLast = match;  // true only when the last readable entry matched
    ++position;
  }
  // Nothing to change (also: removing from a missing index).
  if (change == IndexChange::Remove && !present) return true;
  if (change == IndexChange::AddFront && alreadyFirst) return true;
  if (change == IndexChange::AddBack && present && alreadyLast) return true;

  JsonDocument next;
  next["v"] = kIndexSchemaVersion;
  JsonArray ids = next["ids"].to<JsonArray>();
  char text[kIdTextSize];
  size_t kept = 0;
  if (change == IndexChange::AddFront && api::formatBookId(bookId, text, sizeof(text)) > 0) {
    ids.add(static_cast<const char*>(text));
    ++kept;
  }
  // AddBack keeps a slot for `bookId` at the end.
  const size_t othersCap = bookstate::kMaxPendingIndex - (change == IndexChange::AddBack ? 1 : 0);
  for (JsonVariantConst value : existing) {
    uint64_t id = 0;
    if (kept >= othersCap) break;
    if (!json::readBookId(value, id) || id == bookId) continue;
    if (api::formatBookId(id, text, sizeof(text)) == 0) continue;
    ids.add(static_cast<const char*>(text));
    ++kept;
  }
  if (change == IndexChange::AddBack && api::formatBookId(bookId, text, sizeof(text)) > 0) {
    ids.add(static_cast<const char*>(text));
  }
  return writeSmallDoc(kPendingIndexPath, next);
}

// Moves `bookId` to the front or the back of pending.json, or removes it. An
// unreadable or unrecoverable index is rebuilt from the state files instead
// of being replaced by this one id (which would drop every other book).
[[gnu::noinline]] bool updatePendingIndex(const uint64_t bookId, const IndexChange change) {
  ReadStatus status = ReadStatus::Missing;
  {
    const auto scratch = json::makeBoundedDoc("BFST", kParseCap);
    if (!scratch) return false;
    status = readSmallDoc(kPendingIndexPath, scratch->doc);
    if (status == ReadStatus::Ok || status == ReadStatus::Missing) {
      return rewriteIndex(scratch->doc, status == ReadStatus::Ok, bookId, change);
    }
  }
  const bool add = change != IndexChange::Remove;
  size_t unused = 0;
  return rebuildIndex(bookId, add, status == ReadStatus::Unavailable, nullptr, 0, unused);
}

bool readLinkLog(JsonDocument& doc, JsonArrayConst& entries) {
  const ReadStatus status = readSmallDoc(kLinkLogPath, doc);
  if (status == ReadStatus::Corrupt || status == ReadStatus::Unavailable) return false;
  if (status == ReadStatus::Ok) entries = doc["entries"].as<JsonArrayConst>();
  return true;
}

// Rewrites unlinked.json without `hash`, optionally inserting it first with `epoch`.
bool rewriteLinkLog(const uint32_t hash, const bool insert, const int64_t epoch) {
  const auto scratch = json::makeBoundedDoc("BFST", kParseCap);
  if (!scratch) return false;
  JsonDocument& current = scratch->doc;
  JsonArrayConst entries;
  const bool readable = readLinkLog(current, entries);
  if (!insert) {
    bool present = false;
    for (JsonVariantConst entry : entries) present = present || entry["h"].as<uint32_t>() == hash;
    if (readable && !present) return true;
  }

  JsonDocument next;
  next["v"] = kIndexSchemaVersion;
  JsonArray out = next["entries"].to<JsonArray>();
  size_t kept = 0;
  if (insert) {
    JsonObject entry = out.add<JsonObject>();
    entry["h"] = hash;
    entry["t"] = epoch;
    ++kept;
  }
  for (JsonVariantConst entry : entries) {
    if (kept >= linklog::kMaxEntries) break;
    if (!entry["h"].is<uint32_t>() || !entry["t"].is<int64_t>() || entry["h"].as<uint32_t>() == hash) continue;
    JsonObject copy = out.add<JsonObject>();
    copy["h"] = entry["h"].as<uint32_t>();
    copy["t"] = entry["t"].as<int64_t>();
    ++kept;
  }
  return writeSmallDoc(kLinkLogPath, next);
}
}  // namespace

void PendingPush::clear() {
  present = false;
  chapterIndex = 0;
  pagePositionInBook = 0;
  percentage = 0;
  capturedEpoch = 0;
  cfi[0] = '\0';
}

// Field by field: `*this = BookState{}` may build a 2.3 KiB temporary on the
// stack in unoptimised builds.
void BookState::reset(const uint64_t id) {
  bookId = id;
  remoteUpdatedAt[0] = '\0';
  remoteCfiHash = 0;
  refused = false;
  refusedLocalCfi[0] = '\0';
  syncedCfi[0] = '\0';
  syncedLocalCfi[0] = '\0';
  landPending = false;
  pending.clear();
  conflict = false;
  notFound = false;
  hasEditionFp = false;
  editionFp = EditionFingerprint{};
  lastPullEpoch = 0;
}

namespace bookstate {

const char* loadStatusName(const LoadStatus status) {
  switch (status) {
    case LoadStatus::Loaded:
      return "loaded";
    case LoadStatus::Missing:
      return "missing";
    case LoadStatus::Corrupt:
      return "corrupt";
    case LoadStatus::Unavailable:
      return "unavailable";
  }
  return "unknown";
}

bool statePath(const uint64_t bookId, char* out, const size_t outSize) {
  if (!out || outSize == 0) return false;
  out[0] = '\0';
  if (bookId == 0) return false;
  const int n = std::snprintf(out, outSize, "%s/book_%llu.json", kStateDir, static_cast<unsigned long long>(bookId));
  if (n <= 0 || static_cast<size_t>(n) >= outSize) {
    out[0] = '\0';
    return false;
  }
  return true;
}

LoadStatus load(const uint64_t bookId, BookState& out) {
  out.reset(bookId);
  char path[kPathBufferSize];
  if (!statePath(bookId, path, sizeof(path))) {
    LOG_ERR("BFST", "Invalid book id for state load");
    return LoadStatus::Corrupt;
  }
  const auto scratch = json::makeBoundedDoc("BFST", kParseCap);
  if (!scratch) return LoadStatus::Unavailable;
  JsonDocument& doc = scratch->doc;
  const ReadStatus status = readSmallDoc(path, doc);
  if (status == ReadStatus::Missing) return LoadStatus::Missing;
  if (status == ReadStatus::Corrupt) return LoadStatus::Corrupt;
  if (status == ReadStatus::Unavailable) return LoadStatus::Unavailable;

  if (!readStateFields(doc.as<JsonObjectConst>(), bookId, out)) {
    LOG_ERR("BFST", "Discarding invalid state for book %llu", static_cast<unsigned long long>(bookId));
    out.reset(bookId);
    return LoadStatus::Corrupt;
  }
  return LoadStatus::Loaded;
}

bool save(const BookState& state, const PendingOrder order) {
  char path[kPathBufferSize];
  if (!statePath(state.bookId, path, sizeof(path))) {
    LOG_ERR("BFST", "Invalid book id for state save");
    return false;
  }
  char idText[kIdTextSize];
  api::formatBookId(state.bookId, idText, sizeof(idText));

  JsonDocument doc;
  stateToJson(state, idText, doc);

  if (state.pending.present && !state.notFound) {
    // Index first, and write nothing if that fails: a crash after indexing
    // leaves an index entry without a push (harmless), and the index never
    // misses a deliverable push that is on disk. The next capture retries
    // (the on-disk state still lacks this push).
    const IndexChange change = order == PendingOrder::Back ? IndexChange::AddBack : IndexChange::AddFront;
    if (!updatePendingIndex(state.bookId, change)) {
      LOG_ERR("BFST", "Pending index not updated for book %s: state not saved", idText);
      return false;
    }
    return writeSmallDoc(path, doc);
  }
  // No push to deliver automatically (none, or the id is gone): write, then unindex.
  if (!writeSmallDoc(path, doc)) return false;
  if (!updatePendingIndex(state.bookId, IndexChange::Remove)) {
    LOG_ERR("BFST", "Stale pending index entry for book %s", idText);
  }
  return true;
}

bool erase(const uint64_t bookId) {
  char path[kPathBufferSize];
  if (!statePath(bookId, path, sizeof(path))) return false;
  const std::string backup = std::string(path) + ".bak";
  const std::string temporary = std::string(path) + ".tmp";
  bool ok = true;
  for (const char* file : {static_cast<const char*>(path), backup.c_str(), temporary.c_str()}) {
    if (Storage.exists(file) && !Storage.remove(file)) {
      LOG_ERR("BFST", "Could not remove %s", file);
      ok = false;
    }
  }
  return updatePendingIndex(bookId, IndexChange::Remove) && ok;
}

bool wipeAll() {
  if (!Storage.exists(kStateDir)) return true;
  if (!Storage.removeDir(kStateDir) || Storage.exists(kStateDir)) {
    LOG_ERR("BFST", "Could not remove %s", kStateDir);
    return false;
  }
  return true;
}

size_t listPending(uint64_t* out, const size_t capacity) {
  if (!out || capacity == 0) return 0;
  ReadStatus status = ReadStatus::Missing;
  {
    const auto scratch = json::makeBoundedDoc("BFST", kParseCap);
    if (!scratch) return 0;
    JsonDocument& doc = scratch->doc;
    status = readSmallDoc(kPendingIndexPath, doc);
    if (status == ReadStatus::Missing) return 0;  // nothing was ever pending
    if (status == ReadStatus::Ok) {
      size_t count = 0;
      for (JsonVariantConst value : doc["ids"].as<JsonArrayConst>()) {
        if (count >= capacity) break;
        uint64_t id = 0;
        if (!json::readBookId(value, id)) continue;
        bool duplicate = false;
        for (size_t i = 0; i < count; ++i) duplicate = duplicate || out[i] == id;
        if (!duplicate) out[count++] = id;
      }
      return count;
    }
  }
  // Unreadable or unrecoverable index: rebuild it (and use the result even
  // if writing the repaired index fails).
  size_t count = 0;
  if (!rebuildIndex(0, false, status == ReadStatus::Unavailable, out, capacity, count)) {
    LOG_ERR("BFST", "Pending index not repaired");
  }
  return count;
}

}  // namespace bookstate

namespace linklog {

uint32_t pathHash(const char* bookPath) {
  uint32_t hash = 2166136261u;
  for (const char* p = bookPath ? bookPath : ""; *p; ++p) {
    hash ^= static_cast<unsigned char>(*p);
    hash *= 16777619u;
  }
  return hash;
}

bool shouldAttempt(const uint32_t pathHash, const int64_t nowEpoch) {
  const auto scratch = json::makeBoundedDoc("BFST", kParseCap);
  if (!scratch) return false;  // try again on a later book open
  JsonDocument& doc = scratch->doc;
  JsonArrayConst entries;
  if (!readLinkLog(doc, entries)) return true;  // an unreadable log must not block linking forever
  for (JsonVariantConst entry : entries) {
    if (!entry["h"].is<uint32_t>() || entry["h"].as<uint32_t>() != pathHash) continue;
    const int64_t last = entry["t"] | static_cast<int64_t>(0);
    if (nowEpoch <= 0) return false;
    if (last <= 0 || nowEpoch < last) return true;
    return nowEpoch - last >= kRetryAfterSeconds;
  }
  return true;
}

bool recordAttempt(const uint32_t pathHash, const int64_t nowEpoch) {
  return rewriteLinkLog(pathHash, true, nowEpoch > 0 ? nowEpoch : 0);
}

bool forget(const uint32_t pathHash) { return rewriteLinkLog(pathHash, false, 0); }

}  // namespace linklog

}  // namespace bookfusion
