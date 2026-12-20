#include "BookFusionSettingsActivity.h"

#if CROSSINK_BOOKFUSION

#include <BookFusionStore.h>
#include <BookFusionTimeText.h>
#include <DateFormatting.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string_view>
#include <utility>

#include "BookFusionAuthActivity.h"
#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/util/ConfirmationActivity.h"
#include "bookfusion/BookFusionHighlights.h"
#include "bookfusion/BookFusionHooks.h"
#include "components/TouchHeaderBackButton.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/UiAppHelpers.h"
#include "util/InputReleaseGuard.h"
#include "util/PluginLocations.h"

namespace fui = freeink::ui;

namespace {
constexpr const char* TAG = "BFSET";
// Sign-out (BookFusionStore, which cannot include src/) deletes the folders the highlight sync writes.
static_assert(std::string_view(BookFusionStore::HIGHLIGHT_DIR) == bookfusion::hlsync::kDir,
              "sign-out must delete the highlight maps");
static_assert(std::string_view(BookFusionStore::RECOVERY_DIR) == bookfusion::hlsync::kRecoveryDir,
              "sign-out must delete the recovery file");
// Plugin Hub "BookFusion" plugin: folder name and its token file (device.json
// declares token {file: "token.json", path: "token"}).
constexpr const char* PLUGIN_NAME = "bookfusion";
constexpr const char* PLUGIN_TOKEN_FILE = "/token.json";
constexpr size_t MAX_ACCOUNT_TEXT = 128;

// Row kinds, in display order. Headings attach to the first row of their group.
enum RowKind : uint8_t {
  ROW_ACCOUNT,     // status; activating it signs in when needed
  ROW_SIGN_IN,     // "Sign in" / "Sign in again"; shown when not signed in or after a 401
  ROW_USE_PLUGIN,  // "Use BookFusion plugin sign-in"; only when signed out and the plugin has a token
  ROW_SIGN_OUT,    // shown when signed in
  ROW_OPEN_SYNC,   // "When opening a book or waking": Automatic / Ask first / Manual
  ROW_CLOSE_SYNC,  // "When closing a book or sleeping": Automatic / Manual
  ROW_HIGHLIGHTS,  // "Highlights & notes": On / Off (stage 2)
  ROW_LAST_SYNC,   // read-only
  ROW_KIND_COUNT
};
// Popup index == persisted enum value.
constexpr StrId OPEN_SYNC_OPTIONS[] = {StrId::STR_BOOKFUSION_AUTOMATIC, StrId::STR_BOOKFUSION_ASK_FIRST,
                                       StrId::STR_BOOKFUSION_MANUAL};
constexpr StrId CLOSE_SYNC_OPTIONS[] = {StrId::STR_BOOKFUSION_AUTOMATIC, StrId::STR_BOOKFUSION_MANUAL};
constexpr int OPEN_SYNC_COUNT = static_cast<int>(sizeof(OPEN_SYNC_OPTIONS) / sizeof(OPEN_SYNC_OPTIONS[0]));
constexpr int CLOSE_SYNC_COUNT = static_cast<int>(sizeof(CLOSE_SYNC_OPTIONS) / sizeof(CLOSE_SYNC_OPTIONS[0]));
static_assert(static_cast<int>(BookFusionOpenSync::Manual) == OPEN_SYNC_COUNT - 1, "open sync options follow the enum");
static_assert(static_cast<int>(BookFusionCloseSync::Manual) == CLOSE_SYNC_COUNT - 1,
              "close sync options follow the enum");
constexpr fui::ActionId ACTION_ROW = 1;

bool signInNeeded() { return !BOOKFUSION_STORE.isSignedIn() || BOOKFUSION_STORE.getNeedsRelink(); }

std::string pluginTokenPath() {
  std::string dir = PluginLocations::findPluginDirOnDisk(PLUGIN_NAME);
  if (dir.empty()) return {};
  return dir + PLUGIN_TOKEN_FILE;
}

void wipeString(std::string& value) {
  std::fill(value.begin(), value.end(), '\0');
  value.clear();
}

char dateSeparator() {
  switch (SETTINGS.dateSeparator) {
    case CrossPointSettings::DATE_SEPARATOR_PERIOD:
      return '.';
    case CrossPointSettings::DATE_SEPARATOR_HYPHEN:
      return '-';
    default:
      return '/';
  }
}

// "<date> <time>" in the device's local time (Clock offset, date and clock
// formats from Settings), or "" when the epoch is not trusted.
std::string formatLocalTime(const uint32_t epoch) {
  std::tm parts = {};
  if (!bookfusion::localTimeParts(epoch, SETTINGS.clockUtcOffsetQ, parts)) return {};
  char date[32];
  if (!formatDateParts(date, sizeof(date), static_cast<uint16_t>(parts.tm_year + 1900),
                       static_cast<uint8_t>(parts.tm_mon + 1), static_cast<uint8_t>(parts.tm_mday), SETTINGS.dateFormat,
                       dateSeparator())) {
    return {};
  }
  std::string out = date;
  out += ' ';
  out += bookfusion::formatClock(parts.tm_hour, parts.tm_min, SETTINGS.clockFormat == 1, tr(STR_AM), tr(STR_PM));
  return out;
}

const char* openSyncLabel() {
  return I18N.get(OPEN_SYNC_OPTIONS[static_cast<uint8_t>(BOOKFUSION_STORE.getOpenSync())]);
}

const char* closeSyncLabel() {
  return I18N.get(CLOSE_SYNC_OPTIONS[static_cast<uint8_t>(BOOKFUSION_STORE.getCloseSync())]);
}

std::string accountStatusText() {
  if (!BOOKFUSION_STORE.isSignedIn()) return tr(STR_BOOKFUSION_NOT_SIGNED_IN);
  if (BOOKFUSION_STORE.getNeedsRelink()) return tr(STR_BOOKFUSION_SIGN_IN_AGAIN);
  const std::string& name = BOOKFUSION_STORE.getUsername();
  if (name.empty()) return tr(STR_BOOKFUSION_SIGNED_IN);
  char text[MAX_ACCOUNT_TEXT];
  snprintf(text, sizeof(text), tr(STR_BOOKFUSION_SIGNED_IN_AS_FORMAT), name.c_str());
  return text;
}

// The read-only "Last sync" row: the time is the row's short value and the
// status a wrapped subtitle under the label, so a long status can neither
// cover the label nor run off the screen.
void lastSyncTexts(std::string& when, std::string& status) {
  status = BOOKFUSION_STORE.getLastStatus();
  when = formatLocalTime(BOOKFUSION_STORE.getLastStatusEpoch());
  if (status.empty() && when.empty()) when = tr(STR_NEVER);
}
}  // namespace

