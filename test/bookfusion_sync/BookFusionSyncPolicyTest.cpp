#include <BookFusionSyncPolicy.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <memory>
#include <string>

using namespace bookfusion;
using namespace bookfusion::policy;
using bookfusion::api::ResultKind;

namespace {

constexpr char kCfiA[] = "epubcfi(/6/36!/4/2/16/1:339)";  // agreed (synced) position
constexpr char kCfiB[] = "epubcfi(/6/36!/4/2/40/1:12)";   // local reading on this device
constexpr char kCfiC[] = "epubcfi(/6/38!/4/2/6/1:40)";    // reading on further here
constexpr char kCfiK[] = "epubcfi(/6/40!/4/2/8/1:0)";     // written by the Kindle/phone
constexpr char kCfiL[] = "epubcfi(/6/36!/4/2/16/1:300)";  // our encoding of the page holding A
constexpr char kBookStart[] = "epubcfi(/6/2!/4/2/1:0)";
constexpr char kT1[] = "2026-12-17T15:47:33Z";
constexpr char kT2[] = "2026-12-17T16:10:00Z";
constexpr char kT3[] = "2026-12-17T17:05:12Z";

std::unique_ptr<BookState> makeState(const char* synced = kCfiA, const char* remoteUpdatedAt = kT1) {
  auto state = std::make_unique<BookState>();
  state->reset(10000001);
  std::strcpy(state->syncedCfi, synced);
  std::strcpy(state->remoteUpdatedAt, remoteUpdatedAt);
  return state;
}

std::unique_ptr<api::ReadingPosition> makeRemote(const char* cfi, const char* updatedAt, double percentage = 42.5) {
  auto remote = std::make_unique<api::ReadingPosition>();
  remote->present = updatedAt != nullptr;
  if (updatedAt) {
    std::strcpy(remote->updatedAt, updatedAt);
    api::parseTimestamp(updatedAt, remote->updatedAtEpoch);
  }
  if (cfi) {
    remote->hasCfi = true;
    std::strcpy(remote->cfi, cfi);
  }
  remote->hasPercentage = true;
  remote->percentage = percentage;
  return remote;
}

api::PositionPayload payload(const char* cfi, uint32_t chapter = 17) {
  api::PositionPayload p;
  p.cfi = cfi;
  p.chapterIndex = chapter;
  p.pagePositionInBook = 0.15;
  p.percentage = 12.5;
  return p;
}

void setPending(BookState& state, const char* cfi) {
  ASSERT_EQ(capturePosition(state, payload(cfi), 1000), CaptureAction::StoredPending);
}

// The real cfi-less record from the live account (live-api-probe.txt:128):
// some BookFusion client writes positions without a CFI, which this firmware
// can never place exactly (DecodeOutcome::Incompatible).
std::unique_ptr<api::ReadingPosition> liveCfiLessRemote(const char* updatedAt = "2026-11-08T12:22:39Z") {
  const std::string body = std::string(R"j({"chapter_index":2,"page_position_in_book":0.25018681297071954,)j") +
                           R"j("percentage":25.767460193707304,"updated_at":")j" + updatedAt + "\"}";
  auto remote = std::make_unique<api::ReadingPosition>();
  EXPECT_EQ(api::parseReadingPosition(200, body.data(), body.size(), *remote), ResultKind::Ok);
  EXPECT_TRUE(remote->present);
  EXPECT_FALSE(remote->hasCfi);
  return remote;
}

RemoteChangeAction decideUndecodable(const BookState& state, const api::ReadingPosition& remote,
                                     Trigger trigger = Trigger::Auto) {
  RemoteChangeInputs in;
  in.trigger = trigger;
  in.decode = DecodeOutcome::Incompatible;
  in.conflict = state.conflict;
  in.remoteHasPercentage = remote.hasPercentage;
  return decideRemoteChange(in);
}

}  // namespace

// ---- rate limit / edition ------------------------------------------------------

TEST(BookFusionPolicy, AutoPullRateLimit) {
  auto state = makeState();
  struct Case {
    int64_t last;
    int64_t now;
    bool notFound;
    bool allowed;
  };
  const Case cases[] = {
      {0, 1000, false, true},      // never pulled
      {1000, 0, false, true},      // clock unknown
      {1000, 1019, false, false},  // 19 s later
      {1000, 1020, false, true},   // 20 s later
      {1000, 5000, false, true},   // long after
      {5000, 1000, false, true},   // clock went backwards
      {0, 1000, true, false},      // id gone: no automatic attempts
      {1000, 5000, true, false},
  };
  for (const Case& c : cases) {
    state->lastPullEpoch = c.last;
    state->notFound = c.notFound;
    EXPECT_EQ(autoPullAllowed(*state, c.now), c.allowed) << c.last << " " << c.now << " " << c.notFound;
  }
  notePullStarted(*state, 4242);
  EXPECT_EQ(state->lastPullEpoch, 4242);
  notePullStarted(*state, -5);
  EXPECT_EQ(state->lastPullEpoch, 0);
  EXPECT_EQ(kAutoPullMinIntervalSeconds, 20);
}

TEST(BookFusionPolicy, ReconcileEdition) {
  auto state = makeState();
  setPending(*state, kCfiB);
  state->conflict = true;
  const EditionFingerprint local{121, 0xABCDEF01};

  // First time: just recorded, nothing reset.
  EXPECT_TRUE(reconcileEdition(*state, local));
  EXPECT_TRUE(state->hasEditionFp);
  EXPECT_STREQ(state->syncedCfi, kCfiA);
  EXPECT_TRUE(state->pending.present);
  // Same edition: no change.
  EXPECT_FALSE(reconcileEdition(*state, local));
  // Another edition: positions encoded against the old one are dropped.
  state->refused = true;
  std::strcpy(state->refusedLocalCfi, kCfiB);
  state->remoteCfiHash = 77;
  EXPECT_TRUE(reconcileEdition(*state, EditionFingerprint{114, 0xABCDEF01}));
  EXPECT_EQ(state->editionFp.itemrefCount, 114);
  EXPECT_STREQ(state->syncedCfi, "");
  EXPECT_STREQ(state->syncedLocalCfi, "");
  EXPECT_STREQ(state->remoteUpdatedAt, "");
  EXPECT_EQ(state->remoteCfiHash, 0u);
  EXPECT_FALSE(state->refused);
  EXPECT_STREQ(state->refusedLocalCfi, "");
  EXPECT_FALSE(state->pending.present);
  EXPECT_FALSE(state->conflict);
  EXPECT_EQ(state->bookId, 10000001u);
}

// ---- pull ------------------------------------------------------------------------

