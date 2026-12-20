#pragma once

// Entry points for the small `#if CROSSINK_BOOKFUSION` hunks in upstream files
// (main loop, ActivityManager::goToSleep, network restarts, Wi-Fi selection,
// shortcut dispatch, Frontlight panel, BookMoveUtils). Main task only.

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <string>

#include "CrossPointSettings.h"

namespace bookfusion {

// setup(), once storage is ready and before the reader starts: signed in, makes
// the never-freed objects of a radio session up front (net::prepareRadio()), so
// they sit low in the heap instead of between the Wi-Fi driver's buffers.
void prepareAtBoot();
// Main loop, every iteration: applies finished background jobs and starts the
// after-exit delivery when the worker is free.
void poll();
// Stops any BookFusion network job and waits (bounded) until the radio is
// free: silentRestartToNetwork(), WifiSelectionActivity::onEnter(), sleep.
// `callerTakesRadio` false: the caller does not use the radio next (sign-out), so
// the radio of a job that did not stop in time is switched off once it has ended.
void cancelNetworkAndWait(bool callerTakesRadio = true);
// Activity::onEnter(): a screen that drives the radio itself (ESP-NOW Nearby
// screens, the file-transfer hotspot, Calibre) cancels a running sync job
// before it starts the radio (one radio owner at a time).
void onActivityEnter(const char* activityName);
// ActivityManager::goToSleep(), after the sleep screen and plugin delivery.
void deliverOnSleep();
// A BookFusion job may hold the radio (the single network-owner flag).
bool networkBusy();

inline bool isShortcutAction(const CrossPointSettings::SHORT_PWRBTN action) {
  return action == CrossPointSettings::SHORT_PWRBTN::BOOKFUSION_SYNC ||
         action == CrossPointSettings::SHORT_PWRBTN::BOOKFUSION_SYNC_SLEEP;
}
// BOOKFUSION_SYNC outside the EPUB reader (drain pending pushes with popups)
// and BOOKFUSION_SYNC_SLEEP anywhere (deliver on this sleep, then sleep).
bool handleGlobalShortcut(CrossPointSettings::SHORT_PWRBTN action);
// "Sync & Transfer" > "BookFusion: sync now" outside the reader.
bool syncNowOutsideReader();

// BookMoveUtils: a book moved or renamed from oldPath to newPath; its
// <book>.meta.json sidecar follows it.
void moveSidecar(const std::string& oldPath, const std::string& newPath);

}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
