#include "BookFusionAuthActivity.h"

#if CROSSINK_BOOKFUSION

#include <Arduino.h>
#include <BookFusionStore.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <SecureHttpClient.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#include "MappedInputManager.h"
#include "SdCardFontSystem.h"
#include "components/CatalogScreens.h"
#include "components/TouchHeaderBackButton.h"
#include "components/UITheme.h"
#include "util/PluginHttp.h"
#include "util/QrUtils.h"

namespace fui = freeink::ui;

namespace {
constexpr const char* TAG = "BFAUTH";
// Each account call is small; a dead connection should not hold the screen.
constexpr uint32_t HTTP_TIMEOUT_MS = 10000;
// TLS handshake floor, same values as KOReaderSyncClient's MIN_FREE_HEAP_FOR_TLS
// and MIN_MAX_ALLOC_HEAP_FOR_TLS.
constexpr uint32_t MIN_FREE_HEAP = 35000;
constexpr uint32_t MIN_MAX_ALLOC = 20000;
// send() result when the heap is below the TLS floor (pluginhttp uses -1); the
// parsers turn it into PollOutcome/ProfileOutcome::LowMemory.
constexpr int LOW_MEMORY = bookfusion::STATUS_LOW_MEMORY;
constexpr int16_t QR_SIZE = 180;
constexpr size_t MAX_DONE_LINE = 128;

void wipeString(std::string& value) {
  std::fill(value.begin(), value.end(), '\0');
  value.clear();
}

std::string withoutScheme(const std::string& uri) {
  const size_t schemeEnd = uri.find("://");
  return schemeEnd == std::string::npos ? uri : uri.substr(schemeEnd + 3);
}
}  // namespace

BookFusionAuthActivity::BookFusionAuthActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : CatalogActivity("BookFusionAuth", renderer, mappedInput) {}

BookFusionAuthActivity::BookFusionAuthActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                               std::string importedToken)
    : CatalogActivity("BookFusionAuth", renderer, mappedInput), token(std::move(importedToken)), importMode(true) {}

BookFusionAuthActivity::~BookFusionAuthActivity() { wipeSecrets(); }

void BookFusionAuthActivity::onEnter() {
  RenderLock lock;
  CatalogActivity::onEnter();
  BOOKFUSION_STORE.ensureLoaded();
  // Reader font caches are rebuildable; give their RAM to TLS.
  sdFontSystem.releaseForNetwork(renderer);
  session = makeUniqueNoThrow<freeink::SecureHttpClient>();
  if (session) {
    session->setReuse(true);
  } else {
    LOG_ERR(TAG, "OOM: HTTP session; using per-request connections");
  }
  state = State::CHECK_WIFI;
  statusMessage = tr(STR_CHECKING_WIFI);
  requestUpdate();
  checkAndConnectWifi();
}

void BookFusionAuthActivity::onExit() {
  wipeSecrets();
  session.reset();  // drop TLS before Wi-Fi teardown
  CatalogActivity::onExit();
}

void BookFusionAuthActivity::wipeSecrets() {
  wipeString(token);
  wipeString(start.deviceCode);
}

// Input and view state share the RenderLock; network work is queued by input
// handlers and runs here without it, after the loading screen has been drawn.
void BookFusionAuthActivity::loop() {
  Work work;
  {
    RenderLock lock;
    UiListActivity::loop();
    work = pendingWork;
    pendingWork = Work::None;
  }
  if (work == Work::None) return;
  // Polls run behind the code screen, which is already on the display.
  if (work != Work::Poll) requestUpdateAndWait();
  switch (work) {
    case Work::Begin:
      beginNow();
      break;
    case Work::Poll:
      pollNow();
      break;
    case Work::Profile:
      profileNow();
      break;
    default:
      break;
  }
}

void BookFusionAuthActivity::startBrowse() {
  beginLoading();
  if (token.empty()) {
    pendingWork = Work::Begin;
    return;
  }
  // A token from the plugin, or one whose profile check failed: (re)check it.
  statusMessage = tr(STR_BOOKFUSION_CHECKING_ACCOUNT);
  pendingWork = Work::Profile;
}

