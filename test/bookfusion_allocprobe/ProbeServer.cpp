// Mock BookFusion API for the allocation probe, in process (no socket, no host): pluginhttp::request and
// pluginhttp::requestToFile answer the routes the sync code uses. The server's own work runs muted; what
// the firmware's pluginhttp does with the caller's memory (the escaped URL, the session's request and
// reply headers, the geometric growth of the reply String) is reproduced unmuted, so it is recorded
// where the device allocates it.

#include "ProbeServer.h"

#include <AllocProbe.h>
#include <ArduinoJson.h>
#include <HalStorage.h>
#include <SecureHttpClient.h>
#include <lwip/sys.h>
#include <util/PluginHttp.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace probeserver {

State& state() {
  static State s;
  return s;
}

namespace {

constexpr char kBase[] = "https://www.bookfusion.com";

std::string pathOf(const std::string& url) {
  if (url.rfind(kBase, 0) == 0) return url.substr(std::strlen(kBase));
  return url;
}

void itemJson(const Highlight& h, JsonObject o) {
  o["id"] = h.id;
  o["book_id"] = h.bookId;
  o["user_id"] = 424242;
  o["chapter_index"] = h.chapter;
  o["chapter_title"] = h.chapterTitle;
  o["start_offset"] = h.start;
  o["end_offset"] = h.end;
  o["quote_text"] = h.quote;
  o["quote_prefix"] = h.prefix;
  o["quote_suffix"] = h.suffix;
  if (h.note.empty())
    o["note"] = nullptr;
  else
    o["note"] = h.note;
  o["color"] = h.color;
  o["added_at"] = h.addedAt;
  o["updated_at"] = h.updatedAt;
  o["created_at"] = h.addedAt;
  o["start_x"] = nullptr;
  o["page_number"] = nullptr;
}

std::string listJson(const uint64_t bookId) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (const Highlight& h : state().highlights)
    if (h.bookId == bookId) itemJson(h, arr.add<JsonObject>());
  std::string out;
  serializeJson(doc, out);
  return out;
}

int handle(const std::string& method, const std::string& path, const std::string& body, std::string& reply,
           long& totalCount) {
  State& s = state();
  totalCount = -1;
  s.requests.push_back(method + " " + path);
  if (method == "GET" && path.find("/reading_position") != std::string::npos) {
    reply = R"json({"chapter_index":2,"page_position_in_book":0.21,"percentage":21.4,)json"
            R"json("cfi":"epubcfi(/6/6!/4/2/1:0)","updated_at":"2026-12-18T09:15:00.000Z"})json";
    return 200;
  }
  if (method == "POST" && path.find("/reading_position") != std::string::npos) {
    reply = R"json({"updated_at":"2026-12-19T10:00:00.000Z"})json";
    return 200;
  }
  if (method == "POST" && path == "/api/user/highlights/search") {
    JsonDocument in;
    deserializeJson(in, body);
    const uint64_t bookId = in["book_id"] | 0ULL;
    reply = listJson(bookId);
    long n = 0;
    for (const Highlight& h : s.highlights) n += h.bookId == bookId;
    totalCount = n;
    return 200;
  }
  if (method == "POST" && path == "/api/user/highlights") {
    JsonDocument in;
    if (deserializeJson(in, body) != DeserializationError::Ok) return 422;
    Highlight h;
    h.id = s.nextId++;
    h.bookId = in["book_id"] | 0ULL;
    h.chapter = in["chapter_index"] | 0;
    h.start = in["start_offset"] | 0;
    h.end = in["end_offset"] | 0;
    h.quote = in["quote_text"] | "";
    h.prefix = in["quote_prefix"] | "";
    h.suffix = in["quote_suffix"] | "";
    h.note = in["note"] | "";
    h.color = in["color"] | "#ffff33";
    h.chapterTitle = in["chapter_title"] | "";
    h.addedAt = in["added_at"] | "2026-12-19T10:00:00.000Z";
    h.updatedAt = "2026-12-19T10:00:01.000Z";
    s.highlights.push_back(h);
    JsonDocument out;
    itemJson(h, out.to<JsonObject>());
    serializeJson(out, reply);
    return 201;
  }
  if ((method == "PATCH" || method == "DELETE") && path.rfind("/api/user/highlights/", 0) == 0) {
    const uint32_t id =
        static_cast<uint32_t>(std::strtoul(path.c_str() + std::strlen("/api/user/highlights/"), nullptr, 10));
    auto it = std::find_if(s.highlights.begin(), s.highlights.end(), [&](const Highlight& h) { return h.id == id; });
    if (it == s.highlights.end()) return 404;
    if (method == "DELETE") {
      s.highlights.erase(it);
      reply.clear();
      return 204;
    }
    JsonDocument in;
    deserializeJson(in, body);
    if (in["note"].is<const char*>()) it->note = in["note"].as<const char*>();
    if (in["color"].is<const char*>()) it->color = in["color"].as<const char*>();
    it->updatedAt = "2026-12-19T10:00:02.000Z";
    JsonDocument out;
    itemJson(*it, out.to<JsonObject>());
    serializeJson(out, reply);
    return 200;
  }
  return 404;
}

