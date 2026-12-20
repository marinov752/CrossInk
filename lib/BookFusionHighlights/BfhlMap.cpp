#include "BfhlMap.h"

#include <algorithm>

#include <cstring>

#include "BfhlText.h"

namespace bookfusion {
namespace hl {
namespace {

// The format in the field. A change of layout needs a new version AND a reader that converts version 1
// files: firmware that only knows the new version would find every book's map "unsupported" (kept, but not
// synced). An older firmware meeting a newer file leaves it alone (MapDecode::Unsupported).
constexpr char kMagic[4] = {'B', 'F', 'H', '1'};
constexpr uint8_t kVersion = 1;
constexpr uint8_t kHasNote = 1u << 0;
constexpr uint8_t kHasPayload = 1u << 1;
const std::string kEmpty;

template <typename T>
void put(std::string& out, const T value) {
  for (size_t i = 0; i < sizeof(T); ++i)
    out.push_back(static_cast<char>((static_cast<uint64_t>(value) >> (8 * i)) & 0xFF));
}

void putString(std::string& out, const std::string& s) {
  const size_t length = s.size() > UINT16_MAX ? UINT16_MAX : s.size();
  put<uint16_t>(out, static_cast<uint16_t>(length));
  out.append(s.data(), length);
}

class In {
 public:
  In(const uint8_t* data, size_t size) : data_(data), size_(size) {}
  template <typename T>
  bool get(T& value) {
    if (pos_ + sizeof(T) > size_) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < sizeof(T); ++i) v |= static_cast<uint64_t>(data_[pos_ + i]) << (8 * i);
    value = static_cast<T>(v);
    pos_ += sizeof(T);
    return true;
  }
  bool getString(std::string& s, const size_t max) {
    uint16_t length = 0;
    if (!get(length) || length > max || pos_ + length > size_) return false;
    s.assign(reinterpret_cast<const char*>(data_ + pos_), length);
    pos_ += length;
    return true;
  }
  bool bytes(void* out, size_t n) {
    if (pos_ + n > size_) return false;
    memcpy(out, data_ + pos_, n);
    pos_ += n;
    return true;
  }
  bool atEnd() const { return pos_ == size_; }

 private:
  const uint8_t* data_;
  size_t size_;
  size_t pos_ = 0;
};

uint32_t evidenceCheck(const uint64_t fp, const uint32_t epoch) {
  uint32_t hash = 0x811C9DC5u;
  for (int i = 0; i < 8; ++i) {
    hash ^= static_cast<uint8_t>(fp >> (8 * i));
    hash *= 0x01000193u;
  }
  for (int i = 0; i < 4; ++i) {
    hash ^= static_cast<uint8_t>(epoch >> (8 * i));
    hash *= 0x01000193u;
  }
  return hash;
}

}  // namespace

void Map::clear() {
  header = MapHeader{};
  entries.clear();
  texts.clear();
}

int Map::findRemote(const uint32_t remoteId) const {
  if (remoteId == 0) return -1;
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].remoteId == remoteId && static_cast<uint8_t>(entries[i].state) != 0xFF) return static_cast<int>(i);
  }
  return -1;
}

int Map::findLocal(const uint64_t fp) const {
  if (fp == 0) return -1;
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].localFp == fp && static_cast<uint8_t>(entries[i].state) != 0xFF) return static_cast<int>(i);
  }
  return -1;
}

EntryText& Map::textOf(MapEntry& entry) {
  if (entry.text < 0 || static_cast<size_t>(entry.text) >= texts.size()) {
    texts.emplace_back();
    entry.text = static_cast<int32_t>(texts.size() - 1);
  }
  return texts[static_cast<size_t>(entry.text)];
}

const EntryText* Map::textPtr(const MapEntry& entry) const {
  if (entry.text < 0 || static_cast<size_t>(entry.text) >= texts.size()) return nullptr;
  return &texts[static_cast<size_t>(entry.text)];
}

