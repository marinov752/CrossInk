#pragma once
// The two pluginhttp entry points BookFusion uses, answered by the probe's mock server (ProbeServer.cpp).
#include <WString.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace freeink {
class SecureHttpClient;
}

namespace pluginhttp {
using Headers = std::vector<std::pair<std::string, std::string>>;
int request(freeink::SecureHttpClient* session, const std::string& url, const std::string& method,
            const std::string& body, const Headers& headers, String& out, size_t maxResponse,
            Headers* responseHeaders = nullptr, const std::function<bool()>& shouldAbort = nullptr,
            uint32_t timeoutMs = 30000);
int requestToFile(freeink::SecureHttpClient* session, const std::string& url, const std::string& method,
                  const std::string& body, const Headers& headers, const char* destPath, size_t maxResponse,
                  const std::function<bool()>& shouldAbort = nullptr, uint32_t timeoutMs = 30000);
}  // namespace pluginhttp
