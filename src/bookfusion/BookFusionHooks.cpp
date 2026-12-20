#include "BookFusionHooks.h"

#if CROSSINK_BOOKFUSION

#include <BookFusionSidecar.h>
#include <BookFusionStore.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>

#include <cstring>

#include "BookFusionNet.h"
#include "BookFusionShortcutIds.h"
#include "BookFusionSyncService.h"
#include "GlobalActions.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"

extern GfxRenderer renderer;

namespace bookfusion {
namespace {

// The persisted shortcut values and the ones the settings migration moves to are the same numbers.
static_assert(CrossPointSettings::BOOKFUSION_SYNC == shortcutids::kSync);
static_assert(CrossPointSettings::BOOKFUSION_SYNC_SLEEP == shortcutids::kSyncSleep);

// Upstream screens that drive the radio themselves without going through
// WifiSelectionActivity or silentRestartToNetwork() (which cancel BookFusion
// first): ESP-NOW (Nearby transfer, position and stats sync) and the
// file-transfer hotspot / Calibre screens.
constexpr const char* kRadioScreens[] = {"NearbyBookTransfer", "NearbyBookPositionSync", "NearbyStatsSync",
                                         "CrossPointWebServer", "CalibreConnect"};

bool isRadioScreen(const char* activityName) {
  for (const char* name : kRadioScreens) {
    if (strcmp(name, activityName) == 0) return true;
  }
  return false;
}

bool radioScreenOpen() {
  for (const char* name : kRadioScreens) {
    if (activityManager.hasActivityNamed(name)) return true;
  }
  return false;
}

}  // namespace

void onActivityEnter(const char* activityName) {
  if (!activityName || !isRadioScreen(activityName)) return;
  // Also a finished reader job that was not released yet: the screen owns the radio now.
  if (SyncWorker::instance().busy() || BFSYNC.readerJobPending()) BFSYNC.cancelAndWait();
}

void prepareAtBoot() {
  if (BOOKFUSION_STORE.isSignedIn()) net::prepareRadio();
}

void poll() {
  // Backstop for onActivityEnter() (a screen that skips Activity::onEnter()).
  // Only a running job needs the radio check (it walks the activity stack).
  const bool radioScreen = SyncWorker::instance().running() && radioScreenOpen();
  // DESIGN §5.4: the after-exit delivery runs once Home is in front, never
  // under another screen (which may be about to use the radio itself).
  BFSYNC.poll(activityManager.isHomeActivity(), radioScreen);
}

void cancelNetworkAndWait(const bool callerTakesRadio) { BFSYNC.cancelAndWait(callerTakesRadio); }

void deliverOnSleep() { BFSYNC.deliverOnSleep(); }

bool networkBusy() { return networkOwned(); }

bool syncNowOutsideReader() {
  BFSYNC.syncOutsideReader(renderer);
  activityManager.requestUpdate();
  return true;
}

bool handleGlobalShortcut(const CrossPointSettings::SHORT_PWRBTN action) {
  if (action == CrossPointSettings::SHORT_PWRBTN::BOOKFUSION_SYNC) return syncNowOutsideReader();
  if (action != CrossPointSettings::SHORT_PWRBTN::BOOKFUSION_SYNC_SLEEP) return false;
  // The reader captures its position in onExit(); goToSleep() then delivers
  // it even when closing sync is Manual. A failed push stays pending.
  BFSYNC.forceDeliveryOnNextSleep();
  enterDeepSleep();
  return true;
}

void moveSidecar(const std::string& oldPath, const std::string& newPath) {
  if (oldPath == newPath) return;
  std::string from;
  std::string to;
  if (!sidecar::pathFor(oldPath.c_str(), from) || !sidecar::pathFor(newPath.c_str(), to)) return;
  if (!Storage.exists(from.c_str())) return;
  if (Storage.exists(to.c_str())) {
    LOG_ERR("BFSYNC", "Sidecar not moved: the destination already has one");
    return;
  }
  if (!Storage.rename(from.c_str(), to.c_str())) LOG_ERR("BFSYNC", "Sidecar move failed");
}

}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
