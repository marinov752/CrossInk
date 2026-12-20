#include <HalStorage.h>
#include <Logging.h>
#include <ObfuscationUtils.h>
#include <gtest/gtest.h>

#include <climits>
#include <cstring>
#include <string>

#include "BookFusionAuthApi.h"
#include "BookFusionStore.h"
#include "BookFusionTimeText.h"

using bookfusion::DeviceAuthStart;
using bookfusion::DeviceCodeTimer;
using bookfusion::PollOutcome;
using bookfusion::Profile;
using bookfusion::ProfileOutcome;

// Friend of BookFusionStore: resets the singleton between tests.
struct BookFusionStoreTestAccess {
  static void reset() {
    auto& store = BookFusionStore::getInstance();
    store.resetToDefaults();
    store.loadAttempted_ = false;
  }
};

namespace {
constexpr const char* STORE_PATH = "/.crosspoint/bookfusion.json";
// Fake secrets: the real token is never used in tests.
constexpr const char* TOKEN = "bf_TestToken.0123456789-abcdefghijklmnopqrstuvwxyz_ABCDEFGHIJKLMNOP";
constexpr const char* OTHER_TOKEN = "bf_OtherToken_zyxwvu9876543210";
constexpr const char* DEVICE_CODE = "dc_SecretDeviceCode_6f1d2c3b4a5e";

// Shapes recorded from the live API on 2026-12-17 (values replaced).
constexpr const char* DEVICE_START_JSON =
    R"({"device_code":"dc_SecretDeviceCode_6f1d2c3b4a5e","user_code":"ABCD-EFGH",)"
    R"("verification_uri":"https://www.bookfusion.com/device",)"
    R"("verification_uri_complete":"https://www.bookfusion.com/device?user_code=ABCD-EFGH",)"
    R"("expires_in":600,"interval":5})";
constexpr const char* PENDING_JSON = R"({"error":"authorization_pending"})";
constexpr const char* TOKEN_JSON =
    R"({"access_token":"bf_TestToken.0123456789-abcdefghijklmnopqrstuvwxyz_ABCDEFGHIJKLMNOP","token_type":"Bearer"})";
constexpr const char* PROFILE_JSON =
    R"({"id":100042,"email":"reader@example.invalid","username":"reader42","analytics_id":"x",)"
    R"("full_name":"Private Person","date_of_birth":null,"bio":null,"avatar_url":"https://example.invalid/a.png",)"
    R"("loyal_customer":true,"send_to_kindle_sender_email":"kindle@example.invalid","kindle_name":null,)"
    R"("connections":[{"provider":"x"}]})";

BookFusionStore& store() { return BookFusionStore::getInstance(); }

class BookFusionAccountTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Storage.reset();
    BookFusionStoreTestAccess::reset();
    testLogBuffer().clear();
  }
  void TearDown() override {
    // No test may leave a secret in the log.
    EXPECT_EQ(testLogBuffer().find(TOKEN), std::string::npos) << testLogBuffer();
    EXPECT_EQ(testLogBuffer().find(OTHER_TOKEN), std::string::npos) << testLogBuffer();
    EXPECT_EQ(testLogBuffer().find(DEVICE_CODE), std::string::npos) << testLogBuffer();
  }
  // Drops the in-memory singleton state so the next access reloads from "SD".
  static void reload() {
    BookFusionStoreTestAccess::reset();
    store().ensureLoaded();
  }
  static void putStoreJson(const std::string& json) {
    Storage.put(STORE_PATH, json);
    BookFusionStoreTestAccess::reset();
  }
};

// ----------------------------------------------------------------------------- store

TEST_F(BookFusionAccountTest, DefaultsWithoutAFile) {
  EXPECT_FALSE(store().isSignedIn());
  EXPECT_FALSE(store().canSync());
  EXPECT_EQ(store().getToken(), "");
  EXPECT_EQ(store().getAccountId(), 0);
  EXPECT_EQ(store().getUsername(), "");
  EXPECT_EQ(store().getClientId(), "koreader");
  EXPECT_EQ(store().getOpenSync(), BookFusionOpenSync::Automatic);
  EXPECT_EQ(store().getCloseSync(), BookFusionCloseSync::Automatic);
  EXPECT_FALSE(store().autoPullEnabled());  // not signed in
  EXPECT_FALSE(store().autoDeliveryEnabled());
  EXPECT_FALSE(store().askBeforeJumping());
  EXPECT_TRUE(store().getSyncHighlights());
  EXPECT_FALSE(store().getNeedsRelink());
  EXPECT_EQ(store().getLastStatus(), "");
  EXPECT_EQ(store().getLastStatusEpoch(), 0u);
  EXPECT_EQ(store().getWifiFailEpoch(), 0u);
  EXPECT_FALSE(Storage.hasFile(STORE_PATH));  // loading does not create the file
}

TEST_F(BookFusionAccountTest, JsonRoundTripKeepsEveryField) {
  ASSERT_TRUE(store().signIn(TOKEN, 100042, "reader42"));
  store().setOpenSync(BookFusionOpenSync::Manual);
  store().setCloseSync(BookFusionCloseSync::Manual);
  store().setSyncHighlights(false);
  store().setNeedsRelink(true);
  store().setLastStatus("Synced", 1797500000u);
  store().setWifiFailEpoch(1797400000u);
  store().setClientId("koreader-test");
  ASSERT_TRUE(store().saveToFile());

  const std::string json = Storage.get(STORE_PATH);
  EXPECT_NE(json.find("\"token_obf\""), std::string::npos);
  EXPECT_EQ(json.find(TOKEN), std::string::npos) << "plaintext token on disk";
  EXPECT_EQ(json.find("\"token\""), std::string::npos);

  reload();
  EXPECT_TRUE(store().isSignedIn());
  EXPECT_FALSE(store().canSync());  // needsRelink
  EXPECT_EQ(store().getToken(), TOKEN);
  EXPECT_EQ(store().getAccountId(), 100042);
  EXPECT_EQ(store().getUsername(), "reader42");
  EXPECT_EQ(store().getClientId(), "koreader-test");
  EXPECT_EQ(store().getOpenSync(), BookFusionOpenSync::Manual);
  EXPECT_EQ(store().getCloseSync(), BookFusionCloseSync::Manual);
  EXPECT_FALSE(store().getSyncHighlights());
  EXPECT_TRUE(store().getNeedsRelink());
  EXPECT_EQ(store().getLastStatus(), "Synced");
  EXPECT_EQ(store().getLastStatusEpoch(), 1797500000u);
  EXPECT_EQ(store().getWifiFailEpoch(), 1797400000u);
}