TEST(BookFusionPolicy, ClassifyPullTable) {
  struct Case {
    const char* name;
    ResultKind kind;
    const char* remoteCfi;
    const char* remoteUpdatedAt;  // nullptr: no usable position
    const char* pendingCfi;       // nullptr: no pending
    PullAction expected;
  };
  const Case cases[] = {
      {"404", ResultKind::NotFound, nullptr, nullptr, nullptr, PullAction::NoRemotePosition},
      {"404 with pending", ResultKind::NotFound, nullptr, nullptr, kCfiB, PullAction::NoRemotePosition},
      {"2xx without position", ResultKind::Ok, kCfiK, nullptr, nullptr, PullAction::NoRemotePosition},
      {"same updated_at", ResultKind::Ok, kCfiK, kT1, nullptr, PullAction::Unchanged},
      {"same instant other format", ResultKind::Ok, kCfiK, "2026-12-17T17:47:33+02:00", nullptr, PullAction::Unchanged},
      {"echo of our push", ResultKind::Ok, kCfiA, kT2, nullptr, PullAction::Echo},
      {"echo of an unrecorded push", ResultKind::Ok, kCfiB, kT2, kCfiB, PullAction::Echo},
      {"changed", ResultKind::Ok, kCfiK, kT2, nullptr, PullAction::Decode},
      {"changed without cfi", ResultKind::Ok, nullptr, kT2, nullptr, PullAction::Decode},
      {"changed with pending", ResultKind::Ok, kCfiK, kT2, kCfiB, PullAction::Decode},
      {"401", ResultKind::Unauthorized, nullptr, nullptr, nullptr, PullAction::NeedsRelink},
      {"429/5xx", ResultKind::Retryable, nullptr, nullptr, nullptr, PullAction::RetryLater},
      {"network", ResultKind::Network, nullptr, nullptr, nullptr, PullAction::RetryLater},
      {"malformed", ResultKind::Malformed, nullptr, nullptr, nullptr, PullAction::RetryLater},
      {"rejected", ResultKind::Rejected, nullptr, nullptr, nullptr, PullAction::RetryLater},
  };
  for (const Case& c : cases) {
    auto state = makeState();
    if (c.pendingCfi) setPending(*state, c.pendingCfi);
    auto remote = makeRemote(c.remoteCfi, c.remoteUpdatedAt);
    EXPECT_EQ(classifyPull(*state, c.kind, *remote), c.expected) << c.name;
  }

  // A device that never synced this book: any remote position is new, even an
  // empty remoteUpdatedAt never counts as "unchanged".
  auto fresh = std::make_unique<BookState>();
  fresh->reset(1);
  auto remote = makeRemote(kCfiK, kT1);
  EXPECT_EQ(classifyPull(*fresh, ResultKind::Ok, *remote), PullAction::Decode);
  auto noCfi = makeRemote(nullptr, kT1);
  EXPECT_EQ(classifyPull(*fresh, ResultKind::Ok, *noCfi), PullAction::Decode);
  EXPECT_STREQ(pullActionName(PullAction::Decode), "decode");
}

TEST(BookFusionPolicy, DecideRemoteChangeTable) {
  struct Case {
    const char* name;
    Trigger trigger;
    DecodeOutcome decode;
    bool plausible;
    bool unchanged;
    bool turned;
    OnNewer onNewer;
    bool conflict;
    bool currentPage;
    bool hasPercentage;
    RemoteChangeAction expected;
  };
  constexpr auto A = Trigger::Auto;
  constexpr auto M = Trigger::Manual;
  constexpr auto OK = DecodeOutcome::Ok;
  constexpr auto BAD = DecodeOutcome::Incompatible;
  constexpr auto TMP = DecodeOutcome::Transient;
  constexpr auto J = OnNewer::Jump;
  constexpr auto K = OnNewer::Ask;
  const Case cases[] = {
      {"auto silent jump", A, OK, true, true, false, J, false, false, true, RemoteChangeAction::JumpSilently},
      {"setting Ask", A, OK, true, true, false, K, false, false, true, RemoteChangeAction::Prompt},
      {"local moved", A, OK, true, false, false, J, false, false, true, RemoteChangeAction::Prompt},
      {"page turned since open", A, OK, true, true, true, J, false, false, true, RemoteChangeAction::Prompt},
      {"conflict marker", A, OK, true, true, false, J, true, false, true, RemoteChangeAction::Prompt},
      {"manual never silent", M, OK, true, true, false, J, false, false, true, RemoteChangeAction::Prompt},
      {"already on that page", A, OK, true, false, true, K, true, true, true, RemoteChangeAction::AlreadyThere},
      {"manual already there", M, OK, true, true, false, J, false, true, true, RemoteChangeAction::AlreadyThere},
      {"decode failed", A, BAD, true, true, false, J, false, false, true, RemoteChangeAction::RefuseDifferentCopy},
      {"implausible edition", A, OK, false, true, false, J, false, false, true,
       RemoteChangeAction::RefuseDifferentCopy},
      {"implausible even on current page", A, OK, false, true, false, J, false, true, true,
       RemoteChangeAction::RefuseDifferentCopy},
      {"manual percentage fallback", M, BAD, true, true, false, J, false, false, true,
       RemoteChangeAction::PromptPercentage},
      {"manual implausible fallback", M, OK, false, false, true, K, true, false, true,
       RemoteChangeAction::PromptPercentage},
      {"manual without percentage", M, BAD, true, true, false, J, false, false, false,
       RemoteChangeAction::RefuseDifferentCopy},
      {"transient auto", A, TMP, true, true, false, J, false, false, true, RemoteChangeAction::RetryLater},
      {"transient manual", M, TMP, false, false, false, J, false, false, true, RemoteChangeAction::RetryLater},
  };
  for (const Case& c : cases) {
    RemoteChangeInputs in;
    in.trigger = c.trigger;
    in.decode = c.decode;
    in.editionPlausible = c.plausible;
    in.localUnchangedSinceSync = c.unchanged;
    in.userTurnedPage = c.turned;
    in.onNewer = c.onNewer;
    in.conflict = c.conflict;
    in.targetIsCurrentPage = c.currentPage;
    in.remoteHasPercentage = c.hasPercentage;
    EXPECT_EQ(decideRemoteChange(in), c.expected) << c.name;
  }
  EXPECT_STREQ(remoteChangeActionName(RemoteChangeAction::RefuseDifferentCopy), "different_copy");
}

TEST(BookFusionPolicy, LocalUnchangedSinceSync) {
  auto state = makeState();
  EXPECT_TRUE(localUnchangedSinceSync(*state, kCfiA, false));
  EXPECT_FALSE(localUnchangedSinceSync(*state, kCfiB, true));
  EXPECT_FALSE(localUnchangedSinceSync(*state, nullptr, true));
  std::strcpy(state->syncedLocalCfi, kCfiL);
  EXPECT_TRUE(localUnchangedSinceSync(*state, kCfiL, false));
  setPending(*state, kCfiB);
  EXPECT_FALSE(localUnchangedSinceSync(*state, kCfiA, true));

  // Nothing agreed yet: only the book start counts as unchanged.
  auto fresh = makeState("", "");
  EXPECT_TRUE(localUnchangedSinceSync(*fresh, kCfiB, true));
  EXPECT_FALSE(localUnchangedSinceSync(*fresh, kCfiB, false));
  EXPECT_FALSE(localUnchangedSinceSync(*fresh, "", false));
}

