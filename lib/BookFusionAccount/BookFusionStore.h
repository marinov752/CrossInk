#pragma once
#include <ArduinoJson.h>
#include <PersistableStore.h>

#include <cstddef>
#include <cstdint>
#include <string>

// Settings > BookFusion > "When opening a book or waking" (DESIGN 5.6). The
// numeric values are persisted and match the option list order.
enum class BookFusionOpenSync : uint8_t {
  Automatic = 0,  // pull; jump silently when only BookFusion changed, prompt on a conflict
  AskFirst = 1,   // pull; always prompt before moving
  Manual = 2,     // no automatic pull (manual sync still works)
};

// Settings > BookFusion > "When closing a book or sleeping" (DESIGN 5.6).
enum class BookFusionCloseSync : uint8_t {
  Automatic = 0,  // capture the position on exit and deliver it automatically
  Manual = 1,     // still capture the pending push locally, but never connect automatically
};

/**
 * BookFusion account and sync options, persisted at /.crosspoint/bookfusion.json
 * (PersistableStore: atomic .tmp/.bak saves, lazy load on first access).
 *
 * The access token is XOR-obfuscated with the device MAC (ObfuscationUtils,
 * key "token_obf"), so the file cannot be replayed on another device; the path
 * is listed in protectedpaths::SENSITIVE_FILES. The token, the Authorization
 * header and the device code must never be logged.
 *
 * Threading: like the other stores, use it from the main task. The sync worker
 * receives a copy of the token in its job instead of reading the store.
 *
 * Saving: option setters only change memory; call saveToFile() afterwards
 * (KOReaderCredentialStore convention). signIn() and signOut() are complete
 * operations and save by themselves.
 */
class BookFusionStore : public PersistableStore<BookFusionStore> {
 public:
  static constexpr size_t MAX_TOKEN_LEN = 1024;
  static constexpr size_t MAX_USERNAME_LEN = 64;
  static constexpr size_t MAX_CLIENT_ID_LEN = 32;
  static constexpr size_t MAX_STATUS_LEN = 96;
  static constexpr const char* DEFAULT_CLIENT_ID = "koreader";
  // Per-book sync state lives below this directory; sign-out deletes it.
  static constexpr const char* STATE_DIR = "/.crosspoint/bookfusion";
  // Highlight maps (pairings, notes, the queue of unsent changes) and the recovery file with the text of
  // removed clippings and replaced notes (src/bookfusion/BookFusionHighlights.h: hlsync::kDir and
  // hlsync::kRecoveryDir, kept equal by a static_assert in BookFusionSettingsActivity.cpp). Sign-out deletes both.
  static constexpr const char* HIGHLIGHT_DIR = "/.crosspoint/bookfusion-hl";
  static constexpr const char* RECOVERY_DIR = "/.crosspoint/bookfusion-recovery";

  static const char* getFilePath() { return "/.crosspoint/bookfusion.json"; }
  void toJson(JsonDocument& doc) const;
  bool fromJson(JsonVariantConst doc);

  // --- account ---------------------------------------------------------------
  // A token is present. needsRelink() may still be true (server answered 401).
  bool isSignedIn() const {
    ensureLoaded();
    return !token.empty();
  }
  // Signed in and not waiting for a re-link: automatic sync may run.
  bool canSync() const {
    ensureLoaded();
    return !token.empty() && !needsRelink;
  }
  // Plaintext bearer token. Never log it.
  const std::string& getToken() const {
    ensureLoaded();
    return token;
  }
  // BookFusion user id from GET /api/user/profile; 0 when unknown.
  int64_t getAccountId() const {
    ensureLoaded();
    return accountId;
  }
  const std::string& getUsername() const {
    ensureLoaded();
    return username;
  }
  // OAuth client id for the device-code grant (default "koreader").
  const std::string& getClientId() const {
    ensureLoaded();
    return clientId;
  }
  void setClientId(const char* id);