TEST_F(BookFusionAccountTest, ObfuscationRoundTripIsValidatedAndDeviceBound) {
  const String encoded = obfuscation::obfuscateToBase64(TOKEN);
  EXPECT_EQ(encoded.find(TOKEN), std::string::npos);
  obfuscation::DecodeStatus status = obfuscation::DecodeStatus::INVALID;
  EXPECT_EQ(obfuscation::deobfuscateFromBase64(encoded.c_str(), BookFusionStore::MAX_TOKEN_LEN, &status), TOKEN);
  EXPECT_EQ(status, obfuscation::DecodeStatus::VALIDATED);

  // A token_obf whose checksum does not match this device's key is dropped.
  std::string tampered = encoded;
  tampered[tampered.size() / 2] = tampered[tampered.size() / 2] == 'A' ? 'B' : 'A';
  putStoreJson(R"({"cfgVersion":1,"token_obf":")" + tampered + R"(","accountId":100042,"username":"reader42"})");
  EXPECT_FALSE(store().isSignedIn());
  EXPECT_EQ(store().getAccountId(), 0);  // no session without a token
  EXPECT_EQ(store().getUsername(), "");
}

TEST_F(BookFusionAccountTest, LegacyUncheckedTokenEncodingIsRejected) {
  // Plain base64 without the CPV1 checksum header decodes as LEGACY: refused.
  const std::string plain = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=";
  putStoreJson(R"({"cfgVersion":1,"token_obf":")" + plain + R"("})");
  EXPECT_FALSE(store().isSignedIn());
}

TEST_F(BookFusionAccountTest, MalformedFieldsFallBackToDefaults) {
  putStoreJson(R"({"cfgVersion":2,"clientId":"","accountId":-5,"openSync":9,"closeSync":"yes","syncHighlights":null,)"
               R"("lastStatusEpoch":"soon"})");
  EXPECT_EQ(store().getClientId(), "koreader");
  EXPECT_EQ(store().getAccountId(), 0);
  EXPECT_EQ(store().getOpenSync(), BookFusionOpenSync::Automatic);
  EXPECT_EQ(store().getCloseSync(), BookFusionCloseSync::Automatic);
  EXPECT_TRUE(store().getSyncHighlights());
  EXPECT_EQ(store().getLastStatusEpoch(), 0u);

  putStoreJson(R"({"cfgVersion":2,"openSync":-1,"closeSync":2})");
  EXPECT_EQ(store().getOpenSync(), BookFusionOpenSync::Automatic);
  EXPECT_EQ(store().getCloseSync(), BookFusionCloseSync::Automatic);
}

TEST_F(BookFusionAccountTest, UnparsableFileLeavesDefaults) {
  putStoreJson("{not json");
  EXPECT_FALSE(store().isSignedIn());
  EXPECT_EQ(store().getOpenSync(), BookFusionOpenSync::Automatic);
  EXPECT_EQ(store().getCloseSync(), BookFusionCloseSync::Automatic);
}

TEST_F(BookFusionAccountTest, SignInRefusesImplausibleTokens) {
  EXPECT_FALSE(store().signIn("", 1, "x"));
  EXPECT_FALSE(store().signIn("has space", 1, "x"));
  EXPECT_FALSE(store().signIn("line\r\nInjected: 1", 1, "x"));
  EXPECT_FALSE(store().signIn(std::string(BookFusionStore::MAX_TOKEN_LEN + 1, 'a'), 1, "x"));
  EXPECT_FALSE(store().isSignedIn());
  EXPECT_FALSE(Storage.hasFile(STORE_PATH));
  EXPECT_TRUE(store().signIn(std::string(BookFusionStore::MAX_TOKEN_LEN, 'a'), 1, "x"));
}

TEST_F(BookFusionAccountTest, SignOutWipesSessionAndBookStatesButKeepsOptions) {
  ASSERT_TRUE(store().signIn(TOKEN, 100042, "reader42"));
  store().setOpenSync(BookFusionOpenSync::AskFirst);
  store().setCloseSync(BookFusionCloseSync::Manual);
  store().setLastStatus("Synced", 5);
  ASSERT_TRUE(store().saveToFile());
  Storage.put("/.crosspoint/bookfusion/book_10000001.json", "{}");
  Storage.put("/.crosspoint/bookfusion/sync.log", "x");
  Storage.put("/.crosspoint/bookfusion/nested/deeper/file.bin", "x");
  Storage.put("/.crosspoint/bookfusion.json.unrelated", "keep");
  Storage.put("/.crosspoint/bookfusionx/keep.json", "keep");

  ASSERT_TRUE(store().signOut());
  EXPECT_FALSE(store().isSignedIn());
  EXPECT_EQ(store().getAccountId(), 0);
  EXPECT_EQ(store().getUsername(), "");
  EXPECT_EQ(store().getLastStatus(), "");
  EXPECT_FALSE(Storage.exists(BookFusionStore::STATE_DIR));
  EXPECT_FALSE(Storage.hasFile("/.crosspoint/bookfusion/nested/deeper/file.bin"));
  EXPECT_TRUE(Storage.hasFile("/.crosspoint/bookfusion.json.unrelated"));
  EXPECT_TRUE(Storage.hasFile("/.crosspoint/bookfusionx/keep.json"));

  reload();
  EXPECT_FALSE(store().isSignedIn());
  EXPECT_EQ(store().getOpenSync(), BookFusionOpenSync::AskFirst);
  EXPECT_EQ(store().getCloseSync(), BookFusionCloseSync::Manual);
  EXPECT_EQ(Storage.get(STORE_PATH).find("token_obf"), std::string::npos);
}