BookFusionSettingsActivity::BookFusionSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : Activity("BookFusionSettings", renderer, mappedInput),
      uiTarget(makeUiTarget(renderer)),
      app(uiTarget, uiTarget.deviceContext()) {}

void BookFusionSettingsActivity::onRowEvent(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<BookFusionSettingsActivity*>(user);
  {
    // listNav and the viewport are render-owned; the render task may be mid-pass on S3.
    RenderLock lock(*self);
    if (event.value < 0 || event.value >= self->rowCount) return;
    self->selectedIndex = static_cast<size_t>(event.value);
    self->listNav.selected = event.value;
    self->topIndex = self->listNav.top;
  }
  // Activation opens a sub-activity or repaints a new value; a lingering flash
  // would gray an unrelated row.
  self->app.clearTapFlash();
  self->handleSelection();
}

void BookFusionSettingsActivity::onEnter() {
  Activity::onEnter();

  ignoreInitialConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  selectedIndex = 0;
  listNav.selected = 0;
  listNav.top = 0;
  uiReady = false;
  topIndex = 0;
  applySharedUiTheme(app, uiTarget);
  app.on(ACTION_ROW, &BookFusionSettingsActivity::onRowEvent, this);
  app.setScreen(&BookFusionSettingsActivity::listScreen, this);
  refresh();
  requestUpdate();
}

void BookFusionSettingsActivity::onExit() { Activity::onExit(); }

