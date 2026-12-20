#include "BookFusionSyncPolicy.h"

#include <cmath>
#include <cstring>

#include "BookFusionJson.h"

namespace bookfusion {
namespace policy {

namespace {
bool equals(const char* a, const char* b) { return a && b && a[0] != '\0' && std::strcmp(a, b) == 0; }

// Remote CFI equals the position both sides agreed on.
bool remoteIsAgreed(const BookState& state, const api::ReadingPosition& remote) {
  return remote.hasCfi && equals(remote.cfi, state.syncedCfi);
}

// Remote CFI equals our own unsent push (a POST whose result was lost, e.g.
// a reset between the 2xx and the state save).
bool remoteIsOurPending(const BookState& state, const api::ReadingPosition& remote) {
  return remote.hasCfi && state.pending.present && equals(remote.cfi, state.pending.cfi);
}

uint32_t remoteFingerprint(const api::ReadingPosition& remote) {
  return api::cfiFingerprint(remote.hasCfi ? remote.cfi : "");
}

// The remote write is the one remoteUpdatedAt accounts for: same updated_at
// and, when its fingerprint is known, the same CFI text (two writes stamped
// with the same second are told apart).
bool remoteUnchanged(const BookState& state, const api::ReadingPosition& remote) {
  if (state.remoteUpdatedAt[0] == '\0' || !api::sameTimestamp(remote.updatedAt, state.remoteUpdatedAt)) return false;
  return state.remoteCfiHash == 0 || state.remoteCfiHash == remoteFingerprint(remote);
}

void endRefusal(BookState& state) {
  state.refused = false;
  state.refusedLocalCfi[0] = '\0';
}

// Accounts for the remote write (its updated_at and CFI fingerprint) and ends
// any refusal.
void recordRemote(BookState& state, const api::ReadingPosition& remote) {
  if (remote.updatedAt[0] != '\0' &&
      json::copyExact(remote.updatedAt, state.remoteUpdatedAt, sizeof(state.remoteUpdatedAt))) {
    state.remoteCfiHash = remoteFingerprint(remote);
  } else {
    state.remoteUpdatedAt[0] = '\0';
    state.remoteCfiHash = 0;
  }
  endRefusal(state);
}

void setCfi(char* out, const size_t outSize, const char* cfi) {
  if (!api::isValidCfi(cfi) || !json::copyExact(cfi, out, outSize)) out[0] = '\0';
}

double clampFinite(const double value, const double high) {
  if (!std::isfinite(value) || value < 0.0) return 0.0;
  return value > high ? high : value;
}
}  // namespace

bool reconcileEdition(BookState& state, const EditionFingerprint& local) {
  if (state.hasEditionFp && state.editionFp == local) return false;
  if (state.hasEditionFp) {
    // Another local edition (the file was replaced): forget everything that
    // was encoded against the old one.
    state.remoteUpdatedAt[0] = '\0';
    state.remoteCfiHash = 0;
    endRefusal(state);
    state.syncedCfi[0] = '\0';
    state.syncedLocalCfi[0] = '\0';
    state.landPending = false;
    state.pending.clear();
    state.conflict = false;
  }
  state.hasEditionFp = true;
  state.editionFp = local;
  return true;
}

bool autoPullAllowed(const BookState& state, const int64_t nowEpoch) {
  if (state.notFound) return false;
  if (nowEpoch <= 0 || state.lastPullEpoch <= 0 || nowEpoch < state.lastPullEpoch) return true;
  return nowEpoch - state.lastPullEpoch >= kAutoPullMinIntervalSeconds;
}

void notePullStarted(BookState& state, const int64_t nowEpoch) { state.lastPullEpoch = nowEpoch > 0 ? nowEpoch : 0; }

bool notePullDropped(BookState& state) {
  if (state.lastPullEpoch == 0) return false;
  state.lastPullEpoch = 0;
  return true;
}

const char* autoStartName(const AutoStart start) {
  switch (start) {
    case AutoStart::Start:
      return "start";
    case AutoStart::WaitLayout:
      return "wait_layout";
    case AutoStart::WaitMemory:
      return "wait_memory";
  }
  return "?";
}

AutoStart automaticStart(const ReaderMemory& memory) {
  if (memory.foregroundLayout) return AutoStart::WaitLayout;
  if (memory.layoutWantsTick) return memory.layoutPausedForMemory ? AutoStart::WaitMemory : AutoStart::WaitLayout;
  if (memory.internalFree < memory.layoutMinFree) return AutoStart::WaitMemory;
  return AutoStart::Start;
}

uint32_t jobDeadline(const uint32_t nowMs, const uint32_t budgetMs) {
  const uint32_t deadline = nowMs + budgetMs;
  return deadline == 0 ? 1 : deadline;
}

bool restoreImagesNow(const ImageRestore& restore) {
  if (!restore.layoutLacksImages || restore.alreadyTried || restore.pageFromOldLayout) return false;
  if (!restore.imageAdmitted) return false;
  return restore.internalFree >= restore.layoutMinFree && restore.largestBlock >= restore.layoutMinBlock;
}

bool autoPushAllowed(const BookState& state) { return state.pending.present && !state.notFound; }

bool homeResendDue(const HomeResend& resend) {
  if (!resend.homeInFront || resend.homeWasInFront) return false;
  if (resend.deliveryRequested || resend.deliveryRunning) return false;
  if (resend.lastDeliveryMs == 0) return true;
  return resend.nowMs - resend.lastDeliveryMs >= kHomeResendMinMs;
}

bool homeResendWanted(const BookState& state) { return autoPushAllowed(state) && !state.conflict; }

const char* pullActionName(const PullAction action) {
  switch (action) {
    case PullAction::NoRemotePosition:
      return "no_remote_position";
    case PullAction::Unchanged:
      return "unchanged";
    case PullAction::Echo:
      return "echo";
    case PullAction::Decode:
      return "decode";
    case PullAction::NeedsRelink:
      return "needs_relink";
    case PullAction::RetryLater:
      return "retry_later";
  }
  return "unknown";
}

PullAction classifyPull(const BookState& state, const api::ResultKind getKind, const api::ReadingPosition& remote) {
  switch (getKind) {
    case api::ResultKind::Ok:
      break;
    case api::ResultKind::NotFound:
      return PullAction::NoRemotePosition;
    case api::ResultKind::Unauthorized:
      return PullAction::NeedsRelink;
    default:
      return PullAction::RetryLater;
  }
  if (!remote.present) return PullAction::NoRemotePosition;
  // A refused write is decided again: an automatic open refuses it again
  // (no change), a manual sync may offer the percentage prompt.
  if (remoteUnchanged(state, remote) && !state.refused) return PullAction::Unchanged;
  if (remoteIsAgreed(state, remote) || remoteIsOurPending(state, remote)) return PullAction::Echo;
  return PullAction::Decode;
}

const char* remoteChangeActionName(const RemoteChangeAction action) {
  switch (action) {
    case RemoteChangeAction::JumpSilently:
      return "jump";
    case RemoteChangeAction::Prompt:
      return "prompt";
    case RemoteChangeAction::AlreadyThere:
      return "already_there";
    case RemoteChangeAction::PromptPercentage:
      return "prompt_percentage";
    case RemoteChangeAction::RefuseDifferentCopy:
      return "different_copy";
    case RemoteChangeAction::RetryLater:
      return "retry_later";
  }
  return "unknown";
}

RemoteChangeAction decideRemoteChange(const RemoteChangeInputs& in) {
  if (in.decode == DecodeOutcome::Transient) return RemoteChangeAction::RetryLater;
  if (in.decode != DecodeOutcome::Ok || !in.editionPlausible) {
    // Never move automatically into a position we cannot place exactly.
    if (in.trigger == Trigger::Manual && in.remoteHasPercentage) return RemoteChangeAction::PromptPercentage;
    return RemoteChangeAction::RefuseDifferentCopy;
  }
  if (in.targetIsCurrentPage) return RemoteChangeAction::AlreadyThere;
  const bool silent = in.trigger == Trigger::Auto && !in.conflict && in.localUnchangedSinceSync && !in.userTurnedPage &&
                      in.onNewer == OnNewer::Jump;
  return silent ? RemoteChangeAction::JumpSilently : RemoteChangeAction::Prompt;
}

bool localUnchangedSinceSync(const BookState& state, const char* currentLocalCfi, const bool localAtBookStart) {
  if (state.pending.present) return false;
  if (state.syncedCfi[0] != '\0') {
    // An unlanded jump: the page shown is where a restart left the reader, not where the user read.
    return state.landPending || equals(currentLocalCfi, state.syncedCfi) ||
           equals(currentLocalCfi, state.syncedLocalCfi);
  }
  return localAtBookStart;
}

bool localProgressLost(const BookState& state, const char* currentLocalCfi, const bool localAtBookStart,
                       const bool userTurnedPage) {
  if (state.pending.present || state.syncedCfi[0] == '\0' || !localAtBookStart || userTurnedPage) return false;
  return !equals(currentLocalCfi, state.syncedCfi) && !equals(currentLocalCfi, state.syncedLocalCfi);
}

void applyRemoteSeen(BookState& state, const api::ResultKind getKind, const api::ReadingPosition& remote) {
  (void)remote;
  if (getKind == api::ResultKind::Ok) state.notFound = false;
}

void applyEcho(BookState& state, const api::ReadingPosition& remote) {
  recordRemote(state, remote);
  if (remoteIsOurPending(state, remote)) {
    // Our push landed but its result was never recorded: it is the agreed
    // position now.
    setCfi(state.syncedCfi, sizeof(state.syncedCfi), remote.cfi);
    state.syncedLocalCfi[0] = '\0';
    state.landPending = false;
    state.pending.clear();
    state.conflict = false;
  }
}

void applyJump(BookState& state, const api::ReadingPosition& remote, const char* landedLocalCfi) {
  recordRemote(state, remote);
  if (remote.hasCfi) {
    setCfi(state.syncedCfi, sizeof(state.syncedCfi), remote.cfi);
  } else {
    state.syncedCfi[0] = '\0';
  }
  if (landedLocalCfi && !equals(landedLocalCfi, state.syncedCfi)) {
    setCfi(state.syncedLocalCfi, sizeof(state.syncedLocalCfi), landedLocalCfi);
  } else {
    state.syncedLocalCfi[0] = '\0';
  }
  if (landedLocalCfi) state.landPending = false;  // already on that page
  state.pending.clear();
  state.conflict = false;
}

void noteJumpStarted(BookState& state) { state.landPending = true; }

bool noteJumpLanded(BookState& state, const char* landedLocalCfi) {
  bool changed = state.landPending;
  state.landPending = false;
  // A pending push (captured after the jump) or no agreed position: the landing is not the agreed position.
  if (!api::isValidCfi(landedLocalCfi) || state.pending.present || state.syncedCfi[0] == '\0') return changed;
  // The remote CFI itself needs no second copy (capturePosition() compares with both).
  const char* local = equals(landedLocalCfi, state.syncedCfi) ? "" : landedLocalCfi;
  if (std::strcmp(local, state.syncedLocalCfi) != 0) {
    setCfi(state.syncedLocalCfi, sizeof(state.syncedLocalCfi), local);
    changed = true;
  }
  return changed;
}

bool noteJumpStalled(BookState& state) {
  if (state.pending.present || state.syncedCfi[0] == '\0') {
    state.landPending = false;
    return false;
  }
  state.landPending = true;
  return true;
}

bool unlandedJumpBlocksCapture(const BookState& state, const bool userTurnedPage) {
  return state.landPending && !userTurnedPage;
}

void applyStayHere(BookState& state, const api::ReadingPosition& remote) {
  recordRemote(state, remote);
  state.syncedCfi[0] = '\0';
  state.syncedLocalCfi[0] = '\0';
  state.landPending = false;
  state.conflict = false;
}

void applyPercentageJump(BookState& state, const api::ReadingPosition& remote) {
  applyStayHere(state, remote);
  state.pending.clear();
}

bool applyRefuse(BookState& state, const api::ReadingPosition& remote, const char* currentLocalCfi) {
  // Without the page shown now we cannot tell "opened and closed" from "read
  // on": record nothing, so the guard keeps protecting the remote write.
  if (!api::isValidCfi(currentLocalCfi)) return false;
  // Same write refused again: keep the baseline and any push captured since.
  if (state.refused && remoteUnchanged(state, remote)) return false;
  recordRemote(state, remote);
  state.refused = true;
  setCfi(state.refusedLocalCfi, sizeof(state.refusedLocalCfi), currentLocalCfi);
  // Captured before this refusal: it must not overwrite the foreign write unseen.
  state.pending.clear();
  state.conflict = false;
  return true;
}

const char* captureActionName(const CaptureAction action) {
  switch (action) {
    case CaptureAction::Skipped:
      return "skipped";
    case CaptureAction::Unchanged:
      return "unchanged";
    case CaptureAction::AlreadyPending:
      return "already_pending";
    case CaptureAction::ClearedPending:
      return "cleared_pending";
    case CaptureAction::StoredPending:
      return "stored_pending";
  }
  return "unknown";
}

CaptureAction capturePosition(BookState& state, const api::PositionPayload& local, const int64_t nowEpoch) {
  if (!api::isValidCfi(local.cfi) || local.chapterIndex > UINT16_MAX) return CaptureAction::Skipped;
  // Back where the last agreement left us, or where we refused an
  // undecodable remote write: nothing new to push.
  const bool atAgreed = equals(local.cfi, state.syncedCfi) || equals(local.cfi, state.syncedLocalCfi) ||
                        (state.refused && equals(local.cfi, state.refusedLocalCfi));
  if (atAgreed) {
    if (!state.pending.present) return CaptureAction::Unchanged;
    state.pending.clear();
    state.conflict = false;
    return CaptureAction::ClearedPending;
  }
  if (state.pending.present && equals(local.cfi, state.pending.cfi)) return CaptureAction::AlreadyPending;
  PendingPush& pending = state.pending;  // filled in place: no PendingPush temporary on the stack
  pending.present = true;
  pending.chapterIndex = static_cast<uint16_t>(local.chapterIndex);
  pending.pagePositionInBook = clampFinite(local.pagePositionInBook, 1.0);
  pending.percentage = clampFinite(local.percentage, 100.0);
  pending.capturedEpoch = nowEpoch > 0 ? nowEpoch : 0;
  setCfi(pending.cfi, sizeof(pending.cfi), local.cfi);
  return CaptureAction::StoredPending;
}

const char* guardActionName(const GuardAction action) {
  switch (action) {
    case GuardAction::NothingPending:
      return "nothing_pending";
    case GuardAction::Post:
      return "post";
    case GuardAction::Conflict:
      return "conflict";
    case GuardAction::NeedsRelink:
      return "needs_relink";
    case GuardAction::RetryLater:
      return "retry_later";
    case GuardAction::BookGone:
      return "book_gone";
  }
  return "unknown";
}

GuardAction decideGuard(const BookState& state, const api::ResultKind getKind, const api::ReadingPosition& remote,
                        const Trigger trigger) {
  if (!state.pending.present) return GuardAction::NothingPending;
  if (state.notFound && trigger == Trigger::Auto) return GuardAction::BookGone;
  switch (getKind) {
    case api::ResultKind::Ok:
      break;
    case api::ResultKind::NotFound:
      return GuardAction::Post;  // nothing stored remotely (or the id is gone: the POST will say so)
    case api::ResultKind::Unauthorized:
      return GuardAction::NeedsRelink;
    default:
      return GuardAction::RetryLater;
  }
  if (!remote.present) return GuardAction::Post;  // the server holds no position at all
  // remoteUnchanged() also covers a refused write: applyRefuse() dropped every
  // push captured before it, so this one was captured after the user read on.
  if (remoteUnchanged(state, remote) || remoteIsAgreed(state, remote) || remoteIsOurPending(state, remote)) {
    return GuardAction::Post;
  }
  return GuardAction::Conflict;
}

void applyConflict(BookState& state) { state.conflict = true; }

const char* postOutcomeName(const PostOutcome outcome) {
  switch (outcome) {
    case PostOutcome::Synced:
      return "synced";
    case PostOutcome::BookGone:
      return "book_gone";
    case PostOutcome::NeedsRelink:
      return "needs_relink";
    case PostOutcome::RetryLater:
      return "retry_later";
    case PostOutcome::Rejected:
      return "rejected";
  }
  return "unknown";
}

PostOutcome applyPostResult(BookState& state, const api::ResultKind postKind, const api::PostResponse& response,
                            const char* postedCfi) {
  switch (postKind) {
    case api::ResultKind::Ok:
      setCfi(state.syncedCfi, sizeof(state.syncedCfi), postedCfi);
      state.syncedLocalCfi[0] = '\0';
      state.landPending = false;  // the agreed position is this device's own now
      if (response.hasUpdatedAt) {
        if (json::copyExact(response.updatedAt, state.remoteUpdatedAt, sizeof(state.remoteUpdatedAt))) {
          // Only the server's own echoed text is fingerprinted (0 = unknown:
          // compare by updated_at alone).
          state.remoteCfiHash = response.cfiHash;
        } else {
          state.remoteUpdatedAt[0] = '\0';
          state.remoteCfiHash = 0;
        }
      }
      endRefusal(state);  // our write replaced the refused one
      if (state.pending.present && equals(state.pending.cfi, postedCfi)) state.pending.clear();
      state.conflict = false;
      state.notFound = false;
      return PostOutcome::Synced;
    case api::ResultKind::NotFound:
      state.notFound = true;
      return PostOutcome::BookGone;
    case api::ResultKind::Unauthorized:
      return PostOutcome::NeedsRelink;
    case api::ResultKind::Rejected:
      return PostOutcome::Rejected;
    case api::ResultKind::Retryable:
    case api::ResultKind::Network:
    case api::ResultKind::Malformed:
      return PostOutcome::RetryLater;
  }
  return PostOutcome::RetryLater;
}

}  // namespace policy
}  // namespace bookfusion
