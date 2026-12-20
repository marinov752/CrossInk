#include "BookFusionStore.h"

#include <HalStorage.h>
#include <Logging.h>
#include <ObfuscationUtils.h>

#include <algorithm>
#include <cstring>

#include "BookFusionAuthApi.h"

namespace {
// Bumped when a change to defaults would alter behavior for existing files.
// 2: openSync/closeSync replace autoSync/onNewer (version 1 files are resaved
// without the old keys; their values are not migrated).
constexpr uint8_t CONFIG_VERSION = 2;

static_assert(BookFusionStore::MAX_TOKEN_LEN == bookfusion::MAX_TOKEN_LEN, "token bounds must agree");
static_assert(BookFusionStore::MAX_USERNAME_LEN == bookfusion::MAX_USERNAME_LEN, "username bounds must agree");

// Copies a bounded C string, cut on a UTF-8 boundary; returns false when it was cut.
bool assignBounded(std::string& out, const char* value, const size_t maxLen) {
  const char* s = value ? value : "";
  const size_t length = strnlen(s, maxLen + 1);
  // One byte past the limit lets truncateUtf8 see whether the cut splits a sequence.
  out.assign(s, length);
  bookfusion::truncateUtf8(out, maxLen);
  return length <= maxLen;
}

// Overwrite a secret before releasing it, so freed heap does not keep the token.
void wipeString(std::string& s) {
  std::fill(s.begin(), s.end(), '\0');
  s.clear();
}

// Persisted enum values; anything unknown means the default (Automatic).
BookFusionOpenSync openSyncFrom(const uint8_t value) {
  switch (value) {
    case static_cast<uint8_t>(BookFusionOpenSync::AskFirst):
      return BookFusionOpenSync::AskFirst;
    case static_cast<uint8_t>(BookFusionOpenSync::Manual):
      return BookFusionOpenSync::Manual;
    default:
      return BookFusionOpenSync::Automatic;
  }
}

BookFusionCloseSync closeSyncFrom(const uint8_t value) {
  return value == static_cast<uint8_t>(BookFusionCloseSync::Manual) ? BookFusionCloseSync::Manual
                                                                    : BookFusionCloseSync::Automatic;
}
}  // namespace

void BookFusionStore::toJson(JsonDocument& doc) const {
  // Fields directly: getters lazy-load, and saveToFile() already holds storeMutex.
  doc["cfgVersion"] = CONFIG_VERSION;
  if (!token.empty()) doc["token_obf"] = obfuscation::obfuscateToBase64(token);
  doc["clientId"] = clientId;
  doc["accountId"] = accountId;
  doc["username"] = username;
  doc["openSync"] = static_cast<uint8_t>(openSync);
  doc["closeSync"] = static_cast<uint8_t>(closeSync);
  doc["syncHighlights"] = syncHighlights;
  doc["needsRelink"] = needsRelink;
  doc["lastStatus"] = lastStatus;
  doc["lastStatusEpoch"] = lastStatusEpoch;
  doc["wifiFailEpoch"] = wifiFailEpoch;
}

bool BookFusionStore::fromJson(JsonVariantConst doc) {
  resetToDefaults();
  bool needsResave = false;

  obfuscation::DecodeStatus status = obfuscation::DecodeStatus::INVALID;
  std::string decoded = obfuscation::deobfuscateFromBase64(doc["token_obf"] | "", MAX_TOKEN_LEN, &status);
  // Only the checksummed format is accepted: this file never had a legacy
  // (unchecked) encoding, and a LEGACY decode of another device's file would be
  // garbage that merely looks like a token.
  if (status == obfuscation::DecodeStatus::VALIDATED && bookfusion::isPlausibleToken(decoded.c_str(), decoded.size())) {
    token = std::move(decoded);
  } else if (status != obfuscation::DecodeStatus::EMPTY) {
    // Another device's file, or a damaged one: the user signs in again.
    LOG_ERR("BFS", "Ignoring an unreadable BookFusion token");
    wipeString(decoded);
    needsResave = true;
  }

  if (!assignBounded(clientId, doc["clientId"] | DEFAULT_CLIENT_ID, MAX_CLIENT_ID_LEN) || clientId.empty()) {
    clientId = DEFAULT_CLIENT_ID;
    needsResave = true;
  }
  const JsonVariantConst id = doc["accountId"];
  accountId = id.is<long long>() && id.as<long long>() > 0 ? static_cast<int64_t>(id.as<long long>()) : 0;
  assignBounded(username, doc["username"] | "", MAX_USERNAME_LEN);
  // The superseded "autoSync"/"onNewer" keys are ignored (DESIGN 5.6: no migration).
  openSync = openSyncFrom(doc["openSync"] | static_cast<uint8_t>(BookFusionOpenSync::Automatic));
  closeSync = closeSyncFrom(doc["closeSync"] | static_cast<uint8_t>(BookFusionCloseSync::Automatic));
  syncHighlights = doc["syncHighlights"] | true;
  needsRelink = doc["needsRelink"] | false;
  assignBounded(lastStatus, doc["lastStatus"] | "", MAX_STATUS_LEN);
  lastStatusEpoch = doc["lastStatusEpoch"] | static_cast<uint32_t>(0);
  wifiFailEpoch = doc["wifiFailEpoch"] | static_cast<uint32_t>(0);

  // Without a token there is no session to relink or account to describe.
  if (token.empty() && (accountId != 0 || !username.empty() || needsRelink)) {
    accountId = 0;
    username.clear();
    needsRelink = false;
    needsResave = true;
  }
  const uint8_t version = doc["cfgVersion"] | static_cast<uint8_t>(0);
  if (version != CONFIG_VERSION) needsResave = true;
  if (needsResave) requestResave();
  return true;
}