void BookFusionAuthActivity::wifiSelectionCancelled() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  leave(false);
}

void BookFusionAuthActivity::onBackButton() { leave(false); }

void BookFusionAuthActivity::leave(const bool signedIn) {
  wipeSecrets();
  ActivityResult result;
  result.isCancelled = !signedIn;
  setResult(std::move(result));
  finish();
}

bool BookFusionAuthActivity::handleCustomInput() {
  if (state == State::AUTH) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        TouchHeaderBackButton::wasTapped(mappedInput, renderer)) {
      leave(false);
      return true;
    }
    if (timer.due(millis())) pendingWork = Work::Poll;
    return true;
  }
  if (state == State::DONE) {
    int x = 0, y = 0;
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y)) {
      leave(true);
    }
    return true;
  }
  return CatalogActivity::handleCustomInput();
}

// shouldAbort for pluginhttp::request: Back (or the header back button) cancels
// the request in flight; the Home gesture cancels and then goes Home.
bool BookFusionAuthActivity::pollAbortInput() {
  RenderLock lock;
  mappedInput.update();
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
      TouchHeaderBackButton::wasTapped(mappedInput, renderer)) {
    abortRequested = true;
  }
  if (mappedInput.wasHomeGesture()) abortRequested = homeAfterAbort = true;
  return abortRequested;
}

int BookFusionAuthActivity::send(const char* path, const char* method, const std::string& body, const bool withToken,
                                 String& out) {
  if (ESP.getFreeHeap() < MIN_FREE_HEAP || ESP.getMaxAllocHeap() < MIN_MAX_ALLOC) {
    LOG_ERR(TAG, "Low heap for TLS (%u free, %u max block)", static_cast<unsigned>(ESP.getFreeHeap()),
            static_cast<unsigned>(ESP.getMaxAllocHeap()));
    return LOW_MEMORY;
  }
  pluginhttp::Headers headers;
  headers.reserve(3);
  headers.emplace_back("Accept", bookfusion::ACCEPT_HEADER_VALUE);
  if (!body.empty()) headers.emplace_back("Content-Type", bookfusion::CONTENT_TYPE_JSON);
  if (withToken) headers.emplace_back("Authorization", bookfusion::bearerHeaderValue(token));
  abortRequested = homeAfterAbort = false;
  const int status = pluginhttp::request(
      session.get(), std::string(bookfusion::BASE_URL) + path, method, body, headers, out,
      bookfusion::MAX_AUTH_RESPONSE, nullptr, [this] { return pollAbortInput(); }, HTTP_TIMEOUT_MS);
  for (auto& header : headers) wipeString(header.second);
  return status;
}

void BookFusionAuthActivity::beginNow() {
  std::string body;
  String response;
  const bool bodyOk = bookfusion::buildDeviceStartBody(BOOKFUSION_STORE.getClientId().c_str(), body);
  const int status = bodyOk ? send(bookfusion::DEVICE_AUTH_PATH, "POST", body, false, response) : -1;

  RenderLock lock;
  if (abortRequested) {
    if (homeAfterAbort) {
      wipeSecrets();
      onGoHome();
      return;
    }
    leave(false);
    return;
  }
  if (status == LOW_MEMORY) {
    fail(StrId::STR_MEMORY_ERROR);
    return;
  }
  if (!bodyOk || !bookfusion::parseDeviceStart(status, response.c_str(), response.length(), start)) {
    LOG_ERR(TAG, "Device sign-in could not start (HTTP %d)", status);
    fail(status < 0 ? StrId::STR_CONNECTION_FAILED : StrId::STR_PLUGIN_AUTH_FAILED);
    return;
  }
  shownUri = withoutScheme(start.verificationUri);
  timer.start(millis(), start.intervalSec, start.expiresInSec);
  state = State::AUTH;
  requestUpdate();
}

