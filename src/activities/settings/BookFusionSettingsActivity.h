#pragma once

#include "bookfusion/BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <FreeInkApp.h>
#include <FreeInkUIGfxRenderer.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "activities/Activity.h"
#include "components/OptionPopup.h"
#include "util/ButtonNavigator.h"

/**
 * Settings > BookFusion: account status, sign in / sign out, taking over the
 * Plugin Hub BookFusion plugin's sign-in, the sync options, and the last sync
 * result. Structure follows KOReaderSettingsActivity; the visible rows depend
 * on the account state.
 */
class BookFusionSettingsActivity final : public Activity {
 public:
  explicit BookFusionSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  using UiApp = freeink::ui::FreeInkApp<16, 4>;
  static constexpr uint8_t MAX_ROWS = 8;

  OptionPopup optionPopup;
  ButtonNavigator buttonNavigator;
  freeink::ui::ListNav listNav;

  // Visible rows (row kinds from the .cpp) and their texts; rebuilt on the main
  // task under the RenderLock, read by the render task.
  uint8_t rows[MAX_ROWS] = {};
  uint8_t rowCount = 0;
  std::string accountText;
  std::string lastSyncWhenText;    // "Last sync" value: local date and time, or "Never"
  std::string lastSyncStatusText;  // "Last sync" subtitle: the status text, may be empty
  bool pluginTokenAvailable = false;

  size_t selectedIndex = 0;
  freeink::ui::GfxRendererTarget uiTarget;  // must precede `app`: the app holds a reference to it
  UiApp app;
  // render() rebuilds the app's interaction table; loop() only routes touch
  // snapshots against it while this is true (the two run on different tasks).
  std::atomic<bool> uiReady{false};
  int topIndex = 0;  // viewport scroll position, decoupled from the selection
  bool ignoreInitialConfirmRelease = false;

  static void listScreen(UiApp::ScreenType& screen, void* user);
  static void onRowEvent(const freeink::ui::ActionEvent& event, void* user);
  static void provideRow(void* user, uint16_t row, freeink::ui::ListItem& item);
  void fillRow(uint16_t row, freeink::ui::ListItem& item);
  void moveSelection(size_t next);
  void buildListScreen(UiApp::ScreenType& screen);

  // Re-reads the store (and the plugin token file) and rebuilds the rows.
  void refresh();
  void handleSelection();
  void startSignIn();
  void startPluginImport();
  void confirmSignOut();
};

#endif  // CROSSINK_BOOKFUSION