TEST(BookFusionPolicy, PullApplyFunctions) {
  auto remote = makeRemote(kCfiK, kT2);

  auto echo = makeState();
  applyEcho(*echo, *remote);
  EXPECT_STREQ(echo->remoteUpdatedAt, kT2);
  EXPECT_STREQ(echo->syncedCfi, kCfiA);

  // Echo of our own push whose 2xx was never recorded: it becomes agreed.
  auto lost = makeState();
  setPending(*lost, kCfiK);
  lost->conflict = true;
  applyEcho(*lost, *remote);
  EXPECT_STREQ(lost->syncedCfi, kCfiK);
  EXPECT_FALSE(lost->pending.present);
  EXPECT_FALSE(lost->conflict);

  auto jump = makeState();
  setPending(*jump, kCfiB);
  jump->conflict = true;
  applyJump(*jump, *remote, kCfiL);
  EXPECT_STREQ(jump->remoteUpdatedAt, kT2);
  EXPECT_STREQ(jump->syncedCfi, kCfiK);
  EXPECT_STREQ(jump->syncedLocalCfi, kCfiL);
  EXPECT_FALSE(jump->pending.present);
  EXPECT_FALSE(jump->conflict);
  applyJump(*jump, *remote, nullptr);
  EXPECT_STREQ(jump->syncedLocalCfi, "");
  applyJump(*jump, *remote, kCfiK);  // landed exactly on the remote CFI
  EXPECT_STREQ(jump->syncedLocalCfi, "");
  applyJump(*jump, *remote, "garbage");
  EXPECT_STREQ(jump->syncedLocalCfi, "");

  auto stay = makeState();
  setPending(*stay, kCfiB);
  stay->conflict = true;
  applyStayHere(*stay, *remote);
  EXPECT_STREQ(stay->remoteUpdatedAt, kT2);
  EXPECT_STREQ(stay->syncedCfi, "");
  EXPECT_TRUE(stay->pending.present);
  EXPECT_FALSE(stay->conflict);

  auto percent = makeState();
  setPending(*percent, kCfiB);
  applyPercentageJump(*percent, *remote);
  EXPECT_STREQ(percent->remoteUpdatedAt, kT2);
  EXPECT_STREQ(percent->syncedCfi, "");
  EXPECT_FALSE(percent->pending.present);

  // Refusal: needs the page shown now; drops an older push; idempotent.
  auto refuse = makeState();
  setPending(*refuse, kCfiB);
  refuse->conflict = true;
  EXPECT_FALSE(applyRefuse(*refuse, *remote, nullptr));
  EXPECT_FALSE(applyRefuse(*refuse, *remote, "chapter 3"));
  EXPECT_STREQ(refuse->remoteUpdatedAt, kT1);  // nothing recorded: the guard stays closed
  EXPECT_FALSE(refuse->refused);
  EXPECT_TRUE(refuse->pending.present);
  EXPECT_TRUE(applyRefuse(*refuse, *remote, kCfiB));
  EXPECT_STREQ(refuse->remoteUpdatedAt, kT2);
  EXPECT_EQ(refuse->remoteCfiHash, api::cfiFingerprint(kCfiK));
  EXPECT_TRUE(refuse->refused);
  EXPECT_STREQ(refuse->refusedLocalCfi, kCfiB);
  EXPECT_STREQ(refuse->syncedCfi, kCfiA);
  EXPECT_FALSE(refuse->pending.present);
  EXPECT_FALSE(refuse->conflict);
  setPending(*refuse, kCfiC);                          // the user read on after the refusal
  EXPECT_FALSE(applyRefuse(*refuse, *remote, kCfiC));  // same write refused again: no change
  EXPECT_STREQ(refuse->refusedLocalCfi, kCfiB);
  EXPECT_TRUE(refuse->pending.present);

  // Every other apply ends the refusal and records the remote fingerprint.
  for (int which = 0; which < 4; ++which) {
    auto state = makeState();
    ASSERT_TRUE(applyRefuse(*state, *remote, kCfiA));
    auto other = makeRemote(kCfiB, kT3);
    if (which == 0) applyEcho(*state, *other);
    if (which == 1) applyJump(*state, *other, nullptr);
    if (which == 2) applyStayHere(*state, *other);
    if (which == 3) applyPercentageJump(*state, *other);
    EXPECT_FALSE(state->refused) << which;
    EXPECT_STREQ(state->refusedLocalCfi, "") << which;
    EXPECT_STREQ(state->remoteUpdatedAt, kT3) << which;
    EXPECT_EQ(state->remoteCfiHash, api::cfiFingerprint(kCfiB)) << which;
  }

  auto seen = makeState();
  seen->notFound = true;
  applyRemoteSeen(*seen, ResultKind::NotFound, *remote);
  EXPECT_TRUE(seen->notFound);
  applyRemoteSeen(*seen, ResultKind::Ok, *remote);
  EXPECT_FALSE(seen->notFound);
}

// ---- push ------------------------------------------------------------------------

TEST(BookFusionPolicy, CaptureTable) {
  struct Case {
    const char* name;
    const char* pendingBefore;
    bool conflictBefore;
    const char* local;
    CaptureAction expected;
    const char* pendingAfter;  // nullptr: none
    bool conflictAfter;
  };
  const Case cases[] = {
      {"unchanged", nullptr, false, kCfiA, CaptureAction::Unchanged, nullptr, false},
      {"unchanged via landed page", nullptr, false, kCfiL, CaptureAction::Unchanged, nullptr, false},
      {"moved", nullptr, false, kCfiB, CaptureAction::StoredPending, kCfiB, false},
      {"same pending", kCfiB, false, kCfiB, CaptureAction::AlreadyPending, kCfiB, false},
      {"moved further", kCfiB, true, kCfiK, CaptureAction::StoredPending, kCfiK, true},
      {"back at agreed", kCfiB, true, kCfiA, CaptureAction::ClearedPending, nullptr, false},
      {"encode failed", kCfiB, false, "", CaptureAction::Skipped, kCfiB, false},
      {"not a cfi", nullptr, false, "chapter 3", CaptureAction::Skipped, nullptr, false},
  };
  for (const Case& c : cases) {
    auto state = makeState();
    std::strcpy(state->syncedLocalCfi, kCfiL);
    if (c.pendingBefore) setPending(*state, c.pendingBefore);
    state->conflict = c.conflictBefore;
    EXPECT_EQ(capturePosition(*state, payload(c.local), 2000), c.expected) << c.name;
    EXPECT_EQ(state->pending.present, c.pendingAfter != nullptr) << c.name;
    if (c.pendingAfter) {
      EXPECT_STREQ(state->pending.cfi, c.pendingAfter) << c.name;
    }
    EXPECT_EQ(state->conflict, c.conflictAfter) << c.name;
  }
  EXPECT_TRUE(captureChangedState(CaptureAction::StoredPending));
  EXPECT_TRUE(captureChangedState(CaptureAction::ClearedPending));
  EXPECT_FALSE(captureChangedState(CaptureAction::AlreadyPending));
  EXPECT_FALSE(captureChangedState(CaptureAction::Unchanged));
  EXPECT_FALSE(captureChangedState(CaptureAction::Skipped));
}

TEST(BookFusionPolicy, CaptureStoresPayload) {
  auto state = makeState("", "");
  api::PositionPayload p = payload(kCfiB, 120);
  p.pagePositionInBook = 1.7;
  p.percentage = -3;
  ASSERT_EQ(capturePosition(*state, p, 1797522453), CaptureAction::StoredPending);
  EXPECT_EQ(state->pending.chapterIndex, 120);
  EXPECT_DOUBLE_EQ(state->pending.pagePositionInBook, 1.0);
  EXPECT_DOUBLE_EQ(state->pending.percentage, 0.0);
  EXPECT_EQ(state->pending.capturedEpoch, 1797522453);
  p = payload(kCfiK, 70000);
  EXPECT_EQ(capturePosition(*state, p, 0), CaptureAction::Skipped);
  p = payload(kCfiK);
  p.percentage = std::nan("");
  ASSERT_EQ(capturePosition(*state, p, 0), CaptureAction::StoredPending);
  EXPECT_DOUBLE_EQ(state->pending.percentage, 0.0);
  EXPECT_EQ(state->pending.capturedEpoch, 0);
}

TEST(BookFusionPolicy, GuardTable) {
  struct Case {
    const char* name;
    bool pending;
    ResultKind kind;
    const char* remoteCfi;
    const char* remoteUpdatedAt;
    const char* stateUpdatedAt;
    GuardAction expected;
  };
  const Case cases[] = {
      {"nothing pending", false, ResultKind::Ok, kCfiK, kT2, kT1, GuardAction::NothingPending},
      {"404: nothing stored", true, ResultKind::NotFound, nullptr, nullptr, kT1, GuardAction::Post},
      {"2xx without position", true, ResultKind::Ok, kCfiK, nullptr, kT1, GuardAction::Post},
      {"remote unchanged", true, ResultKind::Ok, kCfiK, kT1, kT1, GuardAction::Post},
      {"remote is agreed (echo)", true, ResultKind::Ok, kCfiA, kT2, kT1, GuardAction::Post},
      {"remote is our pending", true, ResultKind::Ok, kCfiB, kT2, kT1, GuardAction::Post},
      {"someone else wrote", true, ResultKind::Ok, kCfiK, kT2, kT1, GuardAction::Conflict},
      {"someone else wrote without cfi", true, ResultKind::Ok, nullptr, kT2, kT1, GuardAction::Conflict},
      {"never seen remote", true, ResultKind::Ok, kCfiK, kT1, "", GuardAction::Conflict},
      {"401", true, ResultKind::Unauthorized, nullptr, nullptr, kT1, GuardAction::NeedsRelink},
      {"network", true, ResultKind::Network, nullptr, nullptr, kT1, GuardAction::RetryLater},
      {"5xx", true, ResultKind::Retryable, nullptr, nullptr, kT1, GuardAction::RetryLater},
      {"malformed", true, ResultKind::Malformed, nullptr, nullptr, kT1, GuardAction::RetryLater},
      {"rejected", true, ResultKind::Rejected, nullptr, nullptr, kT1, GuardAction::RetryLater},
  };
  for (const Case& c : cases) {
    auto state = makeState(kCfiA, c.stateUpdatedAt);
    if (c.pending) setPending(*state, kCfiB);
    auto remote = makeRemote(c.remoteCfi, c.remoteUpdatedAt);
    EXPECT_EQ(decideGuard(*state, c.kind, *remote), c.expected) << c.name;
  }
  auto state = makeState();
  applyConflict(*state);
  EXPECT_TRUE(state->conflict);
}