TEST_F(BookFusionAccountTest, WipeWithoutStateDirSucceedsAndFailureIsReported) {
  EXPECT_TRUE(BookFusionStore::wipeBookStates());
  Storage.put("/.crosspoint/bookfusion/book_1.json", "{}");
  Storage.failRemoveDir = true;
  EXPECT_FALSE(BookFusionStore::wipeBookStates());
  ASSERT_TRUE(store().signIn(TOKEN, 1, "a"));
  EXPECT_FALSE(store().signOut());  // memory is cleared even when the wipe fails
  EXPECT_FALSE(store().isSignedIn());
}

// Sign-out leaves no note text behind: the highlight maps (notes, unsent changes) and the recovery file go
// with the per-book states. Look-alike folders stay.
TEST_F(BookFusionAccountTest, SignOutWipesHighlightMapsAndRecoveryFile) {
  ASSERT_TRUE(store().signIn(TOKEN, 100042, "reader42"));
  Storage.put("/.crosspoint/bookfusion-hl/b10000001.map", "map");
  Storage.put("/.crosspoint/bookfusion-hl/pending.bin", "pending");
  Storage.put("/.crosspoint/bookfusion-hl/lists/b10000001.json", "[]");
  Storage.put("/.crosspoint/bookfusion-recovery/removed-clippings.jsonl", "{\"note\":\"synthetic note\"}\n");
  Storage.put("/.crosspoint/bookfusion-recovery/removed-clippings.1.jsonl", "{}\n");
  Storage.put("/.crosspoint/bookfusion-hlx/keep.map", "keep");
  Storage.put("/.crosspoint/clippings/keep.bin", "keep");

  ASSERT_TRUE(store().signOut("Sign-out incomplete", 7));
  EXPECT_FALSE(Storage.exists(BookFusionStore::HIGHLIGHT_DIR));
  EXPECT_FALSE(Storage.exists(BookFusionStore::RECOVERY_DIR));
  EXPECT_FALSE(Storage.hasFile("/.crosspoint/bookfusion-hl/lists/b10000001.json"));
  EXPECT_FALSE(Storage.hasFile("/.crosspoint/bookfusion-recovery/removed-clippings.jsonl"));
  EXPECT_TRUE(Storage.hasFile("/.crosspoint/bookfusion-hlx/keep.map"));
  EXPECT_TRUE(Storage.hasFile("/.crosspoint/clippings/keep.bin"));  // the user's clippings are not BookFusion's
  // A clean sign-out reports nothing.
  EXPECT_EQ(store().getLastStatus(), "");
  EXPECT_EQ(store().getLastStatusEpoch(), 0u);
}

TEST_F(BookFusionAccountTest, WipeHighlightDataWithoutFoldersSucceeds) {
  EXPECT_TRUE(BookFusionStore::wipeHighlightData());
  Storage.put("/.crosspoint/bookfusion-recovery/removed-clippings.jsonl", "{}\n");
  EXPECT_TRUE(BookFusionStore::wipeHighlightData());  // only one of the two exists
  EXPECT_FALSE(Storage.exists(BookFusionStore::RECOVERY_DIR));
}

// A wipe that fails is shown to the user (Settings > BookFusion > Last sync), the token is gone anyway, and
// the folders that can be deleted are deleted.
TEST_F(BookFusionAccountTest, FailedSignOutWipeIsReportedInTheStatus) {
  ASSERT_TRUE(store().signIn(TOKEN, 100042, "reader42"));
  store().setLastStatus("Synced", 5);
  Storage.put("/.crosspoint/bookfusion/book_10000001.json", "{}");
  Storage.put("/.crosspoint/bookfusion-hl/b10000001.map", "map");
  Storage.put("/.crosspoint/bookfusion-recovery/removed-clippings.jsonl", "{}\n");
  Storage.failRemoveDirOf = BookFusionStore::HIGHLIGHT_DIR;

  EXPECT_FALSE(store().signOut("Sign-out incomplete", 7));
  EXPECT_FALSE(store().isSignedIn());
  EXPECT_EQ(store().getLastStatus(), "Sign-out incomplete");
  EXPECT_EQ(store().getLastStatusEpoch(), 7u);
  EXPECT_TRUE(Storage.hasFile("/.crosspoint/bookfusion-hl/b10000001.map"));  // the one that failed
  EXPECT_FALSE(Storage.exists(BookFusionStore::STATE_DIR));                   // the others still went
  EXPECT_FALSE(Storage.exists(BookFusionStore::RECOVERY_DIR));

  reload();
  EXPECT_FALSE(store().isSignedIn());
  EXPECT_EQ(Storage.get(STORE_PATH).find("token_obf"), std::string::npos);
  EXPECT_EQ(store().getLastStatus(), "Sign-out incomplete");  // survives a restart

  // Without a status text the caller only gets the result.
  Storage.failRemoveDirOf.clear();
  ASSERT_TRUE(store().signIn(TOKEN, 100042, "reader42"));
  Storage.failRemoveDir = true;
  Storage.put("/.crosspoint/bookfusion/book_10000001.json", "{}");
  EXPECT_FALSE(store().signOut());
  EXPECT_EQ(store().getLastStatus(), "");
}

TEST_F(BookFusionAccountTest, SigningIntoAnotherAccountWipesBookStates) {
  ASSERT_TRUE(store().signIn(TOKEN, 100042, "reader42"));
  Storage.put("/.crosspoint/bookfusion/book_1.json", "{}");

  // Same account (e.g. "Sign in again" after a 401) keeps the states.
  store().setNeedsRelink(true);
  ASSERT_TRUE(store().signIn(OTHER_TOKEN, 100042, "reader42"));
  EXPECT_FALSE(store().getNeedsRelink());
  EXPECT_TRUE(Storage.hasFile("/.crosspoint/bookfusion/book_1.json"));
  EXPECT_EQ(store().getToken(), OTHER_TOKEN);

  // A different account drops them.
  ASSERT_TRUE(store().signIn(TOKEN, 777, "someone"));
  EXPECT_FALSE(Storage.hasFile("/.crosspoint/bookfusion/book_1.json"));
  EXPECT_EQ(store().getAccountId(), 777);
  EXPECT_EQ(store().getUsername(), "someone");
}

