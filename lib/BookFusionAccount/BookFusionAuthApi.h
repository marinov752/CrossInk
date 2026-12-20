#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Pure BookFusion account API helpers: request bodies and response parsers for
// the OAuth device-code sign-in (RFC 8628) and the profile call. No network,
// storage or device dependencies; the firmware sends the requests through
// pluginhttp::request and feeds the status + body back in here.
//
// Shapes verified against the live API on 2026-12-17 (DESIGN.md section 2):
//   POST /api/user/auth/device {"client_id":"koreader"}
//     -> 200 {device_code, user_code, verification_uri, verification_uri_complete, expires_in, interval}
//   POST /api/user/auth/token {"grant_type":DEVICE_CODE_GRANT,"client_id":..,"device_code":..}
//     -> 400 {"error":"authorization_pending" | "slow_down" | "expired_token" | "access_denied"}
//     -> 200 {"access_token":..,"token_type":..}
//   GET /api/user/profile -> 200 {id, username, full_name, email, ...}; only id and username are read.
//
// Secrets: the device code and the access token must never be logged.
namespace bookfusion {

constexpr const char* BASE_URL = "https://www.bookfusion.com";
constexpr const char* ACCEPT_HEADER_VALUE = "application/json; api_version=10";
constexpr const char* CONTENT_TYPE_JSON = "application/json";
constexpr const char* DEVICE_AUTH_PATH = "/api/user/auth/device";
constexpr const char* TOKEN_PATH = "/api/user/auth/token";
constexpr const char* PROFILE_PATH = "/api/user/profile";
constexpr const char* DEVICE_CODE_GRANT = "urn:ietf:params:oauth:grant-type:device_code";

constexpr size_t MAX_TOKEN_LEN = 1024;
constexpr size_t MAX_DEVICE_CODE_LEN = 512;
constexpr size_t MAX_USER_CODE_LEN = 32;
constexpr size_t MAX_VERIFICATION_URI_LEN = 256;
constexpr size_t MAX_USERNAME_LEN = 64;
// Responses of the account endpoints are small; callers cap reads at this.
constexpr size_t MAX_AUTH_RESPONSE = 8 * 1024;
// Plugin token files are ~140 bytes; anything bigger is not a token file.
constexpr size_t MAX_PLUGIN_TOKEN_FILE = 4 * 1024;
// Status the firmware passes to the parsers instead of an HTTP status when it
// did not send the request because the heap is below the TLS floor
// (pluginhttp::request uses -1 for every transport failure).
constexpr int STATUS_LOW_MEMORY = -2;

// "Bearer <token>" value for the Authorization header. Empty for an implausible token.
std::string bearerHeaderValue(const std::string& token);

// A bearer token we are willing to send: 1..MAX_TOKEN_LEN visible ASCII
// characters (0x21..0x7E only: no spaces, control characters or bytes >= 0x80,
// so no header injection and nothing a proxy could re-encode).
bool isPlausibleToken(const char* token, size_t length);

// Appends `value` to `out` as a JSON string literal (quotes included).
void appendJsonString(std::string& out, const char* value, size_t length);

// --- device-code sign-in ------------------------------------------------------

struct DeviceAuthStart {
  std::string deviceCode;               // secret: never log
  std::string userCode;                 // shown on screen ("ABCD-EFGH")
  std::string verificationUri;          // shown on screen
  std::string verificationUriComplete;  // QR payload; empty when absent or untrusted
  uint32_t expiresInSec = 600;          // clamped to [60, 1800]
  // Clamped to [2, 1800]. Never shortened in practice (RFC 8628 3.5): no code
  // lives longer than 1800 s, so a longer interval means no poll before expiry.
  uint32_t intervalSec = 5;
  // QR payload: verificationUriComplete when present, else verificationUri.
  const std::string& qrPayload() const {
    return verificationUriComplete.empty() ? verificationUri : verificationUriComplete;
  }
};

// {"client_id":"<clientId>"}. False for an empty or oversized client id.
bool buildDeviceStartBody(const char* clientId, std::string& out);

// Parses the device-start response. Requires a 2xx status, non-empty
// device_code/user_code within bounds, and a verification_uri on the
// BookFusion origin (https://www.bookfusion.com/ or https://bookfusion.com/):
// a QR pointing anywhere else is refused (the connection itself is certificate-checked,
// lib/BookFusionSync/BookFusionTrust.h; this is a second line of defence).
// An untrusted verification_uri_complete is dropped (QR falls back to the
// plain URI). On failure `out` is reset and false is returned.
bool parseDeviceStart(int httpStatus, const char* body, size_t length, DeviceAuthStart& out);

// True for https://www.bookfusion.com/... and https://bookfusion.com/...
bool isBookFusionUrl(const char* url, size_t length);

// {"grant_type":DEVICE_CODE_GRANT,"client_id":..,"device_code":..}.
bool buildTokenPollBody(const char* clientId, const std::string& deviceCode, std::string& out);

enum class PollOutcome : uint8_t {
  Token,      // signed in: token holds the access token
  Pending,    // authorization_pending: poll again after the interval
  SlowDown,   // slow_down (or HTTP 429): add 5 s to the interval, keep polling
  Expired,    // expired_token: the code is dead, start over
  Denied,     // access_denied: the user declined on the website
  Transient,  // transport failure (status -1) or 5xx: keep polling until the deadline
  LowMemory,  // STATUS_LOW_MEMORY: the poll was not sent; stop with a memory error
              // (polling on silently would only end as "code expired")
  Failed,     // anything else (malformed 2xx, unknown 4xx error): stop
};
const char* pollOutcomeName(PollOutcome outcome);

// Classifies one token-poll response. `token` is set only for Token.
PollOutcome parseTokenPoll(int httpStatus, const char* body, size_t length, std::string& token);

// Poll schedule for the device-code grant. All times are millis() values;
// comparisons are wrap-safe (uint32 subtraction).
class DeviceCodeTimer {
 public:
  void start(uint32_t nowMs, uint32_t intervalSec, uint32_t expiresInSec);
  // The code's lifetime is over: stop polling (checked before every poll).
  bool expired(uint32_t nowMs) const;
  // Time to act: the next poll may be sent, or the code has expired (check
  // expired() first). Expiry is reported even when the interval is longer.
  bool due(uint32_t nowMs) const;
  // Call when a poll is sent: the following one is due one interval later.
  void scheduleNext(uint32_t nowMs);
  // RFC 8628 slow_down: +5 s for this and every later poll.
  void slowDown();
  uint32_t intervalMs() const { return intervalMs_; }
  // Whole seconds until expiry (0 when expired).
  uint32_t secondsLeft(uint32_t nowMs) const;