void BookFusionStore::resetToDefaults() {
  clearSession();
  clientId = DEFAULT_CLIENT_ID;
  openSync = BookFusionOpenSync::Automatic;
  closeSync = BookFusionCloseSync::Automatic;
  syncHighlights = true;
  wifiFailEpoch = 0;
}

void BookFusionStore::clearSession() {
  wipeString(token);
  accountId = 0;
  username.clear();
  needsRelink = false;
  lastStatus.clear();
  lastStatusEpoch = 0;
}

void BookFusionStore::setClientId(const char* id) {
  ensureLoaded();
  if (!assignBounded(clientId, id, MAX_CLIENT_ID_LEN) || clientId.empty()) clientId = DEFAULT_CLIENT_ID;
}

bool BookFusionStore::signIn(const std::string& newToken, const int64_t newAccountId, const char* newUsername) {
  ensureLoaded();
  if (!bookfusion::isPlausibleToken(newToken.c_str(), newToken.size())) {
    LOG_ERR("BFS", "Refusing to store a malformed BookFusion token");
    return false;
  }
  // Per-book states (synced positions, pending pushes) belong to one account.
  // A failed wipe is logged but does not block the sign-in: stale states only
  // name book ids the new account does not own, which the server answers 404.
  if (newAccountId <= 0 || newAccountId != accountId) wipeBookStates();
  clearSession();
  token = newToken;
  accountId = newAccountId > 0 ? newAccountId : 0;
  assignBounded(username, newUsername, MAX_USERNAME_LEN);
  if (!saveToFile()) {
    LOG_ERR("BFS", "Cannot save the BookFusion sign-in");
    return false;
  }
  return true;
}

bool BookFusionStore::signOut(const char* incompleteStatus, const uint32_t epoch) {
  ensureLoaded();
  clearSession();
  bool ok = true;
  // The token goes first: whatever fails below, the card no longer holds the sign-in.
  if (!saveToFile()) {
    LOG_ERR("BFS", "Cannot save the BookFusion sign-out");
    ok = false;
  }
  if (!wipeBookStates()) ok = false;
  if (!wipeHighlightData()) ok = false;
  if (!ok && incompleteStatus && incompleteStatus[0] != '\0') {
    assignBounded(lastStatus, incompleteStatus, MAX_STATUS_LEN);
    lastStatusEpoch = epoch;
    if (!saveToFile()) LOG_ERR("BFS", "Cannot save the sign-out status");
  }
  return ok;
}

namespace {
bool wipeDir(const char* dir) {
  if (!Storage.exists(dir)) return true;
  if (!Storage.removeDir(dir)) {
    LOG_ERR("BFS", "Cannot delete %s", dir);
    return false;
  }
  return true;
}
}  // namespace

bool BookFusionStore::wipeBookStates() { return wipeDir(STATE_DIR); }

bool BookFusionStore::wipeHighlightData() {
  const bool maps = wipeDir(HIGHLIGHT_DIR);
  const bool recovery = wipeDir(RECOVERY_DIR);
  return maps && recovery;
}

void BookFusionStore::setOpenSync(const BookFusionOpenSync value) {
  ensureLoaded();
  openSync = openSyncFrom(static_cast<uint8_t>(value));
}

void BookFusionStore::setCloseSync(const BookFusionCloseSync value) {
  ensureLoaded();
  closeSync = closeSyncFrom(static_cast<uint8_t>(value));
}

void BookFusionStore::setSyncHighlights(const bool enabled) {
  ensureLoaded();
  syncHighlights = enabled;
}

void BookFusionStore::setNeedsRelink(const bool value) {
  ensureLoaded();
  needsRelink = value && !token.empty();
}

void BookFusionStore::setLastStatus(const char* text, const uint32_t epoch) {
  ensureLoaded();
  assignBounded(lastStatus, text, MAX_STATUS_LEN);
  lastStatusEpoch = epoch;
}

void BookFusionStore::setWifiFailEpoch(const uint32_t epoch) {
  ensureLoaded();
  wifiFailEpoch = epoch;
}

bool BookFusionStore::readPluginTokenFile(const char* path, std::string& out) {
  out.clear();
  if (!path || path[0] == '\0' || !Storage.exists(path)) return false;
  std::string json;
  if (!Storage.readFileToString("BFS", path, bookfusion::MAX_PLUGIN_TOKEN_FILE, json) || json.empty()) {
    LOG_ERR("BFS", "Cannot read the BookFusion plugin token file");
    return false;
  }
  const bool ok = bookfusion::parsePluginToken(json.data(), json.size(), out);
  wipeString(json);
  return ok;
}