TEST(BookFusionPolicy, PostResultTable) {
  struct Case {
    const char* name;
    ResultKind kind;
    const char* responseUpdatedAt;
    PostOutcome expected;
    bool pendingCleared;
    const char* syncedAfter;
    const char* remoteUpdatedAtAfter;
    bool notFoundAfter;
  };
  const Case cases[] = {
      {"2xx with updated_at", ResultKind::Ok, kT2, PostOutcome::Synced, true, kCfiB, kT2, false},
      {"2xx without updated_at", ResultKind::Ok, nullptr, PostOutcome::Synced, true, kCfiB, kT1, false},
      {"404", ResultKind::NotFound, nullptr, PostOutcome::BookGone, false, kCfiA, kT1, true},
      {"401", ResultKind::Unauthorized, nullptr, PostOutcome::NeedsRelink, false, kCfiA, kT1, false},
      {"network", ResultKind::Network, nullptr, PostOutcome::RetryLater, false, kCfiA, kT1, false},
      {"5xx", ResultKind::Retryable, nullptr, PostOutcome::RetryLater, false, kCfiA, kT1, false},
      {"422", ResultKind::Rejected, nullptr, PostOutcome::Rejected, false, kCfiA, kT1, false},
  };
  for (const Case& c : cases) {
    auto state = makeState();
    std::strcpy(state->syncedLocalCfi, kCfiL);
    setPending(*state, kCfiB);
    state->conflict = c.kind == ResultKind::Ok;  // a manual push after "Stay here"
    api::PostResponse response;
    if (c.responseUpdatedAt) {
      response.hasUpdatedAt = true;
      std::strcpy(response.updatedAt, c.responseUpdatedAt);
    }
    EXPECT_EQ(applyPostResult(*state, c.kind, response, kCfiB), c.expected) << c.name;
    EXPECT_EQ(state->pending.present, !c.pendingCleared) << c.name;
    EXPECT_STREQ(state->syncedCfi, c.syncedAfter) << c.name;
    EXPECT_STREQ(state->remoteUpdatedAt, c.remoteUpdatedAtAfter) << c.name;
    EXPECT_EQ(state->notFound, c.notFoundAfter) << c.name;
    if (c.expected == PostOutcome::Synced) {
      EXPECT_FALSE(state->conflict) << c.name;
      EXPECT_STREQ(state->syncedLocalCfi, "") << c.name;
    }
  }

  // A newer capture made while the POST was in flight is kept.
  auto state = makeState();
  setPending(*state, kCfiK);
  api::PostResponse response;
  EXPECT_EQ(applyPostResult(*state, ResultKind::Ok, response, kCfiB), PostOutcome::Synced);
  EXPECT_STREQ(state->syncedCfi, kCfiB);
  ASSERT_TRUE(state->pending.present);
  EXPECT_STREQ(state->pending.cfi, kCfiK);

  // A successful POST proves the id exists again.
  state->notFound = true;
  EXPECT_EQ(applyPostResult(*state, ResultKind::Ok, response, kCfiK), PostOutcome::Synced);
  EXPECT_FALSE(state->notFound);
  EXPECT_FALSE(state->pending.present);
  EXPECT_STREQ(postOutcomeName(PostOutcome::BookGone), "book_gone");
}

// ---- end-to-end scenarios (pure state machine) -------------------------------------

TEST(BookFusionPolicy, ScenarioReadElsewhereThenOpenHere) {
  // Agreed at A; the Kindle moves to K; this device opens unchanged -> silent jump.
  auto state = makeState();
  auto remote = makeRemote(kCfiK, kT2);
  ASSERT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Decode);
  RemoteChangeInputs in;
  in.decode = DecodeOutcome::Ok;
  in.editionPlausible = true;
  in.localUnchangedSinceSync = localUnchangedSinceSync(*state, kCfiA, false);
  ASSERT_EQ(decideRemoteChange(in), RemoteChangeAction::JumpSilently);
  applyJump(*state, *remote, kCfiL);

  // Closing without reading: our page encodes to kCfiL -> nothing to push.
  EXPECT_EQ(capturePosition(*state, payload(kCfiL), 3000), CaptureAction::Unchanged);
  // Reopening: same remote -> unchanged.
  EXPECT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Unchanged);
}

TEST(BookFusionPolicy, ScenarioOfflineReadingConflict) {
  // Agreed at A. Offline here: read to B and exit. Meanwhile the Kindle wrote K.
  auto state = makeState();
  ASSERT_EQ(capturePosition(*state, payload(kCfiB), 1000), CaptureAction::StoredPending);
  auto remote = makeRemote(kCfiK, kT2);
  // Sleep delivery: the guard GET sees a foreign write -> no overwrite.
  ASSERT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::Conflict);
  applyConflict(*state);
  // Next open: remote changed, local has a pending push -> prompt.
  ASSERT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Decode);
  RemoteChangeInputs in;
  in.decode = DecodeOutcome::Ok;
  in.editionPlausible = true;
  in.localUnchangedSinceSync = localUnchangedSinceSync(*state, kCfiB, false);
  in.conflict = state->conflict;
  ASSERT_EQ(decideRemoteChange(in), RemoteChangeAction::Prompt);
  // "Stay here": the local position wins and is pushed.
  applyStayHere(*state, *remote);
  EXPECT_EQ(capturePosition(*state, payload(kCfiB), 2000), CaptureAction::AlreadyPending);
  ASSERT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::Post);
  api::PostResponse response;
  response.hasUpdatedAt = true;
  std::strcpy(response.updatedAt, "2026-12-17T16:30:00Z");
  ASSERT_EQ(applyPostResult(*state, ResultKind::Ok, response, kCfiB), PostOutcome::Synced);
  // Our own write comes back unchanged on the next open.
  auto echoed = makeRemote(kCfiB, "2026-12-17T16:30:00Z");
  EXPECT_EQ(classifyPull(*state, ResultKind::Ok, *echoed), PullAction::Unchanged);
}

TEST(BookFusionPolicy, ScenarioStayHereWithoutReadingStillPushes) {
  auto state = makeState();
  auto remote = makeRemote(kCfiK, kT2);
  applyStayHere(*state, *remote);
  // The user did not turn a page: the local position A is still pushed.
  ASSERT_EQ(capturePosition(*state, payload(kCfiA), 1000), CaptureAction::StoredPending);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::Post);
}

TEST(BookFusionPolicy, ScenarioEchoWithoutUpdatedAtInPostResponse) {
  auto state = makeState();
  ASSERT_EQ(capturePosition(*state, payload(kCfiB), 1000), CaptureAction::StoredPending);
  api::PostResponse empty;
  ASSERT_EQ(applyPostResult(*state, ResultKind::Ok, empty, kCfiB), PostOutcome::Synced);
  EXPECT_STREQ(state->remoteUpdatedAt, kT1);  // left as is
  auto echoed = makeRemote(kCfiB, kT2);
  ASSERT_EQ(classifyPull(*state, ResultKind::Ok, *echoed), PullAction::Echo);
  applyEcho(*state, *echoed);
  EXPECT_EQ(classifyPull(*state, ResultKind::Ok, *echoed), PullAction::Unchanged);
  // The next push is not blocked by our own echoed write.
  ASSERT_EQ(capturePosition(*state, payload(kCfiK), 2000), CaptureAction::StoredPending);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *echoed), GuardAction::Post);
}