void BookFusionAuthActivity::pollNow() {
  const uint32_t now = millis();
  if (timer.expired(now)) {
    RenderLock lock;
    wipeString(start.deviceCode);
    fail(StrId::STR_BOOKFUSION_SIGN_IN_EXPIRED);
    return;
  }
  timer.scheduleNext(now);

  std::string body;
  String response;
  const bool bodyOk = bookfusion::buildTokenPollBody(BOOKFUSION_STORE.getClientId().c_str(), start.deviceCode, body);
  const int status = bodyOk ? send(bookfusion::TOKEN_PATH, "POST", body, false, response) : -1;
  wipeString(body);
  std::string newToken;
  const auto outcome = bodyOk ? bookfusion::parseTokenPoll(status, response.c_str(), response.length(), newToken)
                              : bookfusion::PollOutcome::Failed;
  response = String();

  RenderLock lock;
  if (abortRequested) {
    wipeString(newToken);
    if (homeAfterAbort) {
      wipeSecrets();
      onGoHome();
      return;
    }
    leave(false);
    return;
  }
  switch (outcome) {
    case bookfusion::PollOutcome::Token:
      token = std::move(newToken);
      wipeString(start.deviceCode);
      state = State::LOADING;
      statusMessage = tr(STR_BOOKFUSION_CHECKING_ACCOUNT);
      pendingWork = Work::Profile;
      requestUpdate(true);
      return;
    case bookfusion::PollOutcome::Pending:
      return;
    case bookfusion::PollOutcome::Transient:
      LOG_DBG(TAG, "Token poll: no answer (HTTP %d), polling on", status);
      return;
    case bookfusion::PollOutcome::LowMemory:
      // send() logged the heap. Retry starts a fresh code once memory is back.
      wipeString(start.deviceCode);
      fail(StrId::STR_MEMORY_ERROR);
      return;
    case bookfusion::PollOutcome::SlowDown:
      timer.slowDown();
      LOG_DBG(TAG, "Token poll: slow_down, interval now %u ms", static_cast<unsigned>(timer.intervalMs()));
      return;
    case bookfusion::PollOutcome::Expired:
      wipeString(start.deviceCode);
      fail(StrId::STR_BOOKFUSION_SIGN_IN_EXPIRED);
      return;
    case bookfusion::PollOutcome::Denied:
      wipeString(start.deviceCode);
      fail(StrId::STR_BOOKFUSION_SIGN_IN_DENIED);
      return;
    case bookfusion::PollOutcome::Failed:
    default:
      LOG_ERR(TAG, "Token poll failed (HTTP %d, %s)", status, bookfusion::pollOutcomeName(outcome));
      wipeString(start.deviceCode);
      fail(StrId::STR_PLUGIN_AUTH_FAILED);
      return;
  }
}

void BookFusionAuthActivity::profileNow() {
  String response;
  const int status = send(bookfusion::PROFILE_PATH, "GET", std::string(), true, response);
  bookfusion::Profile profile;
  const auto outcome = bookfusion::parseProfile(status, response.c_str(), response.length(), profile);
  response = String();  // the full profile holds personal fields

  RenderLock lock;
  if (abortRequested) {
    if (homeAfterAbort) {
      wipeSecrets();
      onGoHome();
      return;
    }
    leave(false);
    return;
  }
  switch (outcome) {
    case bookfusion::ProfileOutcome::Ok: {
      if (!BOOKFUSION_STORE.signIn(token, profile.id, profile.username.c_str())) {
        // Keep the token: Retry checks it again and saves.
        fail(StrId::STR_BOOKFUSION_SAVE_FAILED);
        return;
      }
      wipeString(token);
      importMode = false;
      const std::string& name = BOOKFUSION_STORE.getUsername();
      if (name.empty()) {
        doneLine = tr(STR_BOOKFUSION_SIGNED_IN);
      } else {
        char line[MAX_DONE_LINE];
        snprintf(line, sizeof(line), tr(STR_BOOKFUSION_SIGNED_IN_AS_FORMAT), name.c_str());
        doneLine = line;
      }
      LOG_INF(TAG, "Signed in to BookFusion");
      state = State::DONE;
      requestUpdate();
      return;
    }
    case bookfusion::ProfileOutcome::Unauthorized:
      // parseProfile logged the status. Retry starts a fresh device-code sign-in.
      wipeString(token);
      fail(importMode ? StrId::STR_BOOKFUSION_PLUGIN_TOKEN_REJECTED : StrId::STR_PLUGIN_AUTH_FAILED);
      importMode = false;
      return;
    case bookfusion::ProfileOutcome::Transient:
      fail(StrId::STR_CONNECTION_FAILED);
      return;
    case bookfusion::ProfileOutcome::LowMemory:
      // Keep the token: Retry checks it again.
      fail(StrId::STR_MEMORY_ERROR);
      return;
    case bookfusion::ProfileOutcome::Failed:
    default:
      LOG_ERR(TAG, "Profile request failed (HTTP %d)", status);
      fail(StrId::STR_PLUGIN_AUTH_FAILED);
      return;
  }
}

