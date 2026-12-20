#pragma once

#include <cstdint>

// CrossInk BookFusion fork: the persisted values of the two BookFusion
// shortcut actions (CrossPointSettings::BOOKFUSION_SYNC / BOOKFUSION_SYNC_SLEEP)
// and the one-time move of the values earlier fork firmware saved.
//
// The first fork firmware appended the actions to SHORT_PWRBTN as 41 and 42,
// the numbers upstream CrossInk gives its own next two actions. They now use
// 240/241. Settings files written from then on carry `bookFusionShortcutIds: 2`;
// a file without it was written while 41/42 could only mean the BookFusion
// actions, so those are moved on load. A file that carries the marker is left
// alone: 41/42 there are upstream's actions.
//
// Standalone (no Arduino, no settings headers) so the native tests can use it.
namespace bookfusion {
namespace shortcutids {

inline constexpr uint8_t kSync = 240;
inline constexpr uint8_t kSyncSleep = 241;
inline constexpr uint8_t kLegacySync = 41;
inline constexpr uint8_t kLegacySyncSleep = 42;

// crossink-settings.json key and its values.
inline constexpr char kSchemaKey[] = "bookFusionShortcutIds";
inline constexpr uint8_t kLegacySchema = 1;  // key absent: 41/42 are the BookFusion actions
inline constexpr uint8_t kSchema = 2;        // 240/241

// The value to use for a shortcut setting loaded from a file with `savedSchema`.
constexpr uint8_t migrate(const uint8_t saved, const uint8_t savedSchema) {
  if (savedSchema >= kSchema) return saved;
  if (saved == kLegacySync) return kSync;
  if (saved == kLegacySyncSleep) return kSyncSleep;
  return saved;
}

}  // namespace shortcutids
}  // namespace bookfusion