 private:
  uint32_t startMs_ = 0;
  uint32_t lifetimeMs_ = 0;
  uint32_t intervalMs_ = 5000;
  uint32_t nextPollMs_ = 0;
};

// --- profile ------------------------------------------------------------------

struct Profile {
  int64_t id = 0;        // stable account key
  std::string username;  // may be empty; truncated to MAX_USERNAME_LEN on a UTF-8 boundary
};

enum class ProfileOutcome : uint8_t {
  Ok,
  Unauthorized,  // 401/403: the token is not (or no longer) valid
  Transient,     // transport failure or 5xx: retry later
  LowMemory,     // STATUS_LOW_MEMORY: the request was not sent
  Failed,        // malformed response or other status
};

// Parses GET /api/user/profile. Only `id` (positive integer, or digits in a
// string) and `username` are read; every other (personal) field is filtered
// out during parsing and never held in memory.
ProfileOutcome parseProfile(int httpStatus, const char* body, size_t length, Profile& out);

// --- Plugin Hub BookFusion plugin ---------------------------------------------

// Parses the community plugin's token.json ({"token":"..."}). False (out
// cleared) for malformed JSON, a missing/non-string token or an implausible one.
bool parsePluginToken(const char* json, size_t length, std::string& out);

// Truncates `s` to at most maxBytes without splitting a UTF-8 sequence.
void truncateUtf8(std::string& s, size_t maxBytes);

}  // namespace bookfusion