  // Stores a new session and saves. Clears needsRelink and the last status.
  // When newAccountId differs from the stored one (or is 0), the per-book
  // states under STATE_DIR are deleted first, because they belong to another
  // account (a failed delete is logged, not fatal). Returns false when the token
  // is not plausible (store unchanged) or the save failed (session kept in
  // memory only; logged).
  bool signIn(const std::string& newToken, int64_t newAccountId, const char* newUsername);
  // Forgets the token, account id, username, relink flag and last status,
  // keeps the options, saves, and deletes STATE_DIR, HIGHLIGHT_DIR and
  // RECOVERY_DIR (every one is tried, whatever the others did). Returns false
  // when the save or a wipe failed (logged); memory is cleared either way.
  // After a failure `incompleteStatus` (translated text, may be null) becomes
  // the last status with `epoch`, so Settings > BookFusion shows that files
  // were left on the card; it is saved when the card takes it.
  bool signOut(const char* incompleteStatus = nullptr, uint32_t epoch = 0);
  // Recursively deletes STATE_DIR. True when it is gone (or never existed).
  static bool wipeBookStates();
  // Recursively deletes HIGHLIGHT_DIR and RECOVERY_DIR. True when both are gone.
  static bool wipeHighlightData();

  // --- options -----------------------------------------------------------------
  // Both default to Automatic (the user asked for seamless sync). Out-of-range
  // values (setter or file) fall back to Automatic.
  BookFusionOpenSync getOpenSync() const {
    ensureLoaded();
    return openSync;
  }
  void setOpenSync(BookFusionOpenSync value);
  BookFusionCloseSync getCloseSync() const {
    ensureLoaded();
    return closeSync;
  }
  void setCloseSync(BookFusionCloseSync value);

  // Gates for the sync layer. Manual syncs ignore the options and only need
  // canSync(); capturing a pending push on exit needs neither gate.
  // Automatic pull on book open / wake: canSync() and openSync != Manual.
  bool autoPullEnabled() const { return canSync() && getOpenSync() != BookFusionOpenSync::Manual; }
  // An automatic pull prompts for every remote change instead of jumping
  // silently (openSync == AskFirst). Manual syncs always prompt.
  bool askBeforeJumping() const { return getOpenSync() == BookFusionOpenSync::AskFirst; }
  // Automatic delivery of pending pushes on close / sleep: canSync() and
  // closeSync == Automatic.
  bool autoDeliveryEnabled() const { return canSync() && getCloseSync() == BookFusionCloseSync::Automatic; }
  // Stage 2 (highlights); stored now so the option survives upgrades.
  bool getSyncHighlights() const {
    ensureLoaded();
    return syncHighlights;
  }
  void setSyncHighlights(bool enabled);

  // --- sync bookkeeping (written by the sync layer) ---------------------------
  // Set after a 401: automatic sync stops and Settings offers "Sign in again".
  bool getNeedsRelink() const {
    ensureLoaded();
    return needsRelink;
  }
  void setNeedsRelink(bool value);
  // Short user-visible status line for Settings > BookFusion > Last sync. Pass
  // already translated text (tr(STR_...)); truncated to MAX_STATUS_LEN bytes on
  // a UTF-8 boundary. epoch = UTC seconds, 0 when the clock is not trusted.
  const std::string& getLastStatus() const {
    ensureLoaded();
    return lastStatus;
  }
  uint32_t getLastStatusEpoch() const {
    ensureLoaded();
    return lastStatusEpoch;
  }
  void setLastStatus(const char* text, uint32_t epoch);
  // UTC seconds of the last failed automatic Wi-Fi connect (0 = none).
  uint32_t getWifiFailEpoch() const {
    ensureLoaded();
    return wifiFailEpoch;
  }
  void setWifiFailEpoch(uint32_t epoch);

  // --- Plugin Hub BookFusion plugin token import -----------------------------
  // Reads the community plugin's token file (JSON {"token": "..."}, bounded to
  // 4 KB; parsing is bookfusion::parsePluginToken). The caller locates the
  // plugin directory (src/util/PluginLocations is not reachable from lib/).
  // Returns false (out cleared) when the file is missing, unreadable, malformed
  // or the token is not plausible. Does not modify the store.
  static bool readPluginTokenFile(const char* path, std::string& out);

 private:
  std::string token;
  int64_t accountId = 0;
  std::string username;
  std::string clientId = DEFAULT_CLIENT_ID;
  BookFusionOpenSync openSync = BookFusionOpenSync::Automatic;
  BookFusionCloseSync closeSync = BookFusionCloseSync::Automatic;
  bool syncHighlights = true;
  bool needsRelink = false;
  std::string lastStatus;
  uint32_t lastStatusEpoch = 0;
  uint32_t wifiFailEpoch = 0;

  BookFusionStore() = default;
  ~BookFusionStore() = default;
  friend class PersistableStore<BookFusionStore>;
  friend struct BookFusionStoreTestAccess;  // native tests reset the singleton

  void resetToDefaults();
  void clearSession();
};

#define BOOKFUSION_STORE BookFusionStore::getInstance()
