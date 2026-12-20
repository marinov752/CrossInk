#pragma once

// CrossInk BookFusion fork: why a response streamed to a file on SD failed
// (pluginhttp::requestToFile, used for the BookFusion highlight list).
// Upstream returns -1 for every failure, so sync.log could not tell a lost
// connection from a full SD card or a list over the size limit. BookFusion
// builds return one of these instead; every one is negative, so callers that
// only test for a 2xx status (the plugin code) behave as before.
//
// -2 and -3 are taken (bookfusion::net::kLowMemory, kNotSent).
// Standalone (no Arduino headers) so the native tests can use it.
namespace bookfusion {
namespace filestatus {

inline constexpr int kTransport = -1;    // request rejected before sending, or the connection failed mid-request
inline constexpr int kConnect = -11;     // no connection (DNS, TCP or TLS)
inline constexpr int kSdWrite = -12;     // the SD card refused the file or a write
inline constexpr int kOversize = -13;    // the response is larger than the caller allows
inline constexpr int kIncomplete = -14;  // the connection ended before the whole response arrived
inline constexpr int kAborted = -15;     // stopped by the caller (cancel, sleep) or the 60 s request limit

struct Outcome {
  bool connected = false;   // a connection was opened
  bool fileOpened = false;  // the destination file was opened
  bool sdWriteFailed = false;
  bool oversize = false;
  bool aborted = false;   // the abort callback asked to stop
  int status = -1;        // what the HTTP client returned
  bool complete = false;  // the whole response body arrived
};

// The value requestToFile returns: the HTTP status of a complete response, else the most specific failure.
// A local cause (SD, size limit, abort) wins over the transport error it makes the client report. A response
// that arrived whole and was written is returned as it was before, also when the caller asked to stop just
// after its last byte.
constexpr int classify(const Outcome& outcome) {
  if (!outcome.connected) return outcome.aborted ? kAborted : kConnect;
  if (!outcome.fileOpened || outcome.sdWriteFailed) return kSdWrite;
  if (outcome.oversize) return kOversize;
  if (outcome.status >= 0 && outcome.complete) return outcome.status;
  if (outcome.aborted) return kAborted;
  if (outcome.status < 0) return kTransport;
  return kIncomplete;
}

// A short word for the firmware log.
constexpr const char* name(const int code) {
  switch (code) {
    case kTransport:
      return "transport";
    case kConnect:
      return "connect";
    case kSdWrite:
      return "sd_write";
    case kOversize:
      return "oversize";
    case kIncomplete:
      return "incomplete";
    case kAborted:
      return "aborted";
    default:
      return code < 0 ? "failed" : "http";
  }
}

}  // namespace filestatus
}  // namespace bookfusion