// What SecureHttpClient::begin()/addHeader() and the reply parser keep in the session object: one line per
// request header, the reply headers (replaced by each response). Without a session the firmware uses a
// client on the stack, freed on return (`tmp` below).
void requestSide(freeink::SecureHttpClient& http, const pluginhttp::Headers& headers) {
  http.requestHeaders.clear();
  for (const auto& h : headers) {
    std::string line;
    line.reserve(h.first.size() + h.second.size() + 4);
    line.append(h.first).append(": ").append(h.second).append("\r\n");
    http.requestHeaders.push_back(std::move(line));
  }
  http.host = "www.bookfusion.com";
  http.connected = true;
}

void replySide(freeink::SecureHttpClient& http, const long totalCount, const size_t length) {
  http.replyHeaders.clear();
  http.replyHeaders.emplace_back("content-type", "application/json; charset=utf-8");
  http.replyHeaders.emplace_back("content-length", std::to_string(length));
  http.replyHeaders.emplace_back("cache-control", "max-age=0, private, must-revalidate");
  http.replyHeaders.emplace_back("x-request-id", "0f0e0d0c-0b0a-0908-0706-050403020100");
  http.replyHeaders.emplace_back("etag", "W/\"0123456789abcdef0123456789abcdef\"");
  http.hasTotal = totalCount >= 0;
  if (totalCount >= 0) http.totalCount = std::to_string(totalCount);
}

}  // namespace
}  // namespace probeserver

namespace pluginhttp {

int request(freeink::SecureHttpClient* session, const std::string& url, const std::string& method,
            const std::string& body, const Headers& headers, String& out, const size_t maxResponse, Headers*,
            const std::function<bool()>& shouldAbort, uint32_t) {
  if (shouldAbort && shouldAbort()) return -1;
  sys_thread_sem_get();  // the socket calls of LwIP's netconn API (LWIP_NETCONN_THREAD_SEM_GET)
  std::string escapedUrl;
  escapedUrl.reserve(url.size());
  escapedUrl.append(url);
  freeink::SecureHttpClient tmp;
  freeink::SecureHttpClient& http = session ? *session : tmp;
  probeserver::requestSide(http, headers);
  std::string reply;
  long totalCount = -1;
  int status = 0;
  {
    PROBE_MUTE;
    status = probeserver::handle(method, probeserver::pathOf(escapedUrl), body, reply, totalCount);
  }
  probeserver::replySide(http, totalCount, reply.size());
  out.remove(0);
  size_t reserved = 0;
  // Records of at most 2 KB (max_fragment_length), as the X4 Pro asks for.
  for (size_t at = 0; at < reply.size(); at += 2048) {
    const size_t len = std::min<size_t>(2048, reply.size() - at);
    if (len > maxResponse - out.length()) return -1;
    const size_t needed = out.length() + len;
    if (needed > reserved) reserved = std::min(maxResponse, std::max(needed, reserved * 2));
    if (!out.reserve(reserved) || !out.concat(reply.data() + at, len)) return -1;
  }
  {
    PROBE_MUTE;
    std::string().swap(reply);
  }
  return status;
}

int requestToFile(freeink::SecureHttpClient* session, const std::string& url, const std::string& method,
                  const std::string& body, const Headers& headers, const char* destPath, const size_t maxResponse,
                  const std::function<bool()>& shouldAbort, uint32_t) {
  if (shouldAbort && shouldAbort()) return -1;
  sys_thread_sem_get();  // the socket calls of LwIP's netconn API (LWIP_NETCONN_THREAD_SEM_GET)
  std::string escapedUrl;
  escapedUrl.reserve(url.size());
  escapedUrl.append(url);
  freeink::SecureHttpClient tmp;
  freeink::SecureHttpClient& http = session ? *session : tmp;
  probeserver::requestSide(http, headers);
  std::string reply;
  long totalCount = -1;
  int status = 0;
  {
    PROBE_MUTE;
    status = probeserver::handle(method, probeserver::pathOf(escapedUrl), body, reply, totalCount);
  }
  probeserver::replySide(http, totalCount, reply.size());
  if (reply.size() > maxResponse) return -1;
  HalFile file;
  if (!Storage.openFileForWrite("PHTP", destPath, file)) return -1;
  for (size_t at = 0; at < reply.size(); at += 2048) {
    const size_t len = std::min<size_t>(2048, reply.size() - at);
    file.write(reinterpret_cast<const uint8_t*>(reply.data() + at), len);
  }
  file.close();
  {
    PROBE_MUTE;
    std::string().swap(reply);
  }
  return status;
}

}  // namespace pluginhttp