void BookFusionSettingsActivity::refresh() {
  // Storage and formatting happen before taking the lock the render task needs.
  BOOKFUSION_STORE.ensureLoaded();
  bool pluginToken = false;
  if (!BOOKFUSION_STORE.isSignedIn()) {
    const std::string path = pluginTokenPath();
    std::string candidate;
    pluginToken = !path.empty() && BookFusionStore::readPluginTokenFile(path.c_str(), candidate);
    wipeString(candidate);
  }
  std::string account = accountStatusText();
  std::string lastSyncTime;
  std::string lastSyncStatus;
  lastSyncTexts(lastSyncTime, lastSyncStatus);

  RenderLock lock(*this);
  pluginTokenAvailable = pluginToken;
  accountText = std::move(account);
  lastSyncWhenText = std::move(lastSyncTime);
  lastSyncStatusText = std::move(lastSyncStatus);
  rowCount = 0;
  const auto add = [this](const RowKind kind) {
    if (rowCount < MAX_ROWS) rows[rowCount++] = kind;
  };
  add(ROW_ACCOUNT);
  if (signInNeeded()) add(ROW_SIGN_IN);
  if (!BOOKFUSION_STORE.isSignedIn() && pluginTokenAvailable) add(ROW_USE_PLUGIN);
  if (BOOKFUSION_STORE.isSignedIn()) add(ROW_SIGN_OUT);
  add(ROW_OPEN_SYNC);
  add(ROW_CLOSE_SYNC);
  add(ROW_HIGHLIGHTS);
  add(ROW_LAST_SYNC);
  if (selectedIndex >= rowCount) selectedIndex = rowCount - 1;
  listNav.selected = static_cast<int>(selectedIndex);
}

void BookFusionSettingsActivity::moveSelection(const size_t next) {
  {
    RenderLock lock(*this);
    selectedIndex = next;
    listNav.selected = static_cast<int>(next);
    listNav.top = topIndex;
    listNav.follow(rowCount);
    topIndex = listNav.top;
  }
  requestUpdate();
}

void BookFusionSettingsActivity::loop() {
  if (optionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return;
  if (InputReleaseGuard::consumeInitialRelease(mappedInput, MappedInputManager::Button::Confirm,
                                               ignoreInitialConfirmRelease)) {
    return;
  }

  if (TouchHeaderBackButton::wasTapped(mappedInput, renderer) ||
      mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    finishAfterBackPress();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    handleSelection();
    return;
  }

  // Touch goes through the FreeInkApp: render() registered the row hit rects.
  if (uiReady) {
    const fui::InputSnapshot snap = touchSnapshotFrom(mappedInput);
    if (snap.touchPressed || snap.touchReleased) {
      const auto event = app.route(snap);
      if (app.invalidated()) requestUpdate();
      if (event) return;  // dispatched to onRowEvent
    }
  }

  const size_t count = rowCount;
  if (count == 0) return;
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    {
      RenderLock lock(*this);
      listNav.top = topIndex;
      const int page = listNav.pageRowsFor(static_cast<int>(count));
      listNav.scrollBy(swipe == MappedInputManager::SwipeDir::Up ? page : -page, static_cast<int>(count));
      topIndex = listNav.top;
    }
    requestUpdate();
    return;
  }

  buttonNavigator.onNext([this, count] { moveSelection((selectedIndex + 1) % count); });
  buttonNavigator.onPrevious([this, count] { moveSelection((selectedIndex + count - 1) % count); });
}

void BookFusionSettingsActivity::handleSelection() {
  if (optionPopup.isActive() || selectedIndex >= rowCount) return;

  switch (rows[selectedIndex]) {
    case ROW_ACCOUNT:
    case ROW_SIGN_IN:
      if (signInNeeded()) startSignIn();
      break;
    case ROW_USE_PLUGIN:
      startPluginImport();
      break;
    case ROW_SIGN_OUT:
      confirmSignOut();
      break;
    case ROW_OPEN_SYNC:
      optionPopup.show(StrId::STR_BOOKFUSION_OPEN_SYNC, OPEN_SYNC_OPTIONS, OPEN_SYNC_COUNT,
                       static_cast<int>(BOOKFUSION_STORE.getOpenSync()), [](const int selected) {
                         if (selected < 0 || selected >= OPEN_SYNC_COUNT) return;
                         const auto value = static_cast<BookFusionOpenSync>(selected);
                         if (value == BOOKFUSION_STORE.getOpenSync()) return;
                         BOOKFUSION_STORE.setOpenSync(value);
                         if (!BOOKFUSION_STORE.saveToFile()) LOG_ERR(TAG, "Could not save the open sync option");
                       });
      requestUpdate();
      break;
    case ROW_CLOSE_SYNC:
      optionPopup.show(StrId::STR_BOOKFUSION_CLOSE_SYNC, CLOSE_SYNC_OPTIONS, CLOSE_SYNC_COUNT,
                       static_cast<int>(BOOKFUSION_STORE.getCloseSync()), [](const int selected) {
                         if (selected < 0 || selected >= CLOSE_SYNC_COUNT) return;
                         const auto value = static_cast<BookFusionCloseSync>(selected);
                         if (value == BOOKFUSION_STORE.getCloseSync()) return;
                         BOOKFUSION_STORE.setCloseSync(value);
                         if (!BOOKFUSION_STORE.saveToFile()) LOG_ERR(TAG, "Could not save the close sync option");
                       });
      requestUpdate();
      break;
    case ROW_HIGHLIGHTS:
      BOOKFUSION_STORE.setSyncHighlights(!BOOKFUSION_STORE.getSyncHighlights());
      if (!BOOKFUSION_STORE.saveToFile()) LOG_ERR(TAG, "Could not save the highlights option");
      requestUpdate();
      break;
    case ROW_LAST_SYNC:
    default:
      break;
  }
}