TEST_F(BookFusionAccountTest, NeedsRelinkRequiresASession) {
  store().setNeedsRelink(true);
  EXPECT_FALSE(store().getNeedsRelink());
  ASSERT_TRUE(store().signIn(TOKEN, 1, "a"));
  EXPECT_TRUE(store().canSync());
  store().setNeedsRelink(true);
  EXPECT_TRUE(store().getNeedsRelink());
  EXPECT_FALSE(store().canSync());
  EXPECT_TRUE(store().isSignedIn());
}

TEST_F(BookFusionAccountTest, TextFieldsAreBoundedOnUtf8Boundaries) {
  std::string longStatus;
  while (longStatus.size() < 200) longStatus += "\xD0\x9F";  // Cyrillic "П", 2 bytes
  longStatus = "x" + longStatus;                             // odd offset: the cut must step back
  store().setLastStatus(longStatus.c_str(), 1);
  EXPECT_LE(store().getLastStatus().size(), BookFusionStore::MAX_STATUS_LEN);
  EXPECT_EQ(store().getLastStatus().size() % 2, 1u);
  EXPECT_NE(static_cast<unsigned char>(store().getLastStatus().back()), 0xD0);

  std::string longName(100, 'n');
  ASSERT_TRUE(store().signIn(TOKEN, 1, longName.c_str()));
  EXPECT_EQ(store().getUsername().size(), BookFusionStore::MAX_USERNAME_LEN);
  ASSERT_TRUE(store().signIn(TOKEN, 1, nullptr));
  EXPECT_EQ(store().getUsername(), "");
}

TEST_F(BookFusionAccountTest, OnDiskShapeUsesDocumentedKeys) {
  ASSERT_TRUE(store().signIn(TOKEN, 100042, "reader42"));
  JsonDocument doc;
  ASSERT_EQ(deserializeJson(doc, Storage.get(STORE_PATH)), DeserializationError::Ok);
  for (const char* key : {"cfgVersion", "token_obf", "clientId", "accountId", "username", "openSync", "closeSync",
                          "syncHighlights", "needsRelink", "lastStatus", "lastStatusEpoch", "wifiFailEpoch"}) {
    EXPECT_FALSE(doc[key].isNull()) << key;
  }
  EXPECT_TRUE(doc["autoSync"].isNull());
  EXPECT_TRUE(doc["onNewer"].isNull());
  EXPECT_EQ(doc["cfgVersion"].as<int>(), 2);
  EXPECT_EQ(doc["accountId"].as<long long>(), 100042);
  EXPECT_EQ(doc["openSync"].as<int>(), 0);
  EXPECT_EQ(doc["closeSync"].as<int>(), 0);
}

// DESIGN 5.6: openSync/closeSync replace autoSync/onNewer; no migration.
TEST_F(BookFusionAccountTest, SupersededAutoSyncKeysAreDroppedNotMigrated) {
  putStoreJson(R"({"cfgVersion":1,"autoSync":false,"onNewer":1,"clientId":"koreader"})");
  EXPECT_EQ(store().getOpenSync(), BookFusionOpenSync::Automatic);
  EXPECT_EQ(store().getCloseSync(), BookFusionCloseSync::Automatic);
  // The version 1 file was rewritten without the old keys.
  JsonDocument doc;
  ASSERT_EQ(deserializeJson(doc, Storage.get(STORE_PATH)), DeserializationError::Ok);
  EXPECT_EQ(doc["cfgVersion"].as<int>(), 2);
  EXPECT_TRUE(doc["autoSync"].isNull());
  EXPECT_TRUE(doc["onNewer"].isNull());
  EXPECT_EQ(doc["openSync"].as<int>(), 0);
}

TEST_F(BookFusionAccountTest, EveryOpenAndCloseValueRoundTrips) {
  for (const auto open : {BookFusionOpenSync::Automatic, BookFusionOpenSync::AskFirst, BookFusionOpenSync::Manual}) {
    for (const auto close : {BookFusionCloseSync::Automatic, BookFusionCloseSync::Manual}) {
      store().setOpenSync(open);
      store().setCloseSync(close);
      ASSERT_TRUE(store().saveToFile());
      reload();
      EXPECT_EQ(store().getOpenSync(), open);
      EXPECT_EQ(store().getCloseSync(), close);
    }
  }
  // Values the UI cannot produce fall back to Automatic.
  store().setOpenSync(static_cast<BookFusionOpenSync>(7));
  store().setCloseSync(static_cast<BookFusionCloseSync>(7));
  EXPECT_EQ(store().getOpenSync(), BookFusionOpenSync::Automatic);
  EXPECT_EQ(store().getCloseSync(), BookFusionCloseSync::Automatic);
}