TEST(BookFusionPolicy, ScenarioDifferentCopyDoesNotBlockReadingOn) {
  // An undecodable copy must not block this device forever: once the user
  // reads on here after the refusal, that position is pushed.
  auto state = makeState();
  auto remote = makeRemote("epubcfi(/6/30!/4[Silo2_Body-7]/2/24,/1:0,/1:1)", kT2);
  ASSERT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Decode);
  ASSERT_EQ(decideUndecodable(*state, *remote), RemoteChangeAction::RefuseDifferentCopy);
  ASSERT_TRUE(applyRefuse(*state, *remote, kCfiA));  // the agreed page is shown
  // The refused write is decided again on the next open (refused again, no change).
  EXPECT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Decode);
  EXPECT_FALSE(applyRefuse(*state, *remote, kCfiA));
  ASSERT_EQ(capturePosition(*state, payload(kCfiB), 1000), CaptureAction::StoredPending);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::Post);
  // Opened again before delivery: refusing the same write keeps the new push.
  EXPECT_FALSE(applyRefuse(*state, *remote, kCfiB));
  EXPECT_EQ(capturePosition(*state, payload(kCfiB), 2000), CaptureAction::AlreadyPending);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::Post);
  api::PostResponse response;
  response.hasUpdatedAt = true;
  std::strcpy(response.updatedAt, kT3);
  ASSERT_EQ(applyPostResult(*state, ResultKind::Ok, response, kCfiB), PostOutcome::Synced);
  EXPECT_FALSE(state->refused);
  EXPECT_STREQ(state->refusedLocalCfi, "");
}

// ---- review regressions -----------------------------------------------------------

// F1a: a never-synced book; another client wrote a cfi-less position. Opening
// and closing without reading must not push the book start over it.
TEST(BookFusionPolicy, RefusedRemoteIsNotOverwrittenByOpenAndClose) {
  auto state = std::make_unique<BookState>();
  state->reset(10000001);
  auto remote = liveCfiLessRemote();
  ASSERT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Decode);
  ASSERT_EQ(decideUndecodable(*state, *remote), RemoteChangeAction::RefuseDifferentCopy);
  ASSERT_TRUE(applyRefuse(*state, *remote, kBookStart));
  EXPECT_EQ(capturePosition(*state, payload(kBookStart, 0), 1000), CaptureAction::Unchanged);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::NothingPending);
  EXPECT_FALSE(autoPushAllowed(*state));
  // Reading on here after being told is pushed.
  ASSERT_EQ(capturePosition(*state, payload(kCfiB), 2000), CaptureAction::StoredPending);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::Post);
  // Paging back to where it was refused withdraws that push again.
  EXPECT_EQ(capturePosition(*state, payload(kBookStart, 0), 3000), CaptureAction::ClearedPending);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::NothingPending);
}

// F1b: a push captured before the foreign (undecodable) write was held by the
// guard; the refusal must not release it, not even before the next capture.
TEST(BookFusionPolicy, RefusalDropsPushCapturedBeforeTheForeignWrite) {
  auto state = makeState();
  setPending(*state, kCfiB);
  auto remote = liveCfiLessRemote(kT2);  // the phone read on after our capture
  ASSERT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::Conflict);
  applyConflict(*state);
  ASSERT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Decode);
  ASSERT_EQ(decideUndecodable(*state, *remote), RemoteChangeAction::RefuseDifferentCopy);
  ASSERT_TRUE(applyRefuse(*state, *remote, kCfiB));
  EXPECT_FALSE(state->conflict);
  // Reset before the reader exits: nothing stale is left to deliver.
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::NothingPending);
  // Closing without reading: still nothing.
  EXPECT_EQ(capturePosition(*state, payload(kCfiB), 2000), CaptureAction::Unchanged);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::NothingPending);
}

// A refused write stays visible to a manual sync, whose percentage prompt
// resolves it either way.
TEST(BookFusionPolicy, ManualSyncCanStillResolveARefusedWrite) {
  for (const bool cont : {false, true}) {
    auto state = makeState();
    auto remote = liveCfiLessRemote(kT2);
    ASSERT_TRUE(applyRefuse(*state, *remote, kCfiB));
    ASSERT_EQ(capturePosition(*state, payload(kCfiB), 1000), CaptureAction::Unchanged);  // manual: capture first
    ASSERT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Decode);
    ASSERT_EQ(decideUndecodable(*state, *remote, Trigger::Manual), RemoteChangeAction::PromptPercentage);
    if (cont) {
      applyPercentageJump(*state, *remote);
    } else {
      applyStayHere(*state, *remote);
    }
    EXPECT_FALSE(state->refused) << cont;
    EXPECT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Unchanged) << cont;
    // Stay here: the page shown wins and is pushed even without reading on.
    ASSERT_EQ(capturePosition(*state, payload(kCfiB), 2000), CaptureAction::StoredPending) << cont;
    EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::Post) << cont;
  }
}

// After a refusal, a newer foreign write is guarded again.
TEST(BookFusionPolicy, NewForeignWriteAfterRefusalIsGuarded) {
  auto state = makeState();
  ASSERT_TRUE(applyRefuse(*state, *liveCfiLessRemote(kT2), kCfiB));
  setPending(*state, kCfiC);
  auto newer = liveCfiLessRemote(kT3);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *newer), GuardAction::Conflict);
  auto decodable = makeRemote(kCfiK, kT3);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *decodable), GuardAction::Conflict);
  // Refusing the newer write: our push predates it (or cannot be ordered) and goes.
  EXPECT_EQ(classifyPull(*state, ResultKind::Ok, *newer), PullAction::Decode);
  ASSERT_TRUE(applyRefuse(*state, *newer, kCfiC));
  EXPECT_FALSE(state->pending.present);
  EXPECT_STREQ(state->refusedLocalCfi, kCfiC);
}

// Without the local position the refusal records nothing: DESIGN §4 guard.
TEST(BookFusionPolicy, RefusalWithoutLocalPositionKeepsTheGuard) {
  auto state = makeState();
  auto remote = liveCfiLessRemote(kT2);
  EXPECT_FALSE(applyRefuse(*state, *remote, ""));
  ASSERT_EQ(capturePosition(*state, payload(kCfiB), 1000), CaptureAction::StoredPending);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::Conflict);
}

// F2: a book whose POST said 404 is not delivered automatically any more.
TEST(BookFusionPolicy, GoneBookIsNotDeliveredAutomatically) {
  auto state = makeState();
  setPending(*state, kCfiB);
  EXPECT_TRUE(autoPushAllowed(*state));
  api::PostResponse none;
  ASSERT_EQ(applyPostResult(*state, ResultKind::NotFound, none, kCfiB), PostOutcome::BookGone);
  EXPECT_TRUE(state->notFound);
  EXPECT_TRUE(state->pending.present);  // kept for a manual sync
  EXPECT_FALSE(autoPushAllowed(*state));
  EXPECT_FALSE(autoPullAllowed(*state, 5000));
  api::ReadingPosition empty;
  for (const ResultKind kind : {ResultKind::NotFound, ResultKind::Ok, ResultKind::Network}) {
    EXPECT_EQ(decideGuard(*state, kind, empty), GuardAction::BookGone);
    EXPECT_EQ(decideGuard(*state, kind, empty, Trigger::Auto), GuardAction::BookGone);
  }
  // A manual sync may still try, and a 2xx brings the book back.
  EXPECT_EQ(decideGuard(*state, ResultKind::NotFound, empty, Trigger::Manual), GuardAction::Post);
  ASSERT_EQ(applyPostResult(*state, ResultKind::Ok, none, kCfiB), PostOutcome::Synced);
  EXPECT_FALSE(state->notFound);
  setPending(*state, kCfiC);
  EXPECT_TRUE(autoPushAllowed(*state));
  EXPECT_STREQ(guardActionName(GuardAction::BookGone), "book_gone");
  auto nothing = makeState();
  nothing->notFound = true;
  EXPECT_EQ(decideGuard(*nothing, ResultKind::Ok, empty), GuardAction::NothingPending);
}

