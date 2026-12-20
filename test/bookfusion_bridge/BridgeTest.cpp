// BookFusion clipping bridge (UP-3): bookFusionApply() and bookFusionVisit() against the SD fake, the
// deletion-evidence hook of ClippingStore::mergeFromSync() (UP-1), and the tombstones a removal in the clipping
// list leaves (rehearsal F4). Crafted records only.
#include <HalStorage.h>
#include <uzlib.h>

#include <cassert>
#include <string>
#include <utility>
#include <vector>

#include "ClippingStore.h"
#include "activities/reader/ReadingStatsUtils.h"
#include "bookfusion/BookFusionHighlights.h"

bool ReadingStatsDate::isValid() const { return false; }
uint32_t readingStatsDayIndex(const ReadingStatsDate&) { return 0; }
void SyncPending::SessionMarker::mark(const std::string&, uint8_t) {}

// The evidence side of BookFusionHighlights.cpp: recorded, not written.
namespace bookfusion {
namespace hlsync {
std::vector<uint64_t> noted;
std::string ownPrefix;  // importKeyPrefix(): empty when the book has no highlight map
std::string importKeyPrefix(const ClippingStore&) { return ownPrefix; }
uint64_t evidenceFor(const ClippingStore&, const Clipping& clipping) { return 1000u + clipping.spineIndex; }
void evidenceForAll(const ClippingStore& store, std::vector<uint64_t>& out) {
  for (size_t i = 0; i < store.clippingCount(); ++i) out.push_back(evidenceFor(store, *store.clippingAt(i)));
}
void noteRemoved(const std::string&, const uint64_t* fps, const size_t count) {
  noted.insert(noted.end(), fps, fps + count);
}
}  // namespace hlsync
}  // namespace bookfusion

namespace {
constexpr char BOOK[] = "/book.epub";
constexpr char OWN[] = "00112233445566aabf";
ClippingStore& store = ClippingStore::getInstance();

template <class T>
void pod(std::string& out, T value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}
void string(std::string& out, const std::string& value) {
  pod(out, static_cast<uint32_t>(value.size()));
  out += value;
}
std::string path() {
  return "/.crosspoint/clippings/epub_" + std::to_string(uzlib_crc32(BOOK, sizeof(BOOK) - 1, 0)) + ".bin";
}
std::string bytes() {
  const auto& v = fake::files.at(path())->bytes;
  return {v.begin(), v.end()};
}
// A v7 store with two synced (scoped) records (`keys`, default: two clipping-server records).
std::string fixture(const std::vector<std::string>& keys = {"0123456789abcdefzero", "0123456789abcdefone1"}) {
  std::string out;
  pod(out, uint8_t(7));
  pod(out, static_cast<uint16_t>(keys.size()));
  string(out, "Title");
  string(out, "Author");
  string(out, BOOK);
  pod(out, uint16_t(0));  // no tombstones
  for (uint16_t i = 0; i < keys.size(); ++i) {
    for (uint16_t x : {i, uint16_t(0), uint16_t(0), uint16_t(1), uint16_t(0), uint16_t(2), uint16_t(3), uint16_t(0)})
      pod(out, x);
    pod(out, uint32_t(0));
    pod(out, uint32_t(123));
    pod(out, uint16_t(UINT16_MAX));
    pod(out, uint32_t(UINT32_MAX));
    pod(out, uint32_t(UINT32_MAX));
    string(out, keys[i]);
    pod(out, uint8_t(3));
    out.append(CLIPPING_CHAPTER_TITLE_MAX, '\0');
    pod(out, uint16_t(7));
    out += "passage";
  }
  return out;
}
bool load() { return store.loadForBook(BOOK, "Title", "Author", "epub"); }
void reset() {
  store.unload();
  fake::reset();
  bookfusion::hlsync::noted.clear();
  bookfusion::hlsync::ownPrefix.clear();
}

using Seen = std::vector<std::pair<std::string, std::string>>;
Seen visit() {
  Seen seen;
  const bool ok =
      store.bookFusionVisit([](void* context, size_t, const Clipping&, const std::string& key,
                               const std::string& text) { static_cast<Seen*>(context)->emplace_back(key, text); },
                            &seen);
  assert(ok);
  return seen;
}

ClippingStore::BookFusionImport import(const std::string& text, uint32_t id) {
  ClippingStore::BookFusionImport item;
  item.clipping.spineIndex = 1;
  item.clipping.sourceStart = 5;
  item.clipping.sourceEnd = 5 + static_cast<uint32_t>(text.size());
  item.clipping.timestamp = 1700000000;
  item.clipping.pageCount = 1001;
  item.clipping.startPage = item.clipping.endPage = 250;
  item.text = text;
  item.key = std::string(OWN) + std::to_string(id);
  return item;
}
}  // namespace

