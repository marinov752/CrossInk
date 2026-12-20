#pragma once

// The push side of highlight sync (pure): build the operations of one book from its .map (main task),
// scan a fresh search list for adoption and presence (worker), decide what each operation may send, and
// apply the results to the .map (main task).
//
// Order on the worker: search -> scan -> creates -> patches -> deletes (destructive last). A create is sent
// only after a complete list was scanned without finding it (R5: adopt before POST; m8: an incomplete scan
// never leads to a POST); deletes need a complete list too.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "BfhlList.h"
#include "BfhlMap.h"
#include "BfhlTypes.h"

namespace bookfusion {
namespace hl {

inline constexpr size_t kMaxOpsPerBook = 32;
inline constexpr size_t kMaxBodyBytes = 12 * 1024;

enum class OpKind : uint8_t { Create, AdoptDelete, Patch, Delete };
enum class OpResult : uint8_t {
  Pending,          // not run (deadline, no complete list, an earlier failure)
  Created,          // POST 2xx with an id
  Adopted,          // found on BookFusion: no POST
  LostReply,        // POST 2xx without a readable id: the next search adopts it
  Rejected,         // 4xx
  Done,             // PATCH/DELETE 2xx
  Gone,             // 404, or absent from a complete list (a DELETE then waits for a second such list)
  SkippedConflict,  // PATCH: the remote value moved since the base (the reconcile merges)
  SkippedEdited,    // DELETE: edited on BookFusion after the local removal (the edit wins)
  Dropped,          // AdoptDelete: nothing to adopt in a complete list (given up after the second one)
  Failed,           // network error or 5xx
};
const char* opKindName(OpKind kind);
const char* opResultName(OpResult result);

struct Op {
  OpKind kind = OpKind::Create;
  OpResult result = OpResult::Pending;
  uint64_t localFp = 0;
  uint32_t remoteId = 0;  // Patch/Delete: the target. Create/AdoptDelete: the adopted or created id
  uint32_t addedAt = 0;   // Create/AdoptDelete: the added_at sent (AdoptDelete takes only an exact match)
  uint16_t chapter = 0;
  uint32_t start = 0;
  uint32_t end = 0;
  uint64_t quoteHash = 0;
  uint16_t quoteCps = 0;
  bool quoteUnique = false;
  uint32_t expectNote = kUnknown;  // base values (Patch/Delete); AdoptDelete: the note the create sent
  uint32_t expectColour = kUnknown;
  uint32_t sentNote = kUnknown;  // values in the body (kUnknown: the field is not sent)
  uint32_t sentColour = kUnknown;
  uint32_t remoteNote = kUnknown;  // seen in the scan
  uint32_t remoteColour = kUnknown;
  bool present = false;
  bool strong = false;
  uint32_t weakDistance = UINT32_MAX;
  uint32_t bodyOffset = 0;
  uint32_t bodyLength = 0;
  int16_t http = 0;
};

struct BookPush {
  uint64_t bookId = 0;
  std::vector<Op> ops;
  std::string bodies;
  std::vector<uint32_t> claimed;  // sorted ids of entries that hold a remote id
  std::vector<uint8_t> present;   // per claimed id, from the scan
  ListStats list;
  int listHttp = 0;
  long totalCount = -1;
  bool listComplete = false;
  bool scanned = false;
  bool unauthorized = false;
  uint16_t sent = 0;  // requests made for this book (search excluded)
};

// Builds the operations of one book. Marks the Creating entries it sends Sending (the caller commits the
// .map BEFORE starting the job, so a crash after the POST still knows a create may have landed). Creates
// wait until a reconcile with a list checked the edition (kMapFlagEditionChecked, R6). Returns the number
// of operations.
size_t buildPush(Map& map, uint64_t bookId, BookPush& out, size_t maxOps = kMaxOpsPerBook);
// Tests only: the ArduinoJson::Allocator* the request bodies are built with (nullptr: the default one), to
// show that a body that could not be built whole is never sent.
void setPushJsonAllocatorForTest(void* allocator);

// Scans a search list: presence of claimed ids, remote note/colour of patch/delete targets, and adoption
// candidates for creates (strong: same chapter and offsets; weak: same chapter and quote, only when the
// quote is unique in its chapter). Sets listComplete from httpOk, the list and the total-count header
// (listComplete(): the header must name exactly the number of highlights read; -1 = no usable header).
// `stop` (optional) is polled per element: a stopped scan is incomplete (no POST, no DELETE).
void scanList(ListParser& parser, ByteSource& source, BookPush& push, bool httpOk, long totalCount,
              ListParser::StopFn stop = nullptr, void* stopContext = nullptr);

enum class Send : uint8_t { None, Post, Patch, Delete };
// What the operation may send now (sets the result of operations that need no request).
Send decideOp(Op& op, bool listComplete);

// Applies the results to the .map (main task). Returns true when the map changed. `presence`: the scan
// counts as one complete list for the deletion check (false when the reconcile reads the same list, or a
// newer one from the same job: one job never counts twice).
bool applyPush(Map& map, const BookPush& push, bool presence = true);

// Counts by result, for status and log.
struct PushCounts {
  uint16_t created = 0;
  uint16_t adopted = 0;
  uint16_t patched = 0;
  uint16_t deleted = 0;
  uint16_t skipped = 0;
  uint16_t failed = 0;
  uint16_t pending = 0;
  uint16_t rejected = 0;
  // Highlights this push changed on BookFusion or paired there (the "synced · highlights: N" count).
  unsigned changes() const { return static_cast<unsigned>(created) + adopted + patched + deleted; }
};
PushCounts countPush(const BookPush& push);

// How one delivery of a book counts for the automatic backoff (CONC-10: kMaxAutoFailures in a row). Only an
// answer from BookFusion counts (`searchStatus` <= 0 or 401: not counted). Failed: the search failed, an
// operation failed, or (DEV-1) a list that came back incomplete held every operation back, so the delivery
// could do nothing and the next one would do the same.
enum class DeliveryOutcome : uint8_t { NotCounted, Succeeded, Failed };
DeliveryOutcome deliveryOutcome(int searchStatus, const BookPush& push);

// ---- BookFusion is overloaded (B-M4) ---------------------------------------------------------------------
// A 429 (too many requests) or 503 (unavailable) answer ends the book's batch at once: the requests not sent
// stay queued (before, up to kMaxOpsPerBook more requests followed). The job stores a "not before" time and
// automatic syncs wait until then; a manual sync still goes out.
inline constexpr uint32_t kBusyDefaultSeconds = 5 * 60;  // no usable Retry-After
inline constexpr uint32_t kBusyMinSeconds = 30;
inline constexpr uint32_t kBusyMaxSeconds = 30 * 60;  // never held back longer, whatever the header or clock says
inline bool serverBusyStatus(const int status) { return status == 429 || status == 503; }
// Seconds to wait from a Retry-After header given as delay seconds (digits, spaces around them allowed),
// kept within [kBusyMinSeconds, kBusyMaxSeconds]. The HTTP-date form, an absent header (null) or anything
// else gives kBusyDefaultSeconds.
uint32_t retryAfterSeconds(const char* header, size_t length);
// Automatic work waits: `notBefore` (unix seconds, 0: none) is still ahead of `now`, by no more than
// kBusyMaxSeconds. A time further ahead is a clock that was set back, or a damaged value: it does not hold
// anything back. Without a clock (`now` 0) nothing waits on this.
inline bool serverBusyAt(const uint32_t now, const uint32_t notBefore) {
  return now != 0 && notBefore > now && notBefore - now <= kBusyMaxSeconds;
}

// The wait ends early when a later job got an ordinary answer to a highlight search (a manual sync: automatic
// ones wait) and no 429 / 503 with it: BookFusion is answering again. `busySeconds`: what that job stored (0:
// no such answer); `searchStatus`: the last search of one of its books.
inline bool serverBusyOver(const uint32_t busySeconds, const int searchStatus) {
  return busySeconds == 0 && searchStatus >= 200 && searchStatus < 300;
}

}  // namespace hl
}  // namespace bookfusion