// Wake/open and sleep/close are controlled separately (DESIGN 5.6).
TEST_F(BookFusionAccountTest, SyncGatesFollowTheOpenAndCloseOptions) {
  ASSERT_TRUE(store().signIn(TOKEN, 1, "a"));
  EXPECT_TRUE(store().autoPullEnabled());
  EXPECT_TRUE(store().autoDeliveryEnabled());
  EXPECT_FALSE(store().askBeforeJumping());

  store().setOpenSync(BookFusionOpenSync::AskFirst);
  EXPECT_TRUE(store().autoPullEnabled());
  EXPECT_TRUE(store().askBeforeJumping());
  EXPECT_TRUE(store().autoDeliveryEnabled());

  store().setOpenSync(BookFusionOpenSync::Manual);
  EXPECT_FALSE(store().autoPullEnabled());
  EXPECT_FALSE(store().askBeforeJumping());
  EXPECT_TRUE(store().autoDeliveryEnabled());  // closing still delivers

  store().setOpenSync(BookFusionOpenSync::Automatic);
  store().setCloseSync(BookFusionCloseSync::Manual);
  EXPECT_TRUE(store().autoPullEnabled());  // opening still pulls
  EXPECT_FALSE(store().autoDeliveryEnabled());

  // A 401 stops every automatic job whatever the options say.
  store().setCloseSync(BookFusionCloseSync::Automatic);
  store().setNeedsRelink(true);
  EXPECT_FALSE(store().autoPullEnabled());
  EXPECT_FALSE(store().autoDeliveryEnabled());
  ASSERT_TRUE(store().signOut());
  EXPECT_FALSE(store().autoPullEnabled());
  EXPECT_FALSE(store().autoDeliveryEnabled());
}

// ----------------------------------------------------------------------------- device-code API

TEST_F(BookFusionAccountTest, DeviceStartBodyMatchesTheRecordedRequest) {
  std::string body;
  ASSERT_TRUE(bookfusion::buildDeviceStartBody("koreader", body));
  EXPECT_EQ(body, R"({"client_id":"koreader"})");
  EXPECT_FALSE(bookfusion::buildDeviceStartBody("", body));
  EXPECT_FALSE(bookfusion::buildDeviceStartBody("bad id", body));
  EXPECT_FALSE(bookfusion::buildDeviceStartBody(nullptr, body));
}

TEST_F(BookFusionAccountTest, ParsesTheRecordedDeviceStartResponse) {
  DeviceAuthStart start;
  ASSERT_TRUE(bookfusion::parseDeviceStart(200, DEVICE_START_JSON, strlen(DEVICE_START_JSON), start));
  EXPECT_EQ(start.deviceCode, DEVICE_CODE);
  EXPECT_EQ(start.userCode, "ABCD-EFGH");
  EXPECT_EQ(start.verificationUri, "https://www.bookfusion.com/device");
  EXPECT_EQ(start.verificationUriComplete, "https://www.bookfusion.com/device?user_code=ABCD-EFGH");
  EXPECT_EQ(start.qrPayload(), start.verificationUriComplete);
  EXPECT_EQ(start.expiresInSec, 600u);
  EXPECT_EQ(start.intervalSec, 5u);
}

TEST_F(BookFusionAccountTest, DeviceStartFallbacksAndClamps) {
  DeviceAuthStart start;
  const std::string minimal =
      R"({"device_code":"dc","user_code":"AB-CD","verification_uri":"https://bookfusion.com/device"})";
  ASSERT_TRUE(bookfusion::parseDeviceStart(200, minimal.c_str(), minimal.size(), start));
  EXPECT_EQ(start.qrPayload(), "https://bookfusion.com/device");
  EXPECT_EQ(start.intervalSec, 5u);
  EXPECT_EQ(start.expiresInSec, 600u);

  const std::string odd =
      R"({"device_code":"dc","user_code":"AB-CD","verification_uri":"https://www.bookfusion.com/device",)"
      R"("verification_uri_complete":"https://evil.example/device?user_code=AB-CD","interval":0,"expires_in":99999})";
  ASSERT_TRUE(bookfusion::parseDeviceStart(200, odd.c_str(), odd.size(), start));
  EXPECT_EQ(start.verificationUriComplete, "");  // untrusted QR target dropped
  EXPECT_EQ(start.qrPayload(), "https://www.bookfusion.com/device");
  EXPECT_EQ(start.intervalSec, 2u);
  EXPECT_EQ(start.expiresInSec, 1800u);

  const std::string quoted =
      R"({"device_code":"dc","user_code":"AB-CD","verification_uri":"https://www.bookfusion.com/d","interval":"9"})";
  ASSERT_TRUE(bookfusion::parseDeviceStart(200, quoted.c_str(), quoted.size(), start));
  EXPECT_EQ(start.intervalSec, 5u);
}

// RFC 8628 3.5: the device must not poll faster than the server's interval (review ACC-4).
TEST_F(BookFusionAccountTest, LongServerPollIntervalsAreNotShortened) {
  DeviceAuthStart start;
  for (const uint32_t interval : {61u, 90u, 300u, 1800u}) {
    const std::string json =
        R"({"device_code":"dc","user_code":"AB-CD","verification_uri":"https://www.bookfusion.com/device",)"
        R"("expires_in":1800,"interval":)" +
        std::to_string(interval) + "}";
    ASSERT_TRUE(bookfusion::parseDeviceStart(200, json.c_str(), json.size(), start)) << json;
    EXPECT_EQ(start.intervalSec, interval);

    DeviceCodeTimer timer;
    timer.start(1000, start.intervalSec, start.expiresInSec);
    EXPECT_EQ(timer.intervalMs(), interval * 1000u);
    EXPECT_FALSE(timer.due(1000 + interval * 1000u - 1)) << interval;
  }

  // Longer than any code lives: no poll is ever sent, and the expiry is still
  // reported on time instead of when the interval would run out.
  const std::string huge =
      R"({"device_code":"dc","user_code":"AB-CD","verification_uri":"https://www.bookfusion.com/device",)"
      R"("expires_in":600,"interval":100000})";
  ASSERT_TRUE(bookfusion::parseDeviceStart(200, huge.c_str(), huge.size(), start));
  DeviceCodeTimer timer;
  timer.start(0, start.intervalSec, start.expiresInSec);
  EXPECT_FALSE(timer.due(599999));
  EXPECT_TRUE(timer.due(600000));
  EXPECT_TRUE(timer.expired(600000));
}