void BookFusionAuthActivity::buildScreen(UiScreen& screen) {
  qrRect = fui::Rect{};
  screenHeader(screen, tr(STR_BOOKFUSION));
  if (buildStatusScreen(screen)) return;
  switch (state) {
    case State::AUTH:
      buildAuthScreen(screen);
      return;
    case State::DONE:
      catalogCenteredBlock(screen, {{tr(STR_BOOKFUSION_SIGNED_IN_OK), true}, {doneLine.c_str()}});
      return;
    default:
      return;
  }
}

void BookFusionAuthActivity::buildAuthScreen(UiScreen& screen) {
  fui::TextStyle centered = screen.theme().bodyText;
  centered.align = fui::TextAlign::Center;
  fui::TextStyle steps = centered;
  steps.maxLines = 3;
  fui::TextStyle code = screen.theme().titleText;
  code.align = fui::TextAlign::Center;
  code.bold = true;
  const int16_t lh = screen.target().lineHeight(centered.font);
  const int16_t gap = screen.theme().spaceMd;
  const int16_t pad = static_cast<int16_t>(UITheme::getInstance().getMetrics().contentSidePadding);
  const fui::Insets sides{0, pad, 0, pad};
  const int16_t width = static_cast<int16_t>(screen.body().width - 2 * pad);

  const char* instructions = tr(STR_BOOKFUSION_SIGN_IN_STEPS);
  const int16_t stepsH = std::max(lh, fui::measureWrappedText(screen.target(), instructions, steps, width).height);
  screen.target().text(screen.takeTop(stepsH, gap).inset(sides), instructions, steps);
  screen.target().text(screen.takeTop(lh, gap).inset(sides), shownUri.c_str(), centered);
  screen.target().text(screen.takeTop(screen.target().lineHeight(code.font), gap).inset(sides), start.userCode.c_str(),
                       code);

  const fui::Rect band = screen.takeTop(QR_SIZE, gap);
  qrRect = fui::Rect{static_cast<int16_t>(band.x + (band.width - QR_SIZE) / 2), band.y, QR_SIZE, QR_SIZE};

  screen.target().text(screen.takeTop(lh).inset(sides), tr(STR_PLUGIN_AUTH_WAITING), centered);
}

void BookFusionAuthActivity::drawFooter() {
  // FreeInkUI has no QR component: draw it over the reserved band after the app.
  if (state == State::AUTH && qrRect.width > 0) {
    QrUtils::drawQrCode(renderer, Rect{qrRect.x, qrRect.y, qrRect.width, qrRect.height}, start.qrPayload());
  }
  MappedInputManager::Labels labels;
  switch (state) {
    case State::ERROR:
      labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_RETRY), "", "");
      break;
    case State::DONE:
      labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OK), "", "");
      break;
    default:  // CHECK_WIFI / LOADING / AUTH
      labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
      break;
  }
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

#endif  // CROSSINK_BOOKFUSION
