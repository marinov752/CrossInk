#pragma once

#include <cstdint>
#include <ctime>
#include <string>

// Pure helpers for the time shown next to Settings > BookFusion > Last sync.
// No settings or i18n dependencies: the caller passes CrossPointSettings'
// clockUtcOffsetQ and the translated AM/PM strings (tr(STR_AM), tr(STR_PM)).
namespace bookfusion {

// Earliest epoch treated as a real clock reading (2000-01-01T00:00:00Z).
constexpr uint32_t MIN_TRUSTED_EPOCH = 946684800u;

// Local wall-clock parts of a UTC epoch. clockUtcOffsetQ is the persisted
// offset in quarter hours biased by 48, clamped like HalClock::formatTime to
// [-12:00, +14:00]. False (out untouched) for an untrusted epoch.
bool localTimeParts(uint32_t utcEpoch, uint8_t clockUtcOffsetQ, std::tm& out);

// "h:mm <pm>" / "h:mm <am>" (12-hour; 0 h is 12 am) or "HH:MM" (24-hour).
// am/pm are used as given (any length); a null or empty one is left out.
std::string formatClock(int hour, int minute, bool twelveHour, const char* am, const char* pm);

}  // namespace bookfusion