const std::string& Map::noteOf(const MapEntry& entry) const {
  const EntryText* t = textPtr(entry);
  return t ? t->note : kEmpty;
}

uint32_t Map::localNoteHash(const MapEntry& entry) const { return noteHash(noteOf(entry)); }

void Map::setNote(MapEntry& entry, const std::string& note) {
  if (note.empty() && entry.text < 0) return;
  textOf(entry).note = note;
}

void Map::dropPayload(MapEntry& entry) {
  if (entry.text < 0) return;
  EntryText& t = texts[static_cast<size_t>(entry.text)];
  t.quote.clear();
  t.quote.shrink_to_fit();
  t.prefix.clear();
  t.suffix.clear();
  t.title.clear();
}

void Map::compact() {
  std::vector<EntryText> kept;
  kept.reserve(texts.size());
  size_t w = 0;
  for (size_t r = 0; r < entries.size(); ++r) {
    MapEntry e = entries[r];
    if (static_cast<uint8_t>(e.state) == 0xFF) continue;
    if (e.text >= 0 && static_cast<size_t>(e.text) < texts.size()) {
      EntryText& t = texts[static_cast<size_t>(e.text)];
      if (t.note.empty() && t.quote.empty() && t.prefix.empty() && t.suffix.empty() && t.title.empty()) {
        e.text = -1;
      } else {
        kept.push_back(std::move(t));
        e.text = static_cast<int32_t>(kept.size() - 1);
      }
    } else {
      e.text = -1;
    }
    entries[w++] = e;
  }
  entries.resize(w);
  texts = std::move(kept);
}

bool Map::encode(std::string& out) const {
  out.clear();
  out.reserve(64 + entries.size() * 56);
  out.append(kMagic, 4);
  put<uint8_t>(out, kVersion);
  put<uint8_t>(out, kPlacerVersion);
  put<uint16_t>(out, header.pushFailures);  // was reserved (0): old files read as no failures
  put<uint32_t>(out, static_cast<uint32_t>(entries.size()));
  put<uint64_t>(out, static_cast<uint64_t>(header.accountId));
  put<uint64_t>(out, header.bookId);
  put<uint32_t>(out, header.editionFp);
  put<uint32_t>(out, header.listGen);
  put<uint32_t>(out, header.generation);
  put<uint8_t>(out, header.flags);
  put<uint8_t>(out, header.suspiciousStreak);
  put<uint16_t>(out, header.suspiciousMissing);
  for (const MapEntry& e : entries) {
    if (static_cast<uint8_t>(e.state) == 0xFF) continue;
    put<uint64_t>(out, e.localFp);
    put<uint32_t>(out, e.remoteId);
    put<uint32_t>(out, e.bfStart);
    put<uint32_t>(out, e.bfEnd);
    put<uint32_t>(out, e.baseNote);
    put<uint32_t>(out, e.baseColour);
    put<uint32_t>(out, e.localColour);
    put<uint32_t>(out, e.remoteUpdatedAt);
    put<uint32_t>(out, e.addedAt);
    put<uint16_t>(out, e.chapter);
    put<uint16_t>(out, e.flags);
    put<uint8_t>(out, static_cast<uint8_t>(e.state));
    put<uint8_t>(out, static_cast<uint8_t>(e.reason));
    put<uint8_t>(out, e.missCount);
    put<uint8_t>(out, e.placerVersion);
    const EntryText* t = textPtr(e);
    uint8_t mask = 0;
    if (t && !t->note.empty()) mask |= kHasNote;
    if (t && !t->quote.empty()) mask |= kHasPayload;
    put<uint8_t>(out, mask);
    if (mask & kHasNote) putString(out, t->note);
    if (mask & kHasPayload) {
      putString(out, t->quote);
      putString(out, t->prefix);
      putString(out, t->suffix);
      putString(out, t->title);
    }
  }
  return true;
}

