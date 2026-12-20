// ClippingStore members used by BookFusion highlight sync (declared under CROSSINK_BOOKFUSION in
// ClippingStore.h). Kept here so the upstream file only carries the declarations and two small hooks.
//
// Format coupling: keyLead()/readRecordKey() mirror ClippingStore.cpp readStoredKey(), and the record tails
// written by bookFusionApply() mirror the tail writeToFile() writes (key, flags, chapter title, text length,
// text). A merge that changes the clipping record format must change this file too; test/bookfusion_bridge
// round-trips both against the upstream reader.

#include "ClippingStore.h"

#if CROSSINK_BOOKFUSION

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr const char* TAG = "BFHL";
constexpr size_t kCopyChunk = 1024;

// The key sits right before the record's flags byte, chapter title and text length (see writeToFile()).
size_t keyLead(const Clipping& clip) {
  return clip.syncKeyLength + 1 + sizeof(clip.chapterTitle) + sizeof(clip.textLength);
}

bool readRecordKey(HalFile& file, const Clipping& clip, std::string& key) {
  key.resize(clip.syncKeyLength);
  if (key.empty()) return true;
  const size_t lead = keyLead(clip);
  return clip.textOffset >= lead && file.seek(clip.textOffset - lead) &&
         file.read(key.data(), key.size()) == static_cast<int>(key.size());
}

bool copyFile(const std::string& from, HalFile& to) {
  HalFile in;
  if (!Storage.openFileForRead(TAG, from, in)) return false;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(kCopyChunk);
  if (!buffer) {
    in.close();
    return false;
  }
  bool ok = true;
  while (ok) {
    const int got = in.read(buffer.get(), kCopyChunk);
    if (got < 0) ok = false;
    if (got <= 0) break;
    ok = to.write(buffer.get(), static_cast<size_t>(got)) == static_cast<size_t>(got);
  }
  in.close();
  return ok;
}
}  // namespace

bool ClippingStore::bookFusionVisit(const BookFusionVisitFn fn, void* context) const {
  if (!loaded || !fn) return false;
  if (clippings.empty()) return true;
  HalFile file;
  if (!Storage.openFileForRead(TAG, storeFilePath, file)) return false;
  std::string key;
  std::string text;
  bool ok = true;
  for (size_t i = 0; i < clippings.size() && ok; ++i) {
    const Clipping& clip = clippings[i];
    text.resize(clip.textLength);
    ok = readRecordKey(file, clip, key) &&
         (text.empty() ||
          (file.seek(clip.textOffset) && file.read(text.data(), text.size()) == static_cast<int>(text.size())));
    if (ok) fn(context, i, clip, key, text);
  }
  file.close();
  if (!ok) LOG_ERR(TAG, "Clipping read failed during highlight snapshot");
  return ok;
}

bool ClippingStore::bookFusionKey(const size_t index, std::string& key) const {
  key.clear();
  if (!loaded || index >= clippings.size()) return false;
  const Clipping& clip = clippings[index];
  if (clip.syncKeyLength == 0) return true;
  HalFile file;
  if (!Storage.openFileForRead(TAG, storeFilePath, file)) return false;
  const bool ok = readRecordKey(file, clip, key);
  file.close();
  if (!ok) LOG_ERR(TAG, "Clipping key read failed");
  return ok;
}