// F4: two writes stamped with the same second are told apart by their CFI
// text, and sub-second digits are compared.
TEST(BookFusionPolicy, SameSecondForeignWriteIsNotUnchanged) {
  // remoteUpdatedAt learned from a GET (fingerprint known).
  auto state = makeState(kCfiB, "");
  applyEcho(*state, *makeRemote(kCfiB, kT1));
  auto foreign = makeRemote(kCfiK, kT1);
  EXPECT_EQ(classifyPull(*state, ResultKind::Ok, *foreign), PullAction::Decode);
  setPending(*state, kCfiA);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *foreign), GuardAction::Conflict);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *makeRemote(kCfiB, kT1)), GuardAction::Post);

  // From a POST response that echoed the stored cfi.
  auto posted = makeState(kCfiA, kT1);
  setPending(*posted, kCfiB);
  api::PostResponse response;
  response.hasUpdatedAt = true;
  std::strcpy(response.updatedAt, kT2);
  response.cfiHash = api::cfiFingerprint(kCfiB);
  ASSERT_EQ(applyPostResult(*posted, ResultKind::Ok, response, kCfiB), PostOutcome::Synced);
  EXPECT_EQ(classifyPull(*posted, ResultKind::Ok, *makeRemote(kCfiK, kT2)), PullAction::Decode);
  EXPECT_EQ(classifyPull(*posted, ResultKind::Ok, *makeRemote(kCfiB, kT2)), PullAction::Unchanged);

  // The reviewer's case: our POST's updated_at had a fraction (no echoed cfi).
  auto fraction = makeState(kCfiB, "");
  response.cfiHash = 0;
  std::strcpy(response.updatedAt, "2026-12-17T15:47:33.100Z");
  setPending(*fraction, kCfiC);
  ASSERT_EQ(applyPostResult(*fraction, ResultKind::Ok, response, kCfiC), PostOutcome::Synced);
  EXPECT_EQ(fraction->remoteCfiHash, 0u);
  auto later = makeRemote(kCfiK, "2026-12-17T15:47:33.900Z");
  EXPECT_EQ(classifyPull(*fraction, ResultKind::Ok, *later), PullAction::Decode);
  setPending(*fraction, kCfiA);
  EXPECT_EQ(decideGuard(*fraction, ResultKind::Ok, *later), GuardAction::Conflict);
  // Unknown fingerprint (old state, or a POST reply without cfi): by updated_at alone.
  EXPECT_EQ(classifyPull(*fraction, ResultKind::Ok, *makeRemote(kCfiK, "2026-12-17T15:47:33.1Z")),
            PullAction::Unchanged);
}

// Review S1: CrossInk's own progress was lost (Clear Reading Cache, a
// re-downloaded copy, an unreadable progress file) while the BookFusion state
// still holds an agreed position and the remote is unchanged. The book opens
// at its start; that start must not be captured or pushed, and the pull
// restores the agreed position.
TEST(BookFusionPolicy, LocalProgressLost) {
  auto state = makeState(kCfiA, kT1);
  EXPECT_TRUE(localProgressLost(*state, kBookStart, true, false));
  EXPECT_TRUE(localProgressLost(*state, "", true, false));  // start page not encodable
  // Not lost: a page was turned, not at the start, or at the agreed position.
  EXPECT_FALSE(localProgressLost(*state, kBookStart, true, true));
  EXPECT_FALSE(localProgressLost(*state, kCfiB, false, false));
  EXPECT_FALSE(localProgressLost(*state, kCfiA, true, false));
  std::strcpy(state->syncedLocalCfi, kBookStart);
  EXPECT_FALSE(localProgressLost(*state, kBookStart, true, false));  // agreed position is on this start page
  state->syncedLocalCfi[0] = '\0';
  // Nothing agreed yet (rule 5 covers the start then), or a push is pending.
  EXPECT_FALSE(localProgressLost(*makeState("", ""), kBookStart, true, false));
  setPending(*state, kCfiB);
  EXPECT_FALSE(localProgressLost(*state, kBookStart, true, false));
}

TEST(BookFusionPolicy, ScenarioLostLocalProgressDoesNotOverwriteRemote) {
  auto state = makeState(kCfiA, kT1);
  auto remote = makeRemote(kCfiA, kT1);
  // Without the check the pull is Unchanged and the start page becomes a push
  // that the guard lets through (the review's reproduction).
  ASSERT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Unchanged);
  {
    auto copy = makeState(kCfiA, kT1);
    ASSERT_EQ(capturePosition(*copy, payload(kBookStart, 0), 1000), CaptureAction::StoredPending);
    ASSERT_EQ(decideGuard(*copy, ResultKind::Ok, *remote), GuardAction::Post);
  }
  // The reader asks localProgressLost() first: no capture, so nothing to post;
  // the pull restores syncedCfi without changing the state.
  ASSERT_TRUE(localProgressLost(*state, kBookStart, true, false));
  EXPECT_FALSE(state->pending.present);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::NothingPending);
  // After landing on the agreed position (syncedLocalCfi recorded), opening
  // and closing there pushes nothing.
  std::strcpy(state->syncedLocalCfi, kCfiL);
  EXPECT_EQ(capturePosition(*state, payload(kCfiL), 1000), CaptureAction::Unchanged);
  // An explicit "Stay here" at the start makes the start the user's choice.
  applyStayHere(*state, *remote);
  EXPECT_FALSE(localProgressLost(*state, kBookStart, true, false));
  EXPECT_EQ(capturePosition(*state, payload(kBookStart, 0), 1000), CaptureAction::StoredPending);
}

// ---- jump landing (BookState::landPending) -----------------------------------------

TEST(BookFusionPolicy, JumpLanding) {
  auto remote = makeRemote(kCfiK, kT2);
  auto state = makeState();
  applyJump(*state, *remote, nullptr);
  noteJumpStarted(*state);
  EXPECT_TRUE(state->landPending);
  // The page a cut-short jump left on screen is not a local change, and is not captured without a page turn.
  EXPECT_TRUE(localUnchangedSinceSync(*state, kCfiB, false));
  EXPECT_TRUE(unlandedJumpBlocksCapture(*state, false));
  EXPECT_FALSE(unlandedJumpBlocksCapture(*state, true));

  // Landed: our encoding of the page is recorded; opening and closing there pushes nothing.
  EXPECT_TRUE(noteJumpLanded(*state, kCfiL));
  EXPECT_FALSE(state->landPending);
  EXPECT_STREQ(state->syncedLocalCfi, kCfiL);
  EXPECT_FALSE(unlandedJumpBlocksCapture(*state, false));
  EXPECT_FALSE(localUnchangedSinceSync(*state, kCfiB, false));
  EXPECT_EQ(capturePosition(*state, payload(kCfiL), 3000), CaptureAction::Unchanged);
  EXPECT_FALSE(noteJumpLanded(*state, kCfiL));  // nothing changed

  // Landed exactly on the remote CFI: no second copy.
  noteJumpStarted(*state);
  EXPECT_TRUE(noteJumpLanded(*state, kCfiK));
  EXPECT_STREQ(state->syncedLocalCfi, "");

  // Ended without a landing (the user turned a page first) or with no valid encoding: nothing recorded.
  std::strcpy(state->syncedLocalCfi, kCfiL);
  noteJumpStarted(*state);
  EXPECT_TRUE(noteJumpLanded(*state, nullptr));
  EXPECT_FALSE(state->landPending);
  EXPECT_STREQ(state->syncedLocalCfi, kCfiL);
  EXPECT_FALSE(noteJumpLanded(*state, nullptr));
  noteJumpStarted(*state);
  EXPECT_TRUE(noteJumpLanded(*state, "garbage"));
  EXPECT_STREQ(state->syncedLocalCfi, kCfiL);

  // A push captured since, or nothing agreed: the page is not the agreed position.
  noteJumpStarted(*state);
  setPending(*state, kCfiB);
  EXPECT_FALSE(localUnchangedSinceSync(*state, kCfiB, false));
  EXPECT_TRUE(noteJumpLanded(*state, kCfiC));
  EXPECT_STREQ(state->syncedLocalCfi, kCfiL);
  auto fresh = makeState("", "");
  noteJumpStarted(*fresh);
  EXPECT_TRUE(noteJumpLanded(*fresh, kCfiC));
  EXPECT_STREQ(fresh->syncedLocalCfi, "");
}