MapDecode Map::read(const uint8_t* data, const size_t size) {
  clear();
  In in(data, size);
  char magic[4];
  uint8_t version = 0, placer = 0;
  uint16_t reserved = 0;
  uint32_t count = 0;
  uint64_t account = 0;
  if (!in.bytes(magic, 4) || memcmp(magic, kMagic, 3) != 0 || !in.get(version)) return MapDecode::Corrupt;
  // A map file, but not this layout: written by another firmware version.
  if (magic[3] != kMagic[3] || version != kVersion) return MapDecode::Unsupported;
  if (!in.get(placer) || !in.get(reserved) || !in.get(count) || count > kMaxRemote + 2 * 256 || !in.get(account) ||
      !in.get(header.bookId) || !in.get(header.editionFp) || !in.get(header.listGen) || !in.get(header.generation) ||
      !in.get(header.flags) || !in.get(header.suspiciousStreak) || !in.get(header.suspiciousMissing)) {
    clear();
    return MapDecode::Corrupt;
  }
  header.accountId = static_cast<int64_t>(account);
  header.pushFailures = static_cast<uint8_t>(reserved > UINT8_MAX ? UINT8_MAX : reserved);
  entries.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    MapEntry e;
    uint8_t state = 0, reason = 0, mask = 0;
    if (!in.get(e.localFp) || !in.get(e.remoteId) || !in.get(e.bfStart) || !in.get(e.bfEnd) || !in.get(e.baseNote) ||
        !in.get(e.baseColour) || !in.get(e.localColour) || !in.get(e.remoteUpdatedAt) || !in.get(e.addedAt) ||
        !in.get(e.chapter) || !in.get(e.flags) || !in.get(state) || !in.get(reason) || !in.get(e.missCount) ||
        !in.get(e.placerVersion) || !in.get(mask)) {
      clear();
      return MapDecode::Corrupt;
    }
    if (state > static_cast<uint8_t>(PairState::Alias)) {
      clear();  // the list of states is append-only: a later firmware wrote this one
      return MapDecode::Unsupported;
    }
    e.state = static_cast<PairState>(state);
    e.reason = static_cast<Reason>(reason);
    if (mask & (kHasNote | kHasPayload)) {
      EntryText t;
      if ((mask & kHasNote) && !in.getString(t.note, kMaxTextBytes)) {
        clear();
        return MapDecode::Corrupt;
      }
      if ((mask & kHasPayload) && (!in.getString(t.quote, kMaxTextBytes) || !in.getString(t.prefix, kContextBytes) ||
                                   !in.getString(t.suffix, kContextBytes) || !in.getString(t.title, 255))) {
        clear();
        return MapDecode::Corrupt;
      }
      texts.push_back(std::move(t));
      e.text = static_cast<int32_t>(texts.size() - 1);
    }
    entries.push_back(e);
  }
  if (!in.atEnd()) {
    clear();
    return MapDecode::Corrupt;
  }
  return MapDecode::Ok;
}

StoredCopy checkStoredCopy(ByteSource& source, const size_t size, const ChecksumFn checksum) {
  if (size < sizeof(uint32_t)) return StoredCopy::Corrupt;
  uint8_t buffer[128];
  uint32_t running = 0;
  size_t remaining = size - sizeof(uint32_t);
  while (remaining > 0) {
    const size_t chunk = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
    if (source.read(buffer, chunk) != chunk) return StoredCopy::Unreadable;
    running = checksum(buffer, chunk, running);
    remaining -= chunk;
  }
  uint32_t stored = 0;
  if (source.read(buffer, sizeof(stored)) != sizeof(stored)) return StoredCopy::Unreadable;
  memcpy(&stored, buffer, sizeof(stored));
  return stored == running ? StoredCopy::Good : StoredCopy::Corrupt;
}