bool ClippingStore::bookFusionApply(const std::vector<uint16_t>& removals, const std::vector<BookFusionImport>& imports,
                                    const std::string& ownPrefix) {
  if (!loaded) {
    LOG_ERR(TAG, "Highlight apply: clipping store not loaded");
    return false;
  }
  std::vector<uint16_t> order(removals);
  std::sort(order.begin(), order.end(), [](const uint16_t a, const uint16_t b) { return a > b; });
  order.erase(std::unique(order.begin(), order.end()), order.end());
  if (!order.empty() && order.front() >= clippings.size()) {
    LOG_ERR(TAG, "Highlight apply: removal index %u out of range", static_cast<unsigned>(order.front()));
    return false;
  }
  if (clippings.size() - order.size() + imports.size() > CLIPPING_MAX_PER_BOOK) {
    LOG_ERR(TAG, "Highlight apply: more than %u clippings", static_cast<unsigned>(CLIPPING_MAX_PER_BOOK));
    return false;
  }
  for (const auto& item : imports) {
    if (item.text.empty() || item.text.size() > CLIPPING_TEXT_MAX || item.key.size() > UINT8_MAX) {
      LOG_ERR(TAG, "Highlight apply: invalid import");
      return false;
    }
  }

  // Everything below is undone on failure.
  ClippingRecords previous;
  if (!previous.reserve(std::max<size_t>(clippings.size(), 1))) {
    LOG_ERR(TAG, "OOM: highlight apply snapshot");
    return false;
  }
  for (size_t i = 0; i < clippings.size(); ++i) previous.push_back(clippings[i]);
  const std::vector<std::string> previousIds = deletedIds;
  const bool wasDirty = dirty;
  const auto rollback = [&]() {
    clippings = std::move(previous);
    deletedIds = previousIds;
    dirty = wasDirty;
  };

  // Tombstones of our own imports (from an older build) are dropped first: they do not count to the cap.
  if (!ownPrefix.empty()) {
    deletedIds.erase(
        std::remove_if(deletedIds.begin(), deletedIds.end(),
                       [&](const std::string& id) { return id.compare(0, ownPrefix.size(), ownPrefix) == 0; }),
        deletedIds.end());
  }
  // A removed record that another sync knows (scoped) leaves a tombstone, as removeClippingAt() does,
  // except our own imports: BookFusion is told through the highlight map, not through a tombstone.
  bool tombstones = false;
  if (!order.empty()) {
    HalFile file;
    if (!Storage.openFileForRead(TAG, storeFilePath, file)) {
      rollback();
      return false;
    }
    std::string key;
    for (const uint16_t index : order) {
      const Clipping& clip = clippings[index];
      if (!clip.scoped) continue;
      if (!readRecordKey(file, clip, key)) {
        file.close();
        rollback();
        LOG_ERR(TAG, "Highlight apply: clipping key read failed");
        return false;
      }
      if (!ownPrefix.empty() && key.compare(0, ownPrefix.size(), ownPrefix) == 0) continue;
      if (deletedIds.size() >= CLIPPING_MAX_PER_BOOK) {
        file.close();
        rollback();
        LOG_ERR(TAG, "Too many pending clipping deletions for a highlight sync");
        return false;
      }
      deletedIds.push_back(key);
      tombstones = true;
    }
    file.close();
  }
  for (const uint16_t index : order) clippings.erase(clippings.begin() + index);

  // New records: a staging copy of the store plus the new keys and texts, laid out like a record tail,
  // so one writeToFile() copies old and new texts alike (no rewrite per import, M7).
  const std::string staging = storeFilePath + ".bfs";
  bool ok = true;
  if (!imports.empty()) {
    HalFile out;
    if (Storage.exists(staging.c_str())) Storage.remove(staging.c_str());
    ok = Storage.openFileForWrite(TAG, staging, out);
    if (ok && Storage.exists(storeFilePath.c_str())) ok = copyFile(storeFilePath, out);
    for (size_t i = 0; ok && i < imports.size(); ++i) {
      const BookFusionImport& item = imports[i];
      Clipping clip = item.clipping;
      clip.textLength = static_cast<uint16_t>(item.text.size());
      clip.syncKeyLength = static_cast<uint8_t>(item.key.size());
      clip.scoped = true;
      clip.uploaded = false;
      clip.layoutSignature = 0;
      clip.resolvedLayoutBoundaries = 0;
      const uint8_t flags = 2;
      ok = out.write(reinterpret_cast<const uint8_t*>(item.key.data()), item.key.size()) == item.key.size() &&
           out.write(&flags, 1) == 1 &&
           out.write(reinterpret_cast<const uint8_t*>(clip.chapterTitle), sizeof(clip.chapterTitle)) ==
               sizeof(clip.chapterTitle) &&
           out.write(reinterpret_cast<const uint8_t*>(&clip.textLength), sizeof(clip.textLength)) ==
               sizeof(clip.textLength);
      if (!ok) break;
      clip.textOffset = static_cast<uint32_t>(out.position());
      ok = out.write(reinterpret_cast<const uint8_t*>(item.text.data()), item.text.size()) == item.text.size() &&
           clippings.push_back(clip);
    }
    if (out) ok = out.close() && ok;
  }
  dirty = true;
  if (ok) {
    Rewrite rewrite;
    if (!imports.empty()) rewrite.sourcePath = &staging;
    ok = writeToFile(rewrite);
  }
  if (Storage.exists(staging.c_str())) Storage.remove(staging.c_str());
  if (!ok) {
    LOG_ERR(TAG, "Highlight import/removal not saved: %s", storeFilePath.c_str());
    rollback();
    return false;
  }
  dirty = false;
  if (tombstones) pendingSync.mark(bookFilePath, SyncPending::CLIPPINGS_BIT);
  return true;
}

#endif  // CROSSINK_BOOKFUSION
