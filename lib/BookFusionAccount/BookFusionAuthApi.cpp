#include "BookFusionAuthApi.h"

#include <ArduinoJson.h>
#include <Logging.h>

#include <cstring>

namespace bookfusion {

namespace {
constexpr uint32_t DEFAULT_INTERVAL_SEC = 5;
constexpr uint32_t MIN_INTERVAL_SEC = 2;
constexpr uint32_t DEFAULT_EXPIRES_SEC = 600;
constexpr uint32_t MIN_EXPIRES_SEC = 60;
constexpr uint32_t MAX_EXPIRES_SEC = 1800;
// RFC 8628 3.5: never poll faster than the server's interval. Capping at the
// longest code lifetime shortens nothing that matters: a code dies before a
// poll that far out would be sent (DeviceCodeTimer reports the expiry first).
constexpr uint32_t MAX_INTERVAL_SEC = MAX_EXPIRES_SEC;
constexpr uint32_t SLOW_DOWN_STEP_MS = 5000;
constexpr uint32_t MAX_INTERVAL_MS = MAX_INTERVAL_SEC * 1000U;
constexpr size_t MAX_CLIENT_ID_LEN = 32;

bool isSuccess(const int status) { return status >= 200 && status < 300; }

bool startsWith(const char* s, const size_t length, const char* prefix) {
  const size_t n = strlen(prefix);
  return length >= n && memcmp(s, prefix, n) == 0;
}

// Numbers only (a quoted "5" is not trusted); out-of-range values are clamped.
uint32_t clampedSeconds(const JsonVariantConst v, const uint32_t fallback, const uint32_t lo, const uint32_t hi) {
  if (!v.is<double>()) return fallback;
  const double d = v.as<double>();
  if (!(d >= lo)) return lo;  // also catches NaN
  if (d > hi) return hi;
  return static_cast<uint32_t>(d);
}

// Bounded, non-empty JSON string value; nullptr otherwise.
const char* boundedString(const JsonVariantConst v, const size_t maxLen, size_t& length) {
  if (!v.is<const char*>()) return nullptr;
  const char* s = v.as<const char*>();
  if (!s) return nullptr;
  length = strnlen(s, maxLen + 1);
  if (length == 0 || length > maxLen) return nullptr;
  return s;
}

bool hasControlOrSpace(const char* s, const size_t length) {
  for (size_t i = 0; i < length; ++i) {
    const auto c = static_cast<unsigned char>(s[i]);
    if (c <= 0x20 || c == 0x7F) return true;
  }
  return false;
}

// Every byte is visible ASCII (0x21..0x7E).
bool isVisibleAscii(const char* s, const size_t length) {
  for (size_t i = 0; i < length; ++i) {
    const auto c = static_cast<unsigned char>(s[i]);
    if (c < 0x21 || c > 0x7E) return false;
  }
  return true;
}

bool parseObject(const char* body, const size_t length, const JsonDocument& filter, JsonDocument& doc) {
  if (!body || length == 0) return false;
  const DeserializationError error = deserializeJson(doc, body, length, DeserializationOption::Filter(filter));
  return error == DeserializationError::Ok && doc.is<JsonObject>();
}

bool validClientId(const char* clientId) {
  if (!clientId) return false;
  const size_t length = strnlen(clientId, MAX_CLIENT_ID_LEN + 1);
  return length > 0 && length <= MAX_CLIENT_ID_LEN && !hasControlOrSpace(clientId, length);
}
}  // namespace

std::string bearerHeaderValue(const std::string& token) {
  if (!isPlausibleToken(token.c_str(), token.size())) return {};
  std::string value;
  value.reserve(7 + token.size());
  value.append("Bearer ");
  value.append(token);
  return value;
}

bool isPlausibleToken(const char* token, const size_t length) {
  if (!token || length == 0 || length > MAX_TOKEN_LEN) return false;
  // isVisibleAscii also rejects an embedded NUL.
  return isVisibleAscii(token, length);
}

void appendJsonString(std::string& out, const char* value, const size_t length) {
  static constexpr char HEX_DIGITS[] = "0123456789abcdef";
  out.push_back('"');
  for (size_t i = 0; i < length; ++i) {
    const char c = value[i];
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (static_cast<unsigned char>(c) < 0x20) {
      out.append("\\u00");
      out.push_back(HEX_DIGITS[(static_cast<unsigned char>(c) >> 4) & 0xF]);
      out.push_back(HEX_DIGITS[static_cast<unsigned char>(c) & 0xF]);
    } else {
      out.push_back(c);
    }
  }
  out.push_back('"');
}

bool isBookFusionUrl(const char* url, const size_t length) {
  if (!url || length == 0 || length > MAX_VERIFICATION_URI_LEN || hasControlOrSpace(url, length)) return false;
  return startsWith(url, length, "https://www.bookfusion.com/") || startsWith(url, length, "https://bookfusion.com/");
}

bool buildDeviceStartBody(const char* clientId, std::string& out) {
  out.clear();
  if (!validClientId(clientId)) {
    LOG_ERR("BFA", "Invalid BookFusion client id");
    return false;
  }
  out.reserve(32 + strlen(clientId));
  out.append("{\"client_id\":");
  appendJsonString(out, clientId, strlen(clientId));
  out.push_back('}');
  return true;
}

bool parseDeviceStart(const int httpStatus, const char* body, const size_t length, DeviceAuthStart& out) {
  out = DeviceAuthStart{};
  if (!isSuccess(httpStatus)) {
    LOG_ERR("BFA", "Device sign-in start failed: HTTP %d", httpStatus);
    return false;
  }
  JsonDocument filter;
  filter["device_code"] = true;
  filter["user_code"] = true;
  filter["verification_uri"] = true;
  filter["verification_uri_complete"] = true;
  filter["expires_in"] = true;
  filter["interval"] = true;
  JsonDocument doc;
  if (!parseObject(body, length, filter, doc)) {
    LOG_ERR("BFA", "Device sign-in start: response is not a JSON object");
    return false;
  }

  size_t deviceLen = 0, userLen = 0, uriLen = 0, completeLen = 0;
  const char* deviceCode = boundedString(doc["device_code"], MAX_DEVICE_CODE_LEN, deviceLen);
  const char* userCode = boundedString(doc["user_code"], MAX_USER_CODE_LEN, userLen);
  const char* uri = boundedString(doc["verification_uri"], MAX_VERIFICATION_URI_LEN, uriLen);
  const char* complete = boundedString(doc["verification_uri_complete"], MAX_VERIFICATION_URI_LEN, completeLen);
  if (!deviceCode || hasControlOrSpace(deviceCode, deviceLen) || !userCode || hasControlOrSpace(userCode, userLen)) {
    LOG_ERR("BFA", "Device sign-in start: missing or invalid codes");
    return false;
  }
  if (!uri || !isBookFusionUrl(uri, uriLen)) {
    LOG_ERR("BFA", "Device sign-in start: verification URI is not on bookfusion.com");
    return false;
  }

  out.deviceCode.assign(deviceCode, deviceLen);
  out.userCode.assign(userCode, userLen);
  out.verificationUri.assign(uri, uriLen);
  if (complete && isBookFusionUrl(complete, completeLen)) {
    out.verificationUriComplete.assign(complete, completeLen);
  } else if (complete) {
    LOG_ERR("BFA", "Ignoring a verification_uri_complete outside bookfusion.com");
  }
  out.intervalSec = clampedSeconds(doc["interval"], DEFAULT_INTERVAL_SEC, MIN_INTERVAL_SEC, MAX_INTERVAL_SEC);
  out.expiresInSec = clampedSeconds(doc["expires_in"], DEFAULT_EXPIRES_SEC, MIN_EXPIRES_SEC, MAX_EXPIRES_SEC);
  return true;
}

bool buildTokenPollBody(const char* clientId, const std::string& deviceCode, std::string& out) {
  out.clear();
  if (!validClientId(clientId) || deviceCode.empty() || deviceCode.size() > MAX_DEVICE_CODE_LEN) {
    LOG_ERR("BFA", "Cannot build the token poll body");
    return false;
  }
  out.reserve(96 + strlen(clientId) + deviceCode.size());
  out.append("{\"grant_type\":");
  appendJsonString(out, DEVICE_CODE_GRANT, strlen(DEVICE_CODE_GRANT));
  out.append(",\"client_id\":");
  appendJsonString(out, clientId, strlen(clientId));
  out.append(",\"device_code\":");
  appendJsonString(out, deviceCode.data(), deviceCode.size());
  out.push_back('}');
  return true;
}

const char* pollOutcomeName(const PollOutcome outcome) {
  switch (outcome) {
    case PollOutcome::Token:
      return "token";
    case PollOutcome::Pending:
      return "pending";
    case PollOutcome::SlowDown:
      return "slow_down";
    case PollOutcome::Expired:
      return "expired";
    case PollOutcome::Denied:
      return "denied";
    case PollOutcome::Transient:
      return "transient";
    case PollOutcome::LowMemory:
      return "low_memory";
    case PollOutcome::Failed:
      return "failed";
  }
  return "?";
}

PollOutcome parseTokenPoll(const int httpStatus, const char* body, const size_t length, std::string& token) {
  token.clear();
  if (httpStatus == STATUS_LOW_MEMORY) return PollOutcome::LowMemory;
  if (httpStatus < 0) return PollOutcome::Transient;

  JsonDocument filter;
  filter["access_token"] = true;
  filter["error"] = true;
  JsonDocument doc;
  const bool parsed = parseObject(body, length, filter, doc);

  if (isSuccess(httpStatus)) {
    size_t tokenLen = 0;
    const char* value = parsed ? boundedString(doc["access_token"], MAX_TOKEN_LEN, tokenLen) : nullptr;
    if (value && isPlausibleToken(value, tokenLen)) {
      token.assign(value, tokenLen);
      return PollOutcome::Token;
    }
    LOG_ERR("BFA", "Token poll: HTTP %d without a usable access_token", httpStatus);
    return PollOutcome::Failed;
  }

  if (parsed) {
    const char* error = doc["error"] | "";
    if (strcmp(error, "authorization_pending") == 0) return PollOutcome::Pending;
    if (strcmp(error, "slow_down") == 0) return PollOutcome::SlowDown;
    if (strcmp(error, "expired_token") == 0) return PollOutcome::Expired;
    if (strcmp(error, "access_denied") == 0) return PollOutcome::Denied;
  }
  if (httpStatus == 429) return PollOutcome::SlowDown;
  if (httpStatus >= 500) return PollOutcome::Transient;
  LOG_ERR("BFA", "Token poll failed: HTTP %d", httpStatus);
  return PollOutcome::Failed;
}

void DeviceCodeTimer::start(const uint32_t nowMs, const uint32_t intervalSec, const uint32_t expiresInSec) {
  const uint32_t interval = intervalSec == 0                 ? DEFAULT_INTERVAL_SEC
                            : intervalSec < MIN_INTERVAL_SEC ? MIN_INTERVAL_SEC
                            : intervalSec > MAX_INTERVAL_SEC ? MAX_INTERVAL_SEC
                                                             : intervalSec;
  const uint32_t expires = expiresInSec < MIN_EXPIRES_SEC   ? MIN_EXPIRES_SEC
                           : expiresInSec > MAX_EXPIRES_SEC ? MAX_EXPIRES_SEC
                                                            : expiresInSec;
  startMs_ = nowMs;
  lifetimeMs_ = expires * 1000U;
  intervalMs_ = interval * 1000U;
  nextPollMs_ = nowMs + intervalMs_;
}

bool DeviceCodeTimer::expired(const uint32_t nowMs) const { return nowMs - startMs_ >= lifetimeMs_; }

bool DeviceCodeTimer::due(const uint32_t nowMs) const {
  return expired(nowMs) || static_cast<int32_t>(nowMs - nextPollMs_) >= 0;
}

void DeviceCodeTimer::scheduleNext(const uint32_t nowMs) { nextPollMs_ = nowMs + intervalMs_; }

void DeviceCodeTimer::slowDown() {
  if (intervalMs_ + SLOW_DOWN_STEP_MS > MAX_INTERVAL_MS) return;
  intervalMs_ += SLOW_DOWN_STEP_MS;
  nextPollMs_ += SLOW_DOWN_STEP_MS;
}

uint32_t DeviceCodeTimer::secondsLeft(const uint32_t nowMs) const {
  const uint32_t elapsed = nowMs - startMs_;
  if (elapsed >= lifetimeMs_) return 0;
  return (lifetimeMs_ - elapsed + 999U) / 1000U;
}

ProfileOutcome parseProfile(const int httpStatus, const char* body, const size_t length, Profile& out) {
  out = Profile{};
  if (httpStatus == STATUS_LOW_MEMORY) return ProfileOutcome::LowMemory;
  if (httpStatus < 0 || httpStatus >= 500) {
    LOG_ERR("BFA", "Profile request failed: HTTP %d", httpStatus);
    return ProfileOutcome::Transient;
  }
  if (httpStatus == 401 || httpStatus == 403) {
    LOG_ERR("BFA", "Profile request rejected the token: HTTP %d", httpStatus);
    return ProfileOutcome::Unauthorized;
  }
  if (!isSuccess(httpStatus)) {
    LOG_ERR("BFA", "Profile request failed: HTTP %d", httpStatus);
    return ProfileOutcome::Failed;
  }
  // Only these two keys are kept; full_name, email and the rest never reach the document.
  JsonDocument filter;
  filter["id"] = true;
  filter["username"] = true;
  JsonDocument doc;
  if (!parseObject(body, length, filter, doc)) {
    LOG_ERR("BFA", "Profile response is not a JSON object");
    return ProfileOutcome::Failed;
  }

  int64_t id = 0;
  const JsonVariantConst idValue = doc["id"];
  if (idValue.is<long long>()) {
    id = static_cast<int64_t>(idValue.as<long long>());
  } else if (idValue.is<const char*>()) {
    const char* digits = idValue.as<const char*>();
    size_t count = 0;
    for (; digits && digits[count] >= '0' && digits[count] <= '9' && count < 18; ++count) {
      id = id * 10 + (digits[count] - '0');
    }
    if (!digits || count == 0 || digits[count] != '\0') id = 0;
  }
  if (id <= 0) {
    LOG_ERR("BFA", "Profile response has no usable id");
    return ProfileOutcome::Failed;
  }
  out.id = id;

  const JsonVariantConst nameValue = doc["username"];
  if (nameValue.is<const char*>()) {
    const char* name = nameValue.as<const char*>();
    for (const char* p = name; p && *p; ++p) {
      // Keep the name printable on one row.
      out.username.push_back(static_cast<unsigned char>(*p) < 0x20 ? ' ' : *p);
      if (out.username.size() > MAX_USERNAME_LEN + 4) break;
    }
    truncateUtf8(out.username, MAX_USERNAME_LEN);
  }
  return ProfileOutcome::Ok;
}

bool parsePluginToken(const char* json, const size_t length, std::string& out) {
  out.clear();
  JsonDocument filter;
  filter["token"] = true;
  JsonDocument doc;
  if (!parseObject(json, length, filter, doc)) {
    LOG_ERR("BFA", "Plugin token file is not a JSON object");
    return false;
  }
  const JsonVariantConst value = doc["token"];
  if (!value.is<const char*>() || !value.as<const char*>()) {
    LOG_ERR("BFA", "Plugin token file has no token");
    return false;
  }
  const char* token = value.as<const char*>();
  size_t begin = 0, end = strnlen(token, MAX_TOKEN_LEN + 64);
  // Editors may leave whitespace around a hand-copied token.
  while (begin < end && (token[begin] == ' ' || token[begin] == '\n' || token[begin] == '\r' || token[begin] == '\t'))
    ++begin;
  while (end > begin &&
         (token[end - 1] == ' ' || token[end - 1] == '\n' || token[end - 1] == '\r' || token[end - 1] == '\t'))
    --end;
  if (!isPlausibleToken(token + begin, end - begin)) {
    LOG_ERR("BFA", "Plugin token is empty or malformed");
    return false;
  }
  out.assign(token + begin, end - begin);
  return true;
}

void truncateUtf8(std::string& s, const size_t maxBytes) {
  if (s.size() <= maxBytes) return;
  size_t cut = maxBytes;
  while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
  s.resize(cut);
}

}  // namespace bookfusion
