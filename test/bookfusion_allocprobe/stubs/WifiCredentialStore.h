#pragma once
#include <optional>
#include <string>
struct WifiCredential {
  std::string ssid;
  std::string password;
};
class WifiCredentialStore {
 public:
  static WifiCredentialStore& getInstance() {
    static WifiCredentialStore store;
    return store;
  }
  // Test values (as the e2e fixtures): a typical home SSID and passphrase length.
  std::string getLastConnectedSsid() const { return "ProbeNet-Home-5GHz"; }
  std::optional<WifiCredential> findCredential(const std::string& ssid) const {
    return WifiCredential{ssid, "probe-test-passphrase-01"};
  }
};
#define WIFI_STORE WifiCredentialStore::getInstance()