void BookFusionSettingsActivity::startSignIn() {
  auto auth = makeUniqueNoThrow<BookFusionAuthActivity>(renderer, mappedInput);
  if (!auth) {
    LOG_ERR(TAG, "OOM: BookFusion sign-in");
    return;
  }
  startActivityForResult(std::move(auth), [this](const ActivityResult&) {
    refresh();
    requestUpdate();
  });
}

void BookFusionSettingsActivity::startPluginImport() {
  // Read the token only now, so it is not kept in memory while this screen is idle.
  const std::string path = pluginTokenPath();
  std::string token;
  if (path.empty() || !BookFusionStore::readPluginTokenFile(path.c_str(), token)) {
    LOG_ERR(TAG, "The BookFusion plugin token is no longer readable");
    refresh();
    requestUpdate();
    return;
  }
  auto auth = makeUniqueNoThrow<BookFusionAuthActivity>(renderer, mappedInput, std::move(token));
  wipeString(token);  // moved-from: normally empty already
  if (!auth) {
    LOG_ERR(TAG, "OOM: BookFusion plugin sign-in");
    return;
  }
  startActivityForResult(std::move(auth), [this](const ActivityResult&) {
    refresh();
    requestUpdate();
  });
}

void BookFusionSettingsActivity::confirmSignOut() {
  // The popup joins heading and body into one block: the question carries it all.
  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, std::string{},
                                                              tr(STR_BOOKFUSION_SIGN_OUT_CONFIRM));
  if (!confirmation) {
    LOG_ERR(TAG, "OOM: sign-out confirmation");
    return;
  }
  confirmation->setOptionLabels(StrId::STR_CANCEL, StrId::STR_BOOKFUSION_SIGN_OUT);
  startActivityForResult(std::move(confirmation), [this](const ActivityResult& result) {
    if (!result.isCancelled) {
      // A delivery started on Home may still be running: stop it first, so
      // its results cannot land in the signed-out (or the next) account.
      bookfusion::cancelNetworkAndWait(false);
      // A failed wipe leaves sync state, notes or the recovery file on the card: say so on this screen
      // (the Last sync row), not only in the log.
      const int64_t now = trustedtime::trustedNow();
      if (!BOOKFUSION_STORE.signOut(tr(STR_BOOKFUSION_SIGN_OUT_INCOMPLETE), static_cast<uint32_t>(now > 0 ? now : 0)))
        LOG_ERR(TAG, "Sign-out did not finish cleanly");
    }
    refresh();
    requestUpdate();
  });
}

void BookFusionSettingsActivity::listScreen(UiApp::ScreenType& screen, void* user) {
  static_cast<BookFusionSettingsActivity*>(user)->buildListScreen(screen);
}

void BookFusionSettingsActivity::provideRow(void* user, const uint16_t row, fui::ListItem& item) {
  static_cast<BookFusionSettingsActivity*>(user)->fillRow(row, item);
}

