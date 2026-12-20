#pragma once

// Session object of the probe. The mock pluginhttp (ProbeServer.cpp) keeps in it what the real
// freeink::SecureHttpClient keeps between requests (request header lines, reply headers, host), so those
// blocks live and die with the session as on the device. Padded to the real object's size class.

#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace freeink {
class SecureHttpClient {
 public:
  void end() { connected = false; }
  const std::string* getUniqueHeader(const char* lowercaseName) const {
    return std::strcmp(lowercaseName, "total-count") == 0 && hasTotal ? &totalCount : nullptr;
  }
  bool connected = false;
  bool hasTotal = false;
  std::string totalCount;
  std::string host;
  std::vector<std::string> requestHeaders;
  std::vector<std::pair<std::string, std::string>> replyHeaders;
  char pad[256] = {};
};
}  // namespace freeink