MapFile unopenedMapFile(const StoredCopy file, const StoredCopy backup, const StoredCopy temp) {
  bool corrupt = false;
  for (const StoredCopy copy : {file, backup, temp}) {
    if (copy == StoredCopy::Unreadable || copy == StoredCopy::Good) return MapFile::Unavailable;
    corrupt = corrupt || copy == StoredCopy::Corrupt;
  }
  return corrupt ? MapFile::Damaged : MapFile::Unavailable;
}

MapOpen mapOpenPolicy(const MapFile file, const MapHeader& header, const int64_t accountId, const uint64_t bookId) {
  switch (file) {
    case MapFile::Loaded:
      if (header.bookId != bookId) return MapOpen::SetAside;  // another book's state under this name
      return header.accountId == accountId ? MapOpen::Use : MapOpen::StartOver;
    case MapFile::Missing:
      return MapOpen::StartOver;
    case MapFile::Damaged:
      return MapOpen::SetAside;
    case MapFile::Unavailable:
    case MapFile::Unsupported:
      break;
  }
  return MapOpen::Refuse;
}

bool mapStillCurrent(const MapFile before, const uint32_t generationBefore, const int64_t accountBefore,
                     const MapFile now, const MapHeader& nowHeader) {
  if (before == MapFile::Missing) return now == MapFile::Missing;
  if (before != MapFile::Loaded || now != MapFile::Loaded) return false;
  return nowHeader.generation == generationBefore && nowHeader.accountId == accountBefore;
}

NoteAccess noteAccess(const Map& map, const MapEntry& entry, const size_t maxEditBytes) {
  NoteAccess access;
  access.deviceOnly = entry.state == PairState::LocalOnly && entry.reason != Reason::None;
  const bool synced =
      entry.state == PairState::Paired || entry.state == PairState::Creating || entry.state == PairState::LocalOnly;
  const std::string& note = map.noteOf(entry);
  access.editable = synced && !entry.has(kFlagNoteReadOnly) && !entry.has(kFlagLocalDeleted) &&
                    !entry.has(kFlagNoteConflict) && note.find('\n') == std::string::npos &&
                    note.size() <= maxEditBytes;
  return access;
}

bool editLocalNote(Map& map, MapEntry& entry, const std::string& note) {
  // A merge that was too long: BookFusion holds the other note. Saving here would send this one over it.
  if (entry.has(kFlagNoteConflict)) return false;
  map.setNote(entry, note);
  entry.set(kFlagNoteRejected, false);  // a new text: BookFusion is asked again
  if (entry.state == PairState::LocalOnly) entry.reason = Reason::None;
  return true;
}

bool Map::hasPushWork() const {
  if (header.flags & kMapFlagEditionRefused) return false;
  for (const MapEntry& e : entries) {
    switch (e.state) {
      case PairState::Creating: {
        // A create waits for an edition check (R6); a removed create that may have landed does not.
        if (e.has(kFlagLocalDeleted)) {
          if (e.maybeSent()) return true;
          break;
        }
        const EntryText* t = textPtr(e);
        if (t && !t->quote.empty() && (header.flags & kMapFlagEditionChecked)) return true;
        break;
      }
      case PairState::Paired:
        if (e.has(kFlagLocalDeleted)) return true;
        if (e.has(kFlagAwaitList)) break;  // R2: a PATCH BookFusion side-stepped waits for a list
        if (e.baseNote != kUnknown && !e.has(kFlagNoteConflict) && !e.has(kFlagNoteReadOnly) &&
            !e.has(kFlagNoteRejected) && localNoteHash(e) != e.baseNote) {
          return true;
        }
        if (e.has(kFlagColourSet) && e.baseColour != kUnknown && e.localColour != e.baseColour) return true;
        break;
      default:
        break;
    }
  }
  return false;
}

