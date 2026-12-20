#pragma once

#include "bookfusion/BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <BookFusionAuthApi.h>
#include <WString.h>

#include <cstdint>
#include <memory>
#include <string>

#include "activities/CatalogActivity.h"

namespace freeink {
class SecureHttpClient;
}

/**
 * BookFusion sign-in, run in place from Settings > BookFusion.
 *
 * Default mode: OAuth device-code grant. Shows the user code, the verification
 * page and a QR of verification_uri_complete, polls the token endpoint every
 * `interval` seconds (slow_down adds 5 s), checks the code's expiry before each
 * poll, then reads the account id and username from GET /api/user/profile and
 * stores the session in BookFusionStore.
 *
 * Import mode: takes over a token from the Plugin Hub BookFusion plugin. The
 * token is checked with GET /api/user/profile before it is stored.
 *
 * CatalogActivity supplies Wi-Fi selection, the loading/error screens, the
 * auto-sleep inhibit, and Wi-Fi teardown on exit (on the device that restarts
 * to Home, like the other catalog screens). HTTP runs without the RenderLock.
 * The token and the device code are never logged.
 */
class BookFusionAuthActivity final : public CatalogActivity {
 public:
  BookFusionAuthActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);
  BookFusionAuthActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string importedToken);
  // Out of line: the session's complete type lives in the .cpp.
  ~BookFusionAuthActivity() override;

  void onEnter() override;
  void onExit() override;
  void loop() override;

 private:
  enum class Work : uint8_t { None, Begin, Poll, Profile };

  std::unique_ptr<freeink::SecureHttpClient> session;
  bookfusion::DeviceAuthStart start;  // holds the device code: never log
  bookfusion::DeviceCodeTimer timer;
  std::string token;     // access token waiting for the profile check: never log
  std::string shownUri;  // verification URI without the scheme
  std::string doneLine;  // "Signed in as ..." for the DONE screen
  freeink::ui::Rect qrRect{};
  Work pendingWork = Work::None;
  bool importMode = false;
  bool abortRequested = false;
  bool homeAfterAbort = false;

  int listCount() const override { return 0; }
  bool hasSearch() const override { return false; }
  void activateIndex(int) override {}
  void performSearch(const std::string&) override {}
  void downloadFinished(bool) override {}
  void startBrowse() override;
  void wifiSelectionCancelled() override;
  void onBackButton() override;
  bool handleCustomInput() override;
  void buildScreen(UiScreen& screen) override;
  void drawFooter() override;

  void buildAuthScreen(UiScreen& screen);
  // Network steps: called from loop() without the RenderLock held.
  void beginNow();
  void pollNow();
  void profileNow();
  int send(const char* path, const char* method, const std::string& body, bool withToken, String& out);
  bool pollAbortInput();
  // Leaves the screen. signedIn=false reports a cancelled result.
  void leave(bool signedIn);
  void wipeSecrets();
};

#endif  // CROSSINK_BOOKFUSION
