#include "BookFusionSidecar.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <PersistableStore.h>

#include <cstring>

#include "BookFusionApi.h"
#include "BookFusionJson.h"

namespace bookfusion {
namespace sidecar {

namespace {
constexpr size_t kParseCap = 12 * 1024;

bool isTitleLinkSource(JsonVariantConst value) {
  return value.is<const char*>() && std::strcmp(value.as<const char*>(), kTitleLinkSource) == 0;
}

// Reads and parses the whole sidecar (unfiltered: a merge must keep every field).
[[gnu::noinline]] ReadStatus readDoc(const std::string& path, JsonDocument& doc) {
  if (!Storage.exists(path.c_str())) return ReadStatus::Missing;
  std::string text;
  if (!json::readFileBounded("BFSC", path.c_str(), kMaxSidecarBytes, text) || text.empty()) {
    LOG_ERR("BFSC", "Unreadable or oversized sidecar");
    return ReadStatus::Unreadable;
  }
  JsonDocument everything;
  everything.set(true);
  const DeserializationError error = json::parse(doc, text.data(), text.size(), everything);
  if (error || !doc.is<JsonObjectConst>()) {
    LOG_ERR("BFSC", "Sidecar is not a JSON object (%s)", error.c_str());
    return ReadStatus::Unreadable;
  }
  const JsonVariantConst idValue = doc["bookfusion_id"];
  if (idValue.isNull() || (idValue.is<const char*>() && idValue.as<const char*>()[0] == '\0')) {
    return ReadStatus::NoBookFusionId;  // no id at all: a title link may add one
  }
  uint64_t id = 0;
  if (json::readBookId(idValue, id)) return ReadStatus::Linked;
  // An id in a form this firmware does not use (too long, not digits, a
  // float...): someone else's link, so it is never replaced by a title guess.
  LOG_ERR("BFSC", "Sidecar bookfusion_id is not a supported id");
  return ReadStatus::Unreadable;
}
}  // namespace

bool pathFor(const char* bookPath, std::string& out) {
  out.clear();
  if (!bookPath || bookPath[0] == '\0') return false;
  out.reserve(std::strlen(bookPath) + sizeof(kSuffix));
  out.append(bookPath);
  out.append(kSuffix);
  return true;
}

const char* readStatusName(const ReadStatus status) {
  switch (status) {
    case ReadStatus::Linked:
      return "linked";
    case ReadStatus::Missing:
      return "missing";
    case ReadStatus::NoBookFusionId:
      return "no_bookfusion_id";
    case ReadStatus::Unreadable:
      return "unreadable";
  }
  return "unknown";
}

const char* writeStatusName(const WriteStatus status) {
  switch (status) {
    case WriteStatus::Written:
      return "written";
    case WriteStatus::AlreadyLinked:
      return "already_linked";
    case WriteStatus::Unreadable:
      return "unreadable";
    case WriteStatus::Failed:
      return "failed";
  }
  return "unknown";
}

ReadStatus read(const char* bookPath, Info& out) {
  out = Info{};
  std::string path;
  if (!pathFor(bookPath, path)) return ReadStatus::Missing;
  const auto scratch = json::makeBoundedDoc("BFSC", kParseCap);
  if (!scratch) return ReadStatus::Unreadable;
  JsonDocument& doc = scratch->doc;
  const ReadStatus status = readDoc(path, doc);
  if (status != ReadStatus::Linked) return status;
  json::readBookId(doc["bookfusion_id"], out.bookId);
  out.titleLink = isTitleLinkSource(doc["bookfusion_source"]) || isTitleLinkSource(doc["source"]);
  return ReadStatus::Linked;
}

WriteStatus writeTitleLink(const char* bookPath, const uint64_t bookId) {
  std::string path;
  char idText[24];
  if (!pathFor(bookPath, path) || api::formatBookId(bookId, idText, sizeof(idText)) == 0) {
    LOG_ERR("BFSC", "Invalid title-link arguments");
    return WriteStatus::Failed;
  }
  // Finish any interrupted write of ours before deciding what is on disk.
  if (!PersistableStoreBase::recoverAtomicFile(path.c_str())) return WriteStatus::Failed;

  const auto scratch = json::makeBoundedDoc("BFSC", kParseCap);
  if (!scratch) return WriteStatus::Failed;
  const JsonDocument& existing = scratch->doc;
  const ReadStatus status = readDoc(path, scratch->doc);
  if (status == ReadStatus::Linked) return WriteStatus::AlreadyLinked;
  if (status == ReadStatus::Unreadable) return WriteStatus::Unreadable;

  const auto merged = json::makeBoundedDoc("BFSC", kParseCap);
  if (!merged) return WriteStatus::Failed;
  JsonDocument& doc = merged->doc;
  if (status == ReadStatus::NoBookFusionId) {
    for (JsonPairConst field : existing.as<JsonObjectConst>()) doc[field.key()] = field.value();
  }
  doc["bookfusion_id"] = static_cast<const char*>(idText);
  if (doc["source"].isNull()) {
    doc["source"] = kTitleLinkSource;
  } else {
    doc["bookfusion_source"] = kTitleLinkSource;
  }
  if (!PersistableStoreBase::writeDocToFileAtomic(path.c_str(), doc)) {
    LOG_ERR("BFSC", "Could not write title-link sidecar");
    return WriteStatus::Failed;
  }
  return WriteStatus::Written;
}

}  // namespace sidecar
}  // namespace bookfusion