void BookFusionSettingsActivity::fillRow(const uint16_t row, fui::ListItem& item) {
  if (row >= rowCount) return;
  item.actionValue = static_cast<int16_t>(row);
  switch (rows[row]) {
    case ROW_ACCOUNT:
      item.label = tr(STR_BOOKFUSION_ACCOUNT);
      item.value = accountText.c_str();
      break;
    case ROW_SIGN_IN:
      item.label = BOOKFUSION_STORE.getNeedsRelink() ? tr(STR_BOOKFUSION_SIGN_IN_AGAIN) : tr(STR_PLUGIN_SIGN_IN);
      break;
    case ROW_USE_PLUGIN:
      item.label = tr(STR_BOOKFUSION_USE_PLUGIN_SIGN_IN);
      break;
    case ROW_SIGN_OUT:
      item.label = tr(STR_BOOKFUSION_SIGN_OUT);
      break;
    case ROW_OPEN_SYNC:
      item.sectionHeading = tr(STR_SYNC_OPTIONS);
      item.label = tr(STR_BOOKFUSION_OPEN_SYNC);
      item.value = openSyncLabel();
      break;
    case ROW_CLOSE_SYNC:
      item.label = tr(STR_BOOKFUSION_CLOSE_SYNC);
      item.value = closeSyncLabel();
      break;
    case ROW_HIGHLIGHTS:
      item.label = tr(STR_BOOKFUSION_HIGHLIGHTS);
      item.value = BOOKFUSION_STORE.getSyncHighlights() ? tr(STR_ON) : tr(STR_OFF);
      break;
    case ROW_LAST_SYNC:
      item.label = tr(STR_BOOKFUSION_LAST_SYNC);
      if (!lastSyncWhenText.empty()) item.value = lastSyncWhenText.c_str();
      if (!lastSyncStatusText.empty()) item.subtitle = lastSyncStatusText.c_str();
      break;
    default:
      break;
  }
}

void BookFusionSettingsActivity::buildListScreen(UiApp::ScreenType& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // Content below the GUI.drawHeader band, above the button hints.
  setUiContentMargin(screen, renderer,
                     fui::Insets{static_cast<int16_t>(TouchHeaderBackButton::contentTop(renderer, mappedInput)), 0,
                                 static_cast<int16_t>(UITheme::getButtonHintsReserve(renderer)), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  fui::ListProps props;
  props.rowProvider = &BookFusionSettingsActivity::provideRow;
  props.rowProviderCtx = this;
  props.count = rowCount;
  props.selectedIndex = static_cast<int16_t>(selectedIndex);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  props.valueInset = 8;               // air between the value and the row edge
  // Like Settings: the sync option labels ("When opening a book or waking")
  // wrap beside their value instead of ending in an ellipsis.
  props.labelText = screen.theme().bodyText;
  props.labelText.maxLines = 2;
  // Only the "Last sync" row has a subtitle (its status text). Two lines hold
  // every status the firmware writes; a longer text ends in an ellipsis.
  props.subtitleText = screen.theme().smallText;
  props.subtitleText.bold = false;
  props.subtitleText.maxLines = 2;
  configureUiList(props, screen.theme(), screen.body());
  props.headerText = screen.theme().bodyText;
  props.headerText.bold = true;
  configureUiListSectionHeaders(props, screen.theme());
  listNav.selected = static_cast<int>(selectedIndex);
  listNav.top = topIndex;
  // Section headings make rows variable height; ListNav pages by what was drawn.
  listNav.syncToProps(screen.body(), props.rowHeight, props.rowGap, rowCount, props);
  topIndex = listNav.top;
  screen.list(props);
}

void BookFusionSettingsActivity::render(RenderLock&&) {
  const Rect header = TouchHeaderBackButton::headerRect(renderer, mappedInput);
  uiReady = false;
  // A section heading can push the selection off the measured page; rebuild until stable.
  for (int pass = 0; pass < 4; ++pass) {
    renderer.clearScreen();
    if (mappedInput.hasTouchHardware()) {
      TouchHeaderBackButton::draw(renderer, uiTarget, header, tr(STR_BOOKFUSION), false);
    } else {
      GUI.drawHeader(renderer, header, tr(STR_BOOKFUSION));
    }
    renderUiApp(app, uiTarget);
    topIndex = listNav.top;
    if (!listNav.consumeRebuildNeeded()) break;
  }
  uiReady = true;

  const auto labels =
      mappedInput.mapLabels(mappedInput.withBackArrow(tr(STR_BACK)), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  if (optionPopup.processRender(renderer, mappedInput)) return;
  renderer.displayBuffer();
}

#endif  // CROSSINK_BOOKFUSION