TEST_F(BookFusionAccountTest, DeviceStartRejectsBadResponses) {
  DeviceAuthStart start;
  EXPECT_FALSE(bookfusion::parseDeviceStart(500, DEVICE_START_JSON, strlen(DEVICE_START_JSON), start));
  EXPECT_FALSE(bookfusion::parseDeviceStart(-1, nullptr, 0, start));
  EXPECT_FALSE(bookfusion::parseDeviceStart(200, "[]", 2, start));
  EXPECT_FALSE(bookfusion::parseDeviceStart(200, "<html>", 6, start));
  for (const char* json : {
           R"({"user_code":"AB-CD","verification_uri":"https://www.bookfusion.com/device"})",
           R"({"device_code":"dc","verification_uri":"https://www.bookfusion.com/device"})",
           R"({"device_code":"dc","user_code":"AB-CD"})",
           R"({"device_code":"dc","user_code":"AB-CD","verification_uri":"http://www.bookfusion.com/device"})",
           R"({"device_code":"dc","user_code":"AB-CD","verification_uri":"https://www.bookfusion.com.evil/x"})",
           R"({"device_code":"dc","user_code":"AB CD","verification_uri":"https://www.bookfusion.com/device"})",
           R"({"device_code":42,"user_code":"AB-CD","verification_uri":"https://www.bookfusion.com/device"})",
       }) {
    EXPECT_FALSE(bookfusion::parseDeviceStart(200, json, strlen(json), start)) << json;
    EXPECT_TRUE(start.deviceCode.empty());
  }
}

TEST_F(BookFusionAccountTest, TokenPollBodyMatchesTheRecordedRequest) {
  std::string body;
  ASSERT_TRUE(bookfusion::buildTokenPollBody("koreader", DEVICE_CODE, body));
  EXPECT_EQ(body, std::string(R"({"grant_type":"urn:ietf:params:oauth:grant-type:device_code",)") +
                      R"("client_id":"koreader","device_code":")" + DEVICE_CODE + R"("})");
  ASSERT_TRUE(bookfusion::buildTokenPollBody("koreader", "a\"b\\c\n", body));
  EXPECT_NE(body.find(R"("device_code":"a\"b\\c\u000a")"), std::string::npos) << body;
  JsonDocument doc;
  ASSERT_EQ(deserializeJson(doc, body), DeserializationError::Ok);
  EXPECT_STREQ(doc["device_code"].as<const char*>(), "a\"b\\c\n");
  EXPECT_FALSE(bookfusion::buildTokenPollBody("koreader", "", body));
  EXPECT_FALSE(bookfusion::buildTokenPollBody("koreader", std::string(bookfusion::MAX_DEVICE_CODE_LEN + 1, 'd'), body));
}

TEST_F(BookFusionAccountTest, ClassifiesTokenPollResponses) {
  std::string token;
  const auto poll = [&](int status, const std::string& body) {
    return bookfusion::parseTokenPoll(status, body.c_str(), body.size(), token);
  };
  EXPECT_EQ(poll(400, PENDING_JSON), PollOutcome::Pending);
  EXPECT_EQ(poll(400, R"({"error":"slow_down"})"), PollOutcome::SlowDown);
  EXPECT_EQ(poll(400, R"({"error":"expired_token"})"), PollOutcome::Expired);
  EXPECT_EQ(poll(400, R"({"error":"access_denied","error_description":"no"})"), PollOutcome::Denied);
  EXPECT_EQ(poll(400, R"({"error":"invalid_grant"})"), PollOutcome::Failed);
  EXPECT_EQ(poll(401, R"({"error":"invalid_client"})"), PollOutcome::Failed);
  EXPECT_EQ(poll(429, ""), PollOutcome::SlowDown);
  EXPECT_EQ(poll(503, "<html>busy</html>"), PollOutcome::Transient);
  EXPECT_EQ(poll(-1, ""), PollOutcome::Transient);
  EXPECT_EQ(poll(bookfusion::STATUS_LOW_MEMORY, ""), PollOutcome::LowMemory);
  EXPECT_EQ(poll(404, "<html>"), PollOutcome::Failed);
  EXPECT_TRUE(token.empty());

  EXPECT_EQ(poll(200, TOKEN_JSON), PollOutcome::Token);
  EXPECT_EQ(token, TOKEN);
  EXPECT_EQ(poll(200, R"({"token_type":"Bearer"})"), PollOutcome::Failed);
  EXPECT_TRUE(token.empty());
  EXPECT_EQ(poll(200, R"({"access_token":"has space"})"), PollOutcome::Failed);
  EXPECT_EQ(poll(200, R"({"access_token":""})"), PollOutcome::Failed);
  EXPECT_EQ(poll(200, "not json"), PollOutcome::Failed);
  EXPECT_STREQ(bookfusion::pollOutcomeName(PollOutcome::SlowDown), "slow_down");
  EXPECT_STREQ(bookfusion::pollOutcomeName(PollOutcome::LowMemory), "low_memory");
}

// A poll skipped for low heap must stop the sign-in with a memory error, not
// count as a silent network blip that ends as "code expired" (review ACC-2).
TEST_F(BookFusionAccountTest, LowMemoryIsNotATransientNetworkError) {
  std::string token = "stale";
  EXPECT_EQ(bookfusion::parseTokenPoll(bookfusion::STATUS_LOW_MEMORY, nullptr, 0, token), PollOutcome::LowMemory);
  EXPECT_TRUE(token.empty());
  EXPECT_NE(bookfusion::STATUS_LOW_MEMORY, -1);  // pluginhttp's transport failure
  EXPECT_EQ(bookfusion::parseTokenPoll(-1, nullptr, 0, token), PollOutcome::Transient);
  Profile profile;
  EXPECT_EQ(bookfusion::parseProfile(bookfusion::STATUS_LOW_MEMORY, nullptr, 0, profile), ProfileOutcome::LowMemory);
  EXPECT_EQ(bookfusion::parseProfile(-1, nullptr, 0, profile), ProfileOutcome::Transient);
}

TEST_F(BookFusionAccountTest, DeviceCodeTimerFollowsIntervalSlowDownAndExpiry) {
  DeviceCodeTimer timer;
  timer.start(1000, 5, 600);
  EXPECT_FALSE(timer.due(1000));
  EXPECT_FALSE(timer.due(5999));
  EXPECT_TRUE(timer.due(6000));
  EXPECT_EQ(timer.secondsLeft(1000), 600u);
  timer.scheduleNext(6000);  // poll sent at 6 s
  timer.slowDown();          // ... and answered slow_down
  EXPECT_EQ(timer.intervalMs(), 10000u);
  EXPECT_FALSE(timer.due(15999));
  EXPECT_TRUE(timer.due(16000));
  timer.scheduleNext(16000);
  EXPECT_TRUE(timer.due(26000));
  EXPECT_FALSE(timer.expired(600999));
  EXPECT_TRUE(timer.expired(601000));
  EXPECT_EQ(timer.secondsLeft(601000), 0u);

  for (int i = 0; i < 1000; ++i) timer.slowDown();
  EXPECT_EQ(timer.intervalMs(), 1800000u);  // bounded by the longest code lifetime
}

TEST_F(BookFusionAccountTest, DeviceCodeTimerSurvivesMillisWraparound) {
  DeviceCodeTimer timer;
  const uint32_t start = UINT32_MAX - 2000;
  timer.start(start, 5, 60);
  EXPECT_FALSE(timer.due(start + 4999));
  EXPECT_TRUE(timer.due(start + 5000));  // wrapped past zero
  EXPECT_FALSE(timer.expired(start + 59999));
  EXPECT_TRUE(timer.expired(start + 60000));
  timer.start(5, 0, 0);  // defaults and minimums
  EXPECT_EQ(timer.intervalMs(), 5000u);
  EXPECT_TRUE(timer.expired(5 + 60000));
}

// ----------------------------------------------------------------------------- profile

TEST_F(BookFusionAccountTest, ProfileKeepsOnlyIdAndUsername) {
  Profile profile;
  ASSERT_EQ(bookfusion::parseProfile(200, PROFILE_JSON, strlen(PROFILE_JSON), profile), ProfileOutcome::Ok);
  EXPECT_EQ(profile.id, 100042);
  EXPECT_EQ(profile.username, "reader42");
  EXPECT_EQ(testLogBuffer().find("Private Person"), std::string::npos);
  EXPECT_EQ(testLogBuffer().find("example.invalid"), std::string::npos);
}

TEST_F(BookFusionAccountTest, ProfileOutcomes) {
  Profile profile;
  const auto parse = [&](int status, const std::string& body) {
    return bookfusion::parseProfile(status, body.c_str(), body.size(), profile);
  };
  EXPECT_EQ(parse(401, R"({"error":"unauthorized"})"), ProfileOutcome::Unauthorized);
  EXPECT_EQ(parse(403, ""), ProfileOutcome::Unauthorized);
  EXPECT_EQ(parse(502, "<html>"), ProfileOutcome::Transient);
  EXPECT_EQ(parse(-1, ""), ProfileOutcome::Transient);
  EXPECT_EQ(parse(404, R"({"code":"not_found"})"), ProfileOutcome::Failed);
  EXPECT_EQ(parse(200, R"({"username":"x"})"), ProfileOutcome::Failed);
  EXPECT_EQ(parse(200, R"({"id":0,"username":"x"})"), ProfileOutcome::Failed);
  EXPECT_EQ(parse(200, R"({"id":"12a"})"), ProfileOutcome::Failed);
  EXPECT_EQ(parse(200, "[1]"), ProfileOutcome::Failed);

  ASSERT_EQ(parse(200, R"({"id":"100042","username":null})"), ProfileOutcome::Ok);
  EXPECT_EQ(profile.id, 100042);
  EXPECT_EQ(profile.username, "");
  ASSERT_EQ(parse(200, R"({"id":9007199254740993})"), ProfileOutcome::Ok);
  EXPECT_EQ(profile.id, 9007199254740993LL);

  std::string longName = R"({"id":1,"username":")";
  for (int i = 0; i < 50; ++i) longName += "\xD0\x9F";  // 100 bytes of Cyrillic
  longName += "\"}";
  ASSERT_EQ(parse(200, longName), ProfileOutcome::Ok);
  EXPECT_LE(profile.username.size(), bookfusion::MAX_USERNAME_LEN);
  EXPECT_EQ(profile.username.size() % 2, 0u);  // no split sequence

  ASSERT_EQ(parse(200, R"({"id":1,"username":"a\nb"})"), ProfileOutcome::Ok);
  EXPECT_EQ(profile.username, "a b");
}

