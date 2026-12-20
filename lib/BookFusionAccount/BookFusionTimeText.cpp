#include "BookFusionTimeText.h"

#include <algorithm>
#include <cstdio>

namespace bookfusion {

namespace {
// clockUtcOffsetQ: 48 = UTC; 0 = -12:00; 104 = +14:00.
constexpr uint8_t UTC_OFFSET_BIAS_Q = 48;
constexpr uint8_t MAX_OFFSET_Q = 104;
}  // namespace

bool localTimeParts(const uint32_t utcEpoch, const uint8_t clockUtcOffsetQ, std::tm& out) {
  if (utcEpoch < MIN_TRUSTED_EPOCH) return false;
  const int offsetQuarterHours = static_cast<int>(std::min(clockUtcOffsetQ, MAX_OFFSET_Q)) - UTC_OFFSET_BIAS_Q;
  const time_t local = static_cast<time_t>(utcEpoch) + static_cast<time_t>(offsetQuarterHours) * 15 * 60;
  std::tm parts = {};
  if (!gmtime_r(&local, &parts)) return false;
  out = parts;
  return true;
}

std::string formatClock(const int hour, const int minute, const bool twelveHour, const char* am, const char* pm) {
  const int h = std::clamp(hour, 0, 23);
  const int m = std::clamp(minute, 0, 59);
  char digits[16];
  if (!twelveHour) {
    snprintf(digits, sizeof(digits), "%02d:%02d", h, m);
    return digits;
  }
  snprintf(digits, sizeof(digits), "%d:%02d", h % 12 == 0 ? 12 : h % 12, m);
  std::string out = digits;
  const char* suffix = h >= 12 ? pm : am;
  if (suffix && suffix[0] != '\0') {
    out += ' ';
    out += suffix;
  }
  return out;
}

}  // namespace bookfusion
