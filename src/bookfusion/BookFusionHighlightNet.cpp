// Worker half of highlight sync: the search download to SD, the list scan and the POST / PATCH /
// DELETE requests of each book's push. Runs on the BFSync task (or the main task on the synchronous
// sleep and Home paths). The book's list file is its only SD access; the map is never touched here.

#include "BookFusionHighlights.h"

#if CROSSINK_BOOKFUSION

#include <Arduino.h>
#include <BfhlList.h>
#include <BookFusionApi.h>
#include <BookFusionAuthApi.h>
#include <HalStorage.h>
#include <Logging.h>
#include <SecureHttpClient.h>

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "BookFusionFileRequestStatus.h"
#include "BookFusionHighlightsIo.h"
#include "util/PluginHttp.h"
#include "util/TaskWatchdog.h"

namespace bookfusion {
namespace hlsync {
namespace {

constexpr const char* TAG = "BFHL";
constexpr uint32_t kSearchTimeoutMs = 10000;
constexpr char kSearchPath[] = "/api/user/highlights/search";
constexpr char kHighlightsPath[] = "/api/user/highlights";

bool ok2xx(const int status) { return status >= 200 && status < 300; }

// B-M4: a 429 or 503 answer: how long BookFusion asks to be left alone (its Retry-After header, when the
// answer came over the job's session; a default otherwise).
void noteBusy(NetWork& work, const int status, const freeink::SecureHttpClient* session) {
  if (!hl::serverBusyStatus(status)) return;
  const std::string* header = session ? session->getUniqueHeader("retry-after") : nullptr;
  const uint32_t seconds = hl::retryAfterSeconds(header ? header->data() : nullptr, header ? header->size() : 0);
  work.busySeconds = std::max(work.busySeconds, seconds);
  LOG_INF(TAG, "BookFusion answered %d: highlight work stops, automatic syncs wait %u s", status,
          static_cast<unsigned>(seconds));
}

uint32_t timeoutFor(const uint32_t deadlineMs, const uint32_t fallback) {
  if (deadlineMs == 0) return fallback;
  const int32_t left = static_cast<int32_t>(deadlineMs - millis());
  return left > 0 ? std::min<uint32_t>(fallback, static_cast<uint32_t>(left)) : 0;
}

// CONC-7: true when a job deadline is set and less than `minimumMs` is left.
bool tooLate(const uint32_t deadlineMs, const uint32_t minimumMs) {
  if (deadlineMs == 0) return false;
  return static_cast<int32_t>(deadlineMs - millis()) < static_cast<int32_t>(minimumMs);
}

struct StopContext {
  const net::AbortFn* stop;
};

bool stopRequested(void* context) {
  const net::AbortFn& stop = *static_cast<StopContext*>(context)->stop;
  return stop && stop();
}

// POST highlights/search {"book_id":N} streamed to the book's list file. Returns the HTTP status, a negative
// bookfusion::filestatus value when the request failed (-1 transport, -11 connect, -12 SD write, -13 oversize,
// -14 incomplete, -15 aborted or out of time), net::kLowMemory or net::kNotSent.
int searchToFile(NetBook& book, freeink::SecureHttpClient* session, const std::string& token, const net::AbortFn& stop,
                 const uint32_t deadlineMs) {
  book.totalCount = -1;
  book.listTooLarge = false;
  if (stop && stop()) return net::kNotSent;
  const uint32_t timeoutMs = timeoutFor(deadlineMs, kSearchTimeoutMs);
  if (timeoutMs == 0) return net::kNotSent;
  if (!net::heapAllowsTls()) return net::kLowMemory;
  std::string url(api::kUrlBufferSize, '\0');
  if (!api::buildUrl(kSearchPath, &url[0], url.size())) return -1;
  url.resize(std::strlen(url.c_str()));
  char body[40];
  snprintf(body, sizeof(body), "{\"book_id\":%" PRIu64 "}", book.bookId);
  pluginhttp::Headers headers;
  headers.reserve(3);
  headers.emplace_back("Accept", api::kAcceptHeader);
  headers.emplace_back("Content-Type", api::kContentType);
  headers.emplace_back("Authorization", bearerHeaderValue(token));
  Storage.mkdir(kDir);
  const std::string path = io::statePath(book.bookId, "lst");
  const int status =
      pluginhttp::requestToFile(session, url, "POST", body, headers, path.c_str(), kMaxListBytes, stop, timeoutMs);
  for (auto& header : headers) std::fill(header.second.begin(), header.second.end(), '\0');
  if (ok2xx(status) && session) {
    const std::string* total = session->getUniqueHeader("total-count");
    // Null when the header is absent or sent twice; anything but one plain number is "unknown" (-1), and an
    // unknown count never makes a list complete (hl::listComplete()).
    if (total) book.totalCount = hl::parseTotalCount(total->data(), total->size());
  }
  if (status == filestatus::kOversize) {
    // The download stopped at kMaxListBytes. There is no second page to ask for: the outcome is logged as such.
    book.listTooLarge = true;
  } else if ((status == filestatus::kTransport || status == filestatus::kIncomplete) && session) {
    // The connection failed before the limit was reached: the reply's own length still tells a list this
    // device cannot take from a lost connection.
    const std::string* length = session->getUniqueHeader("content-length");
    book.listTooLarge = length && hl::replyTooLarge(length->data(), length->size(), kMaxListBytes);
  }
  // After a stop the main task may own SD (sleep, a cancel that timed out): it removes the file itself.
  if (!ok2xx(status) && !(stop && stop())) Storage.remove(path.c_str());
  return status;
}

// Sends one op and records its result. False stops the book (401, a transport failure, the deadline).
bool runOp(NetWork& work, NetBook& book, hl::Op& op, const hl::Send send, freeink::SecureHttpClient* session,
           const std::string& token, const net::AbortFn& stop, const uint32_t deadlineMs, String& reply,
           hl::ListParser& parser) {
  if (tooLate(deadlineMs, kMinOpMs)) return false;  // CONC-7: not started this close to the deadline (Pending)
  char path[48];
  const char* method = "POST";
  if (send == hl::Send::Post) {
    snprintf(path, sizeof(path), "%s", kHighlightsPath);
  } else {
    snprintf(path, sizeof(path), "%s/%" PRIu32, kHighlightsPath, op.remoteId);
    method = send == hl::Send::Patch ? "PATCH" : "DELETE";
  }
  const char* body = op.bodyLength ? book.work.bodies.data() + op.bodyOffset : nullptr;
  reply = "";
  // CONC-2: a POST goes out on a fresh connection. On a kept-alive one the client sends a request again
  // when its reply is lost, and a create that reached BookFusion would land twice.
  if (send == hl::Send::Post && session) session->end();
  const int status = net::send(session, method, path, body, op.bodyLength, token, reply, stop, deadlineMs);
  op.http = static_cast<int16_t>(std::max(-32768, std::min(32767, status)));
  if (status == net::kNotSent) return false;  // op stays Pending
  if (status == net::kLowMemory) {
    work.lowMemory = true;
    return false;
  }
  ++book.work.sent;
  if (status == 401) {
    work.unauthorized = true;
    op.result = hl::OpResult::Failed;
    return false;
  }
  if (hl::serverBusyStatus(status)) {
    // B-M4: overloaded: not one more request of this job (the rest stays queued for a later sync).
    noteBusy(work, status, session);
    op.result = hl::OpResult::Failed;
    return false;
  }
  if (status < 0 || status >= 500 || status == 429 || status == 408) {
    op.result = hl::OpResult::Failed;
    return status >= 0;  // a transport failure ends this book's run
  }
  if (send == hl::Send::Post) {
    if (ok2xx(status)) {
      const uint32_t id = parser.parseCreatedId(reply.c_str(), reply.length());
      op.result = id ? hl::OpResult::Created : hl::OpResult::LostReply;
      if (id) op.remoteId = id;
    } else {
      op.result = hl::OpResult::Rejected;
    }
    return true;
  }
  if (ok2xx(status)) {
    op.result = hl::OpResult::Done;
  } else if (status == 404) {
    op.result = hl::OpResult::Gone;
  } else {
    op.result = hl::OpResult::Rejected;
  }
  return true;
}

void runPush(NetWork& work, NetBook& book, freeink::SecureHttpClient* session, const std::string& token,
             const net::AbortFn& stop, const uint32_t deadlineMs) {
  book.searchStatus = searchToFile(book, session, token, stop, deadlineMs);
  if (book.searchStatus == 401) work.unauthorized = true;
  if (book.searchStatus == net::kLowMemory) work.lowMemory = true;
  noteBusy(work, book.searchStatus, session);
  if (!ok2xx(book.searchStatus)) return;  // no ops without a list (creates need adoption, deletes evidence)
  hl::ListParser parser;
  if (!parser.begin()) {
    work.lowMemory = true;
    return;
  }
  {
    io::FileSource source;
    if (stop && stop()) return;
    if (!source.open(io::statePath(book.bookId, "lst"))) return;
    StopContext stopContext{&stop};
    hl::scanList(parser, source, book.work, true, book.totalCount, &stopRequested, &stopContext);
    source.close();
  }
  resetTaskWatchdogIfSubscribed();
  String reply;
  for (hl::Op& op : book.work.ops) {
    if (stop && stop()) break;
    const hl::Send send = hl::decideOp(op, book.work.listComplete);
    if (send == hl::Send::None) continue;
    const bool more = runOp(work, book, op, send, session, token, stop, deadlineMs, reply, parser);
    resetTaskWatchdogIfSubscribed();
    if (!more) break;
  }
  book.listSaved = book.work.sent == 0;  // the list still shows BookFusion as it is
}

}  // namespace

void runNet(NetWork& work, freeink::SecureHttpClient* session, const std::string& token, const net::AbortFn& stop,
            const uint32_t deadlineMs) {
  for (uint8_t i = 0; i < work.count && i < kMaxNetBooks; ++i) {
    NetBook& book = work.books[i];
    if (work.unauthorized || work.lowMemory || work.busySeconds != 0 || (stop && stop())) break;
    // CONC-7: highlight work needs a search, a scan and its requests: not started this close to a deadline
    // (the sleep delivery), so its writes never race the end of the job.
    if (tooLate(deadlineMs, kMinHighlightMs)) {
      book.searchStatus = net::kNotSent;
      break;
    }
    if (book.push) runPush(work, book, session, token, stop, deadlineMs);
    if (book.keepList && !book.listSaved && !work.unauthorized && !work.lowMemory && work.busySeconds == 0) {
      // The reconcile needs BookFusion as it is after the ops: search again when something was sent.
      book.searchStatus = searchToFile(book, session, token, stop, deadlineMs);
      if (book.searchStatus == 401) work.unauthorized = true;
      if (book.searchStatus == net::kLowMemory) work.lowMemory = true;
      noteBusy(work, book.searchStatus, session);
      book.listSaved = ok2xx(book.searchStatus);
    }
    if (!book.keepList && !(stop && stop())) Storage.remove(io::statePath(book.bookId, "lst").c_str());
    resetTaskWatchdogIfSubscribed();
  }
}

}  // namespace hlsync
}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