bool decodePending(const uint8_t* data, const size_t size, std::vector<uint64_t>& out) {
  out.clear();
  if (!data || size < 2) return false;
  const size_t count = static_cast<size_t>(data[0]) | (static_cast<size_t>(data[1]) << 8);
  if (count > kMaxPendingBooks || size != 2 + count * 8) return false;
  out.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    uint64_t id = 0;
    for (size_t b = 0; b < 8; ++b) id |= static_cast<uint64_t>(data[2 + i * 8 + b]) << (8 * b);
    if (id == 0 || std::find(out.begin(), out.end(), id) != out.end()) {
      out.clear();
      return false;
    }
    out.push_back(id);
  }
  return true;
}

void encodePending(const std::vector<uint64_t>& ids, std::string& out) {
  const size_t count = ids.size() < kMaxPendingBooks ? ids.size() : kMaxPendingBooks;
  out.clear();
  out.reserve(2 + count * 8);
  out.push_back(static_cast<char>(count & 0xFF));
  out.push_back(static_cast<char>((count >> 8) & 0xFF));
  for (size_t i = 0; i < count; ++i) {
    for (size_t b = 0; b < 8; ++b) out.push_back(static_cast<char>((ids[i] >> (8 * b)) & 0xFF));
  }
}

bool pendingAdd(std::vector<uint64_t>& ids, const uint64_t bookId) {
  if (bookId == 0 || ids.size() >= kMaxPendingBooks || std::find(ids.begin(), ids.end(), bookId) != ids.end()) {
    return false;
  }
  ids.push_back(bookId);
  return true;
}

bool pendingRemove(std::vector<uint64_t>& ids, const uint64_t bookId) {
  const auto it = std::find(ids.begin(), ids.end(), bookId);
  if (it == ids.end()) return false;
  ids.erase(it);
  return true;
}

bool pendingToBack(std::vector<uint64_t>& ids, const uint64_t bookId) {
  if (bookId == 0) return false;
  const auto it = std::find(ids.begin(), ids.end(), bookId);
  if (it == ids.end()) return pendingAdd(ids, bookId);
  if (it + 1 == ids.end()) return false;
  std::rotate(it, it + 1, ids.end());
  return true;
}

bool mapFileBookId(const char* name, uint64_t& bookId) {
  bookId = 0;
  if (!name || name[0] != 'b') return false;
  size_t at = 1;
  if (name[at] < '1' || name[at] > '9') return false;  // no id 0, no leading zero
  uint64_t value = 0;
  size_t digits = 0;
  for (; name[at] >= '0' && name[at] <= '9'; ++at, ++digits) {
    const uint64_t digit = static_cast<uint64_t>(name[at] - '0');
    if (digits >= 20 || value > (UINT64_MAX - digit) / 10) return false;
    value = value * 10 + digit;
  }
  if (name[at] != '.' || name[at + 1] != 'm' || name[at + 2] != 'a' || name[at + 3] != 'p' || name[at + 4] != '\0') {
    return false;
  }
  bookId = value;
  return true;
}

void encodeEvidence(const Evidence& evidence, uint8_t out[16]) {
  for (int i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(evidence.fp >> (8 * i));
  for (int i = 0; i < 4; ++i) out[8 + i] = static_cast<uint8_t>(evidence.epoch >> (8 * i));
  const uint32_t check = evidenceCheck(evidence.fp, evidence.epoch);
  for (int i = 0; i < 4; ++i) out[12 + i] = static_cast<uint8_t>(check >> (8 * i));
}

bool decodeEvidence(const uint8_t in[16], Evidence& out) {
  out = Evidence{};
  uint32_t check = 0;
  for (int i = 0; i < 8; ++i) out.fp |= static_cast<uint64_t>(in[i]) << (8 * i);
  for (int i = 0; i < 4; ++i) out.epoch |= static_cast<uint32_t>(in[8 + i]) << (8 * i);
  for (int i = 0; i < 4; ++i) check |= static_cast<uint32_t>(in[12 + i]) << (8 * i);
  return out.fp != 0 && check == evidenceCheck(out.fp, out.epoch);
}

}  // namespace hl
}  // namespace bookfusion