TEST_F(BookFusionAccountTest, BearerHeaderValue) {
  EXPECT_EQ(bookfusion::bearerHeaderValue("abc"), "Bearer abc");
  EXPECT_EQ(bookfusion::bearerHeaderValue(""), "");
  EXPECT_EQ(bookfusion::bearerHeaderValue("a\r\nX: y"), "");
}

// isPlausibleToken's contract is visible ASCII 0x21..0x7E (review ACC-5).
TEST_F(BookFusionAccountTest, TokensMustBeVisibleAscii) {
  const auto plausible = [](const std::string& t) { return bookfusion::isPlausibleToken(t.data(), t.size()); };
  EXPECT_TRUE(plausible("!"));  // 0x21
  EXPECT_TRUE(plausible("~"));  // 0x7E
  EXPECT_FALSE(plausible("tok\xC3\xA9n"));
  EXPECT_FALSE(plausible("tok\x80"));
  EXPECT_FALSE(plausible("tok\xFF"));
  EXPECT_FALSE(plausible("tok\x7F"));
  EXPECT_FALSE(plausible(std::string("tok\0en", 6)));
  EXPECT_EQ(bookfusion::bearerHeaderValue("tok\xC3\xA9n"), "");

  std::string token;
  const std::string plugin = R"({"token":"ab)"
                             "\xC3\xA9"
                             R"(cd"})";
  EXPECT_FALSE(bookfusion::parsePluginToken(plugin.c_str(), plugin.size(), token));
  const std::string poll = R"({"access_token":"ab)"
                           "\xC3\xA9"
                           R"(cd"})";
  EXPECT_EQ(bookfusion::parseTokenPoll(200, poll.c_str(), poll.size(), token), PollOutcome::Failed);
  EXPECT_TRUE(token.empty());
  EXPECT_FALSE(
      store().signIn("ab\xC3\xA9"
                     "cd",
                     1, "x"));
  EXPECT_FALSE(store().isSignedIn());
}