TEST(BookFusionPolicy, DecisionsEndAnUnlandedJump) {
  auto remote = makeRemote(kCfiK, kT2);
  const auto started = [] {
    auto state = makeState();
    noteJumpStarted(*state);
    return state;
  };
  auto jumped = started();
  applyJump(*jumped, *remote, kCfiL);  // AlreadyThere: on the page now
  EXPECT_FALSE(jumped->landPending);
  auto jumping = started();
  applyJump(*jumping, *remote, nullptr);  // a jump: its landing is still to come
  EXPECT_TRUE(jumping->landPending);
  auto stay = started();
  applyStayHere(*stay, *remote);
  EXPECT_FALSE(stay->landPending);
  auto percent = started();
  applyPercentageJump(*percent, *remote);
  EXPECT_FALSE(percent->landPending);
  auto echoOther = started();
  applyEcho(*echoOther, *remote);  // the agreed position is unchanged: still not landed
  EXPECT_TRUE(echoOther->landPending);
  auto echoOurs = started();
  setPending(*echoOurs, kCfiK);
  applyEcho(*echoOurs, *remote);  // our own push is the agreed position now
  EXPECT_FALSE(echoOurs->landPending);
  auto posted = started();
  setPending(*posted, kCfiB);
  api::PostResponse response;
  EXPECT_EQ(applyPostResult(*posted, ResultKind::Ok, response, kCfiB), PostOutcome::Synced);
  EXPECT_FALSE(posted->landPending);
  auto failed = started();
  setPending(*failed, kCfiB);
  EXPECT_EQ(applyPostResult(*failed, ResultKind::Network, response, kCfiB), PostOutcome::RetryLater);
  EXPECT_TRUE(failed->landPending);
  auto edition = started();
  EXPECT_TRUE(reconcileEdition(*edition, EditionFingerprint{121, 1}));
  EXPECT_TRUE(edition->landPending);  // first fingerprint: nothing reset
  EXPECT_TRUE(reconcileEdition(*edition, EditionFingerprint{114, 1}));
  EXPECT_FALSE(edition->landPending);  // another edition: syncedCfi is gone
}

TEST(BookFusionPolicy, ScenarioCutShortJumpDoesNotOverwriteRemote) {
  // The X4 Pro case: agreed at A, the Kindle moves on to K (chapter 5, mid-chapter). The open pull jumps
  // there; a low-memory restart cuts the layout short and the reader reopens on the chapter start, which
  // this device encodes as kKStart. Closing the book there must not push it over the Kindle's K.
  constexpr char kKStart[] = "epubcfi(/6/40!/4/2/1:0)";
  auto state = makeState();
  auto remote = makeRemote(kCfiK, kT2);
  ASSERT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Decode);
  applyJump(*state, *remote, nullptr);
  noteJumpStarted(*state);  // saved before the layout

  // After the restart (only the saved state survives): no page turned, so no capture.
  ASSERT_TRUE(unlandedJumpBlocksCapture(*state, false));
  EXPECT_FALSE(state->pending.present);
  EXPECT_EQ(decideGuard(*state, ResultKind::Ok, *remote), GuardAction::NothingPending);
  // The next pull sees the same remote: nothing to decide, and the reader re-lands on syncedCfi.
  EXPECT_EQ(classifyPull(*state, ResultKind::Ok, *remote), PullAction::Unchanged);
  EXPECT_TRUE(noteJumpLanded(*state, kCfiL));
  EXPECT_EQ(capturePosition(*state, payload(kCfiL), 3000), CaptureAction::Unchanged);

  // Without the landing record (the old behaviour) the chapter start was pushed: the guard lets it through.
  auto old = makeState();
  applyJump(*old, *remote, nullptr);
  ASSERT_EQ(capturePosition(*old, payload(kKStart), 3000), CaptureAction::StoredPending);
  EXPECT_EQ(decideGuard(*old, ResultKind::Ok, *remote), GuardAction::Post);

  // Reading on from the page the restart left: a real position, captured and pushed as usual.
  auto readOn = makeState();
  applyJump(*readOn, *remote, nullptr);
  noteJumpStarted(*readOn);
  ASSERT_FALSE(unlandedJumpBlocksCapture(*readOn, true));
  EXPECT_TRUE(noteJumpLanded(*readOn, nullptr));
  EXPECT_EQ(capturePosition(*readOn, payload(kCfiC), 3000), CaptureAction::StoredPending);
  EXPECT_EQ(decideGuard(*readOn, ResultKind::Ok, *remote), GuardAction::Post);
}

// A-M5: a pull that was cut off (a page layout took the radio, the deadline, no Wi-Fi, the reader closed) must
// not make the 20 s limit refuse the retry or the next open.
// A-H2: the layout stalled a few pages before the jump's target. The page shown must not become the
// agreed position (opening and closing there would push nothing and never correct itself).
TEST(BookFusionPolicy, ScenarioStalledJumpStaysOpen) {
  auto state = makeState();
  auto remote = makeRemote(kCfiK, kT2);
  applyJump(*state, *remote, nullptr);
  noteJumpStarted(*state);
  // The layout stalled on the page encoded as kCfiB, short of kCfiK.
  ASSERT_TRUE(noteJumpStalled(*state));
  EXPECT_TRUE(state->landPending);
  EXPECT_STREQ(state->syncedCfi, kCfiK);
  EXPECT_STREQ(state->syncedLocalCfi, "");  // the stalled page is not recorded as the landing
  // Closing there without a page turn pushes nothing.
  EXPECT_TRUE(unlandedJumpBlocksCapture(*state, false));
  EXPECT_FALSE(state->pending.present);
  // The next open sees an unlanded jump and the local position as unchanged: it goes to kCfiK again, and a
  // newer remote write still moves the reader silently.
  EXPECT_TRUE(localUnchangedSinceSync(*state, kCfiB, false));
  // That jump lands: recorded, and closing there pushes nothing.
  EXPECT_TRUE(noteJumpLanded(*state, kCfiL));
  EXPECT_FALSE(state->landPending);
  EXPECT_EQ(capturePosition(*state, payload(kCfiL), 1000), CaptureAction::Unchanged);

  // A page turn after the stall: the user reads on from the stalled page, so their page is pushed.
  auto readOn = makeState();
  applyJump(*readOn, *remote, nullptr);
  noteJumpStarted(*readOn);
  ASSERT_TRUE(noteJumpStalled(*readOn));
  ASSERT_FALSE(unlandedJumpBlocksCapture(*readOn, true));
  EXPECT_TRUE(noteJumpLanded(*readOn, nullptr));
  EXPECT_EQ(capturePosition(*readOn, payload(kCfiC), 1000), CaptureAction::StoredPending);
  EXPECT_STREQ(readOn->pending.cfi, kCfiC);
  EXPECT_FALSE(readOn->landPending);
}

TEST(BookFusionPolicy, StalledJumpWithNothingAgreedEnds) {
  // A push captured since the jump: the landing is over, the push is kept.
  auto state = makeState();
  noteJumpStarted(*state);
  setPending(*state, kCfiB);
  EXPECT_FALSE(noteJumpStalled(*state));
  EXPECT_FALSE(state->landPending);
  EXPECT_TRUE(state->pending.present);
  // No agreed position to go back to.
  auto fresh = makeState("");
  noteJumpStarted(*fresh);
  EXPECT_FALSE(noteJumpStalled(*fresh));
  EXPECT_FALSE(fresh->landPending);
}