int main() {
  // Removal plus import in one rewrite; the removed synced record leaves a tombstone.
  reset();
  fake::add(path(), fixture());
  assert(load());
  assert((visit() == Seen{{"0123456789abcdefzero", "passage"}, {"0123456789abcdefone1", "passage"}}));
  assert(store.bookFusionApply({0}, {import("imported text", 4242)}, OWN));
  const Seen expected{{"0123456789abcdefone1", "passage"}, {std::string(OWN) + "4242", "imported text"}};
  assert(visit() == expected);
  assert(store.clippingAt(1)->scoped && store.clippingAt(1)->pageCount == 1001);
  assert(bytes().find("0123456789abcdefzero") != std::string::npos);  // tombstone persisted
  store.unload();
  assert(load());
  assert(visit() == expected);  // survives a reload
  assert(!fake::files.contains(path() + ".bfs"));

  // Removing our own import leaves no tombstone (BookFusion is told through the highlight map).
  assert(store.bookFusionApply({1}, {}, OWN));
  assert(store.clippingCount() == 1);
  assert(bytes().find(std::string(OWN) + "4242") == std::string::npos);

  // A failed write changes neither SD nor the index.
  const std::string saved = bytes();
  fake::failWrite = 0;
  assert(!store.bookFusionApply({0}, {import("other", 7)}, OWN));
  assert(store.clippingCount() == 1 && bytes() == saved);
  assert((visit() == Seen{{"0123456789abcdefone1", "passage"}}));
  assert(!fake::files.contains(path() + ".bfs"));

  // Guards: out-of-range removal and an empty import are refused without a change.
  assert(!store.bookFusionApply({5}, {}, OWN));
  assert(!store.bookFusionApply({}, {import("", 8)}, OWN));
  assert(store.clippingCount() == 1 && bytes() == saved);

  // UP-1: a deletion from the clipping server leaves BookFusion deletion evidence once it is saved.
  reset();
  fake::add(path(), fixture());
  Clipping remote;
  assert(ClippingStore::mergeFromSync(BOOK, remote, "passage", "0123456789abcdefone1", true));
  assert((bookfusion::hlsync::noted == std::vector<uint64_t>{1001}));
  assert(load() && store.clippingCount() == 1);
  // ... and none when the save fails.
  reset();
  fake::add(path(), fixture());
  fake::failWrite = 0;
  assert(!ClippingStore::mergeFromSync(BOOK, remote, "passage", "0123456789abcdefone1", true));
  assert(bookfusion::hlsync::noted.empty());

  // F4: removing a BookFusion import of this book in the clipping list leaves no clipping-sync tombstone (the
  // highlight map and the evidence carry that deletion); a clipping-server record still leaves one.
  const std::string importKey = std::string(OWN) + "4242";
  const std::string otherAccount = "ffeeddccbbaa9988bf4242";
  reset();
  bookfusion::hlsync::ownPrefix = OWN;
  fake::add(path(), fixture({importKey, "0123456789abcdefone1", otherAccount}));
  assert(load() && store.clippingCount() == 3);
  assert(store.removeClippingAt(0));
  assert(bytes().find(importKey) == std::string::npos);
  assert((bookfusion::hlsync::noted == std::vector<uint64_t>{1000}));  // its deletion evidence is written
  assert(store.removeClippingAt(0));
  assert(bytes().find("0123456789abcdefone1") != std::string::npos);  // tombstone kept
  assert(store.removeClippingAt(0));
  assert(bytes().find(otherAccount) != std::string::npos);  // not this book's import: tombstone kept
  store.unload();
  assert(load() && store.clippingCount() == 0);
  // Without a highlight map (no prefix) every scoped record keeps its tombstone, as upstream.
  reset();
  fake::add(path(), fixture({importKey, "0123456789abcdefone1"}));
  assert(load() && store.removeClippingAt(0));
  assert(bytes().find(importKey) != std::string::npos);
  // clearAll(): the same rule for every record.
  reset();
  bookfusion::hlsync::ownPrefix = OWN;
  fake::add(path(), fixture({importKey, "0123456789abcdefone1"}));
  assert(load());
  store.clearAll();
  assert(store.clippingCount() == 0);
  assert(bytes().find(importKey) == std::string::npos);
  assert(bytes().find("0123456789abcdefone1") != std::string::npos);
  reset();
  return 0;
}