// ----------------------------------------------------------------------------- last sync time text

TEST_F(BookFusionAccountTest, LocalTimePartsApplyTheClockOffset) {
  constexpr uint32_t EPOCH = 1797522453u;  // 2026-12-17T15:47:33Z
  std::tm parts = {};
  ASSERT_TRUE(bookfusion::localTimeParts(EPOCH, 48, parts));  // UTC
  EXPECT_EQ(parts.tm_year + 1900, 2026);
  EXPECT_EQ(parts.tm_mon + 1, 12);
  EXPECT_EQ(parts.tm_mday, 17);
  EXPECT_EQ(parts.tm_hour, 15);
  EXPECT_EQ(parts.tm_min, 47);
  ASSERT_TRUE(bookfusion::localTimeParts(EPOCH, 56, parts));  // +02:00
  EXPECT_EQ(parts.tm_hour, 17);
  ASSERT_TRUE(bookfusion::localTimeParts(EPOCH, 50, parts));  // +00:30
  EXPECT_EQ(parts.tm_hour, 16);
  EXPECT_EQ(parts.tm_min, 17);
  ASSERT_TRUE(bookfusion::localTimeParts(EPOCH, 255, parts));  // clamped to +14:00
  EXPECT_EQ(parts.tm_mday, 18);
  EXPECT_EQ(parts.tm_hour, 5);
  ASSERT_TRUE(bookfusion::localTimeParts(EPOCH, 0, parts));  // -12:00
  EXPECT_EQ(parts.tm_mday, 17);
  EXPECT_EQ(parts.tm_hour, 3);

  parts.tm_hour = 99;
  EXPECT_FALSE(bookfusion::localTimeParts(bookfusion::MIN_TRUSTED_EPOCH - 1, 48, parts));
  EXPECT_FALSE(bookfusion::localTimeParts(0, 48, parts));
  EXPECT_EQ(parts.tm_hour, 99);  // untouched
  EXPECT_TRUE(bookfusion::localTimeParts(bookfusion::MIN_TRUSTED_EPOCH, 48, parts));
}

// The AM/PM suffix comes from the caller's translation (review ACC-6).
TEST_F(BookFusionAccountTest, ClockTextUsesTheTranslatedSuffix) {
  EXPECT_EQ(bookfusion::formatClock(15, 47, false, "AM", "PM"), "15:47");
  EXPECT_EQ(bookfusion::formatClock(7, 3, false, "AM", "PM"), "07:03");
  EXPECT_EQ(bookfusion::formatClock(15, 47, true, "AM", "PM"), "3:47 PM");
  EXPECT_EQ(bookfusion::formatClock(0, 5, true, "AM", "PM"), "12:05 AM");
  EXPECT_EQ(bookfusion::formatClock(12, 0, true, "AM", "PM"), "12:00 PM");
  EXPECT_EQ(bookfusion::formatClock(11, 59, true, "AM", "PM"), "11:59 AM");
  // Translations of any length are kept whole.
  EXPECT_EQ(bookfusion::formatClock(13, 30, true, "vorm.", "nachmittags"), "1:30 nachmittags");
  EXPECT_EQ(bookfusion::formatClock(9, 30, true, "\xD0\xB4\xD0\xBF", "\xD0\xBF\xD0\xBF"), "9:30 \xD0\xB4\xD0\xBF");
  EXPECT_EQ(bookfusion::formatClock(13, 30, true, "", nullptr), "1:30");
  EXPECT_EQ(bookfusion::formatClock(99, -4, false, "AM", "PM"), "23:00");  // clamped
}

// ----------------------------------------------------------------------------- plugin token import

TEST_F(BookFusionAccountTest, ParsesThePluginTokenFile) {
  std::string token;
  const std::string json = std::string(R"({"token":")") + TOKEN + "\"}";
  ASSERT_TRUE(bookfusion::parsePluginToken(json.c_str(), json.size(), token));
  EXPECT_EQ(token, TOKEN);

  const std::string padded = R"({"token":"  abc123\n","other":{"x":1}})";
  ASSERT_TRUE(bookfusion::parsePluginToken(padded.c_str(), padded.size(), token));
  EXPECT_EQ(token, "abc123");

  for (const std::string& bad :
       {std::string(R"({"token":""})"), std::string(R"({"token":42})"), std::string(R"({"access_token":"abc"})"),
        std::string(R"({"token":"a b"})"), std::string("[\"abc\"]"), std::string("{broken"), std::string()}) {
    EXPECT_FALSE(bookfusion::parsePluginToken(bad.c_str(), bad.size(), token)) << bad;
    EXPECT_TRUE(token.empty());
  }
}

TEST_F(BookFusionAccountTest, ReadsThePluginTokenFileFromStorage) {
  const char* path = "/.crosspoint/plugins/bookfusion/token.json";
  std::string token = "stale";
  EXPECT_FALSE(BookFusionStore::readPluginTokenFile(path, token));
  EXPECT_TRUE(token.empty());
  EXPECT_FALSE(BookFusionStore::readPluginTokenFile("", token));
  EXPECT_FALSE(BookFusionStore::readPluginTokenFile(nullptr, token));

  Storage.put(path, std::string(R"({"token":")") + TOKEN + "\"}");
  ASSERT_TRUE(BookFusionStore::readPluginTokenFile(path, token));
  EXPECT_EQ(token, TOKEN);
  EXPECT_FALSE(store().isSignedIn());  // reading does not import by itself

  Storage.put(path, std::string(R"({"token":"abc","pad":")") + std::string(5000, 'x') + "\"}");
  EXPECT_FALSE(BookFusionStore::readPluginTokenFile(path, token));
}

}  // namespace
