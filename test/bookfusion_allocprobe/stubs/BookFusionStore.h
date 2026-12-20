#pragma once

// BookFusionStore for the probe: the members and accessors the sync code reads, with the firmware's
// std::string members (token, lastStatus) so their reallocations show up. saveToFile() builds the JSON
// the firmware writes (ArduinoJson document + string), then writes it to the SD fake.

#include <cstdint>
#include <string>

enum class BookFusionOpenSync : uint8_t { Automatic = 0, AskFirst = 1, Manual = 2 };
enum class BookFusionCloseSync : uint8_t { Automatic = 0, Manual = 1 };

class BookFusionStore {
 public:
  static BookFusionStore& getInstance() {
    static BookFusionStore store;
    return store;
  }
  bool isSignedIn() const { return !token.empty(); }
  bool canSync() const { return !token.empty() && !needsRelink; }
  const std::string& getToken() const { return token; }
  int64_t getAccountId() const { return accountId; }
  BookFusionOpenSync getOpenSync() const { return openSync; }
  BookFusionCloseSync getCloseSync() const { return closeSync; }
  bool autoPullEnabled() const { return canSync() && openSync != BookFusionOpenSync::Manual; }
  bool askBeforeJumping() const { return openSync == BookFusionOpenSync::AskFirst; }
  bool autoDeliveryEnabled() const { return canSync() && closeSync == BookFusionCloseSync::Automatic; }
  bool getSyncHighlights() const { return syncHighlights; }
  void setSyncHighlights(const bool v) { syncHighlights = v; }
  bool getNeedsRelink() const { return needsRelink; }
  void setNeedsRelink(const bool v) { needsRelink = v && !token.empty(); }
  const std::string& getLastStatus() const { return lastStatus; }
  uint32_t getLastStatusEpoch() const { return lastStatusEpoch; }
  void setLastStatus(const char* text, uint32_t epoch);
  uint32_t getWifiFailEpoch() const { return wifiFailEpoch; }
  void setWifiFailEpoch(const uint32_t epoch) { wifiFailEpoch = epoch; }
  bool saveToFile();

  std::string token;
  int64_t accountId = 0;
  std::string username;
  BookFusionOpenSync openSync = BookFusionOpenSync::Automatic;
  BookFusionCloseSync closeSync = BookFusionCloseSync::Automatic;
  bool syncHighlights = true;
  bool needsRelink = false;
  std::string lastStatus;
  uint32_t lastStatusEpoch = 0;
  uint32_t wifiFailEpoch = 0;
};

#define BOOKFUSION_STORE BookFusionStore::getInstance()