// A-M1 / B-H3: unsent work is looked for when Home comes to the front (and so after a boot).
TEST(BookFusionPolicy, HomeResend) {
  HomeResend in;
  in.homeInFront = true;
  in.homeWasInFront = false;
  in.nowMs = 5000;
  EXPECT_TRUE(homeResendDue(in));  // the first Home of a boot
  in.homeWasInFront = true;
  EXPECT_FALSE(homeResendDue(in));  // Home stays in front: once per entry
  in.homeInFront = false;
  EXPECT_FALSE(homeResendDue(in));
  in.homeWasInFront = false;
  EXPECT_FALSE(homeResendDue(in));  // another screen

  in.homeInFront = true;
  in.deliveryRequested = true;  // the reader closed: that delivery is on its way
  EXPECT_FALSE(homeResendDue(in));
  in.deliveryRequested = false;
  in.deliveryRunning = true;
  EXPECT_FALSE(homeResendDue(in));
  in.deliveryRunning = false;

  // Not within a minute of a delivery that ran to its end.
  in.lastDeliveryMs = 4000;
  in.nowMs = 4000 + kHomeResendMinMs - 1;
  EXPECT_FALSE(homeResendDue(in));
  in.nowMs = 4000 + kHomeResendMinMs;
  EXPECT_TRUE(homeResendDue(in));
  // millis() wrapped.
  in.lastDeliveryMs = UINT32_MAX - 999;
  in.nowMs = kHomeResendMinMs - 1001;
  EXPECT_FALSE(homeResendDue(in));
  in.nowMs = kHomeResendMinMs - 1000;
  EXPECT_TRUE(homeResendDue(in));
}

TEST(BookFusionPolicy, HomeResendCountsOnlyWhatADeliveryCanSend) {
  auto state = makeState();
  EXPECT_FALSE(homeResendWanted(*state));  // nothing pending
  setPending(*state, kCfiB);
  EXPECT_TRUE(homeResendWanted(*state));
  state->conflict = true;  // held back until the book is opened
  EXPECT_FALSE(homeResendWanted(*state));
  state->conflict = false;
  state->notFound = true;  // the id is gone
  EXPECT_FALSE(homeResendWanted(*state));
}

TEST(BookFusionPolicy, DroppedPullDoesNotUseUpTheRateLimit) {
  auto state = makeState();
  notePullStarted(*state, 1000);
  ASSERT_FALSE(autoPullAllowed(*state, 1005));
  EXPECT_TRUE(notePullDropped(*state));
  EXPECT_EQ(state->lastPullEpoch, 0);
  EXPECT_TRUE(autoPullAllowed(*state, 1005));
  EXPECT_FALSE(notePullDropped(*state));  // nothing to save twice
  // A book whose id is gone stays excluded.
  state->notFound = true;
  EXPECT_FALSE(autoPullAllowed(*state, 1005));
}

// Reading first: an automatic radio session starts only when the reader does not need its memory.
TEST(BookFusionPolicy, AutomaticStartWaitsForTheReader) {
  constexpr uint32_t kFloor = 44U * 1024U;
  ReaderMemory idle;
  idle.internalFree = 90000;
  idle.layoutMinFree = kFloor;
  EXPECT_EQ(automaticStart(idle), AutoStart::Start);

  ReaderMemory foreground = idle;
  foreground.foregroundLayout = true;
  EXPECT_EQ(automaticStart(foreground), AutoStart::WaitLayout);
  // ... whatever else is true.
  foreground.layoutWantsTick = true;
  foreground.layoutPausedForMemory = true;
  EXPECT_EQ(automaticStart(foreground), AutoStart::WaitLayout);

  ReaderMemory background = idle;
  background.layoutWantsTick = true;
  EXPECT_EQ(automaticStart(background), AutoStart::WaitLayout);
  // The layout already waits for memory: the radio would take more.
  background.layoutPausedForMemory = true;
  EXPECT_EQ(automaticStart(background), AutoStart::WaitMemory);
  // A pause flag left from a layout that has since stopped does not count.
  ReaderMemory stale = idle;
  stale.layoutPausedForMemory = true;
  EXPECT_EQ(automaticStart(stale), AutoStart::Start);

  // Short on memory already: under what one page layout needs.
  ReaderMemory low = idle;
  low.internalFree = kFloor - 1;
  EXPECT_EQ(automaticStart(low), AutoStart::WaitMemory);
  low.internalFree = kFloor;
  EXPECT_EQ(automaticStart(low), AutoStart::Start);

  EXPECT_STREQ(autoStartName(AutoStart::Start), "start");
  EXPECT_STREQ(autoStartName(AutoStart::WaitLayout), "wait_layout");
  EXPECT_STREQ(autoStartName(AutoStart::WaitMemory), "wait_memory");
}

// Automatic jobs have a time limit of 25-30 s, and a deadline is never 0 ("none").
TEST(BookFusionPolicy, AutomaticJobDeadline) {
  EXPECT_GE(kAutoJobDeadlineMs, 25000U);
  EXPECT_LE(kAutoJobDeadlineMs, 30000U);
  EXPECT_EQ(jobDeadline(1000, kAutoJobDeadlineMs), 1000U + kAutoJobDeadlineMs);
  // millis() about to wrap: the sum 0 would switch the deadline off.
  EXPECT_EQ(jobDeadline(0U - kAutoJobDeadlineMs, kAutoJobDeadlineMs), 1U);
  EXPECT_EQ(jobDeadline(0xFFFFFFF0U, 0x20U), 0x10U);
  // The retry delays: a few seconds after a layout, about a minute after a refused gate.
  EXPECT_GE(kLayoutRetryMs, 3000U);
  EXPECT_LE(kLayoutRetryMs, 10000U);
  EXPECT_EQ(kGateRetryMs, 60000U);
}

// A chapter laid out without its images for low memory is laid out again when memory admits them, and
// only then: reading is never moved or slowed for it twice.
TEST(BookFusionPolicy, RestoreImagesWhenMemoryAdmitsThem) {
  constexpr uint32_t kMinFree = 96U * 1024U;
  constexpr uint32_t kMinBlock = 20U * 1024U;
  ImageRestore ready;
  ready.layoutLacksImages = true;
  ready.imageAdmitted = true;
  ready.internalFree = 124172;  // the X4 Pro after a Wi-Fi session
  ready.largestBlock = 31732;
  ready.layoutMinFree = kMinFree;
  ready.layoutMinBlock = kMinBlock;
  EXPECT_TRUE(restoreImagesNow(ready));

  // The usual chapter: its layout has its images.
  ImageRestore complete = ready;
  complete.layoutLacksImages = false;
  EXPECT_FALSE(restoreImagesNow(complete));

  // Memory still refuses an image: the layout would leave them out again.
  ImageRestore refused = ready;
  refused.imageAdmitted = false;
  EXPECT_FALSE(restoreImagesNow(refused));

  // Not enough memory for a layout nobody needs for reading: the readable layout is kept.
  ImageRestore low = ready;
  low.internalFree = kMinFree - 1;
  EXPECT_FALSE(restoreImagesNow(low));
  low.internalFree = kMinFree;
  EXPECT_TRUE(restoreImagesNow(low));
  low.largestBlock = kMinBlock - 1;
  EXPECT_FALSE(restoreImagesNow(low));

  // Laid out again once and the images were left out again: no layout on every open of the chapter.
  ImageRestore tried = ready;
  tried.alreadyTried = true;
  EXPECT_FALSE(restoreImagesNow(tried));

  // The page to show is a page number of the old layout (a jump, a link's return): it stays as it is.
  ImageRestore oldPage = ready;
  oldPage.pageFromOldLayout = true;
  EXPECT_FALSE(restoreImagesNow(oldPage));
}
