#!/usr/bin/env python3
"""HTTPS stand-in for www.bookfusion.com used by the simulator scenarios.

  mock_bookfusion.py --routes ROUTES.json --log REQUESTS.jsonl --cert CERT.pem --key KEY.pem [--port 443]

Runs inside the scenario's network namespace (see netns_run.py), where
/etc/hosts points www.bookfusion.com at 127.0.0.1 and there is no other
network, so no request can reach the real server.

routes.json:
  {"unmatched": "fail",          # "fail": drop the connection (a transport error); or an HTTP status
   "routes": [
     {"id": "pull",               # name used in the request log
      "method": "GET",
      "url": "https://www.bookfusion.com/api/user/books/101/reading_position",
      "request_headers": {"Authorization": "Bearer test-token"},   # all must match (names case-insensitive)
      "status": 200, "body": {...} | "text", "body_file": "file.json", "headers": {"k": "v"},
      "responses": [{...}, {...}],  # optional sequence (status/body/body_file/headers/delay_ms per entry);
                                    # the n-th matching call gets responses[min(n, len - 1)]
      "delay_ms": 0,
      "position_store": "book101"}  # optional, see below
  ]}
Routes are tried in order; the first match answers.

Stateful reading positions ("position_store": NAME on a GET and a POST route):
a 2xx answer to a POST stores its JSON body plus the "updated_at" of that
answer under NAME; a later GET route with the same NAME then answers 200 with
the stored position instead of its own status/body (last write wins, like the
real server). Before any POST, the GET answers as configured.

Highlight store (stage 2). Requests under /api/user/highlights that no route
matches are answered by a small in-memory store, empty unless routes.json seeds it:
  "highlights": {"101": [{"id": 7, "chapter_index": 2, "start_offset": 10, "end_offset": 19,
                          "quote_text": "...", "quote_prefix": "...", "quote_suffix": "...",
                          "note": "...", "color": "#ffff33", "added_at": "...", "updated_at": "..."}]},
  "highlight_faults": {"search_status": 500,          # answer every search with this status
                       "total_count": 99,             # total-count header instead of the real count
                       "no_total_count": true,        # no total-count header at all
                       "create_status": 422,          # answer every create with this status
                       "drop_reply_after_commit": true,   # store a create, then drop the connection
                       "search_cut_after": 30,        # send only this many bytes of a search body, then close
                       "search_pad_bytes": 7000000},  # append this many spaces to a search body (still JSON)
  "highlight_dump": "highlights.json",                # store written here (next to the log) after each change
  "highlight_next_id": 900001                         # id of the next create (a later run continues a dump)
  POST /api/user/highlights/search {"book_id": N}  -> 200, top-level array, header total-count
  POST /api/user/highlights {book_id, quote_text, chapter_index, start_offset, end_offset, ...} -> 201 + item
  PATCH /api/user/highlights/{id} {note?, color?}  -> 200 + item ("" clears), 404 when unknown
  DELETE /api/user/highlights/{id}                 -> 204, 404 when unknown
A request without "Authorization: Bearer test-token" gets 401. Bodies are logged like any request.

Every request is appended to the log as one JSON line: time, method, url,
headers (the Authorization value is replaced by "<redacted>"), body text and
its JSON (when it parses), the matched route id (null when unmatched) and the
status sent (null when the connection was dropped).
"""
import argparse
import http.server
import json
import os
import re
import ssl
import sys
import threading
import time

LOCK = threading.Lock()


class State:
    routes = []
    unmatched = "fail"
    log_path = None
    routes_dir = "."
    counts = {}
    positions = {}
    highlights = {}
    hl_faults = {}
    hl_next_id = 900001
    hl_dump = None


HL_PREFIX = "/api/user/highlights"
HL_TOKEN = "Bearer test-token"


def iso_now():
    return time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime())


def dump_highlights():
    if not State.hl_dump:
        return
    with open(State.hl_dump, "w", encoding="utf-8") as f:
        json.dump({"highlights": State.highlights, "next_id": State.hl_next_id}, f, sort_keys=True, indent=1)


def find_highlight(hid):
    for book, items in State.highlights.items():
        for item in items:
            if item.get("id") == hid:
                return book, item
    return None, None


def highlight_answer(method, path, headers, parsed):
    """(route id, status, body, extra headers) for the built-in highlight store, or None when the path is
    not a highlight path. Status "drop" closes the connection after the change was made."""
    path = path.split("?", 1)[0]
    if not path.startswith(HL_PREFIX):
        return None
    if headers.get("Authorization") != HL_TOKEN:
        return ("hl_unauthorized", 401, {"error": "unauthorized"}, {})
    faults = State.hl_faults
    with LOCK:
        if method == "POST" and path == HL_PREFIX + "/search":
            if faults.get("search_status"):
                return ("hl_search", int(faults["search_status"]), {"error": "fault"}, {})
            book = str(parsed.get("book_id")) if isinstance(parsed, dict) else ""
            items = [dict(i) for i in State.highlights.get(book, [])]
            total = faults.get("total_count", len(items))
            if faults.get("no_total_count"):
                return ("hl_search", 200, items, {"current-page": "1"})
            return ("hl_search", 200, items, {"total-count": str(total), "current-page": "1"})
        if method == "POST" and path == HL_PREFIX:
            if faults.get("create_status"):
                return ("hl_create", int(faults["create_status"]), {"error": "fault"}, {})
            need = ("book_id", "quote_text", "chapter_index", "start_offset", "end_offset")
            if not isinstance(parsed, dict) or any(k not in parsed for k in need):
                return ("hl_create", 422, {"error": "missing fields"}, {})
            item = {k: parsed[k] for k in ("book_id", "chapter_index", "start_offset", "end_offset", "quote_text")}
            for k in ("quote_prefix", "quote_suffix", "color", "chapter_title"):
                if parsed.get(k) is not None:
                    item[k] = parsed[k]
            if parsed.get("note"):
                item["note"] = parsed["note"]
            item["id"] = State.hl_next_id
            State.hl_next_id += 1
            item["added_at"] = parsed.get("added_at") or iso_now()
            item["updated_at"] = iso_now()
            State.highlights.setdefault(str(parsed["book_id"]), []).append(item)
            dump_highlights()
            if faults.get("drop_reply_after_commit"):
                return ("hl_create", "drop", None, {})
            return ("hl_create", 201, item, {})
        match = re.match(r"^%s/(\d+)$" % re.escape(HL_PREFIX), path)
        if match and method in ("PATCH", "DELETE"):
            book, item = find_highlight(int(match.group(1)))
            rid = "hl_patch" if method == "PATCH" else "hl_delete"
            if item is None:
                return (rid, 404, {"error": "not found"}, {})
            if method == "DELETE":
                State.highlights[book].remove(item)
                dump_highlights()
                return (rid, 204, "", {})
            if not isinstance(parsed, dict):
                return (rid, 422, {"error": "body"}, {})
            if "note" in parsed:
                if parsed["note"]:
                    item["note"] = parsed["note"]
                else:
                    item.pop("note", None)
            if "color" in parsed:
                item["color"] = parsed["color"]
            item["updated_at"] = iso_now()
            dump_highlights()
            return (rid, 200, item, {})
    return ("hl_unknown", 404, {"error": "unknown highlight route"}, {})


def redacted_headers(headers):
    out = {}
    for name, value in headers.items():
        out[name] = "<redacted>" if name.lower() == "authorization" else value
    return out


def header_matches(headers, expected):
    for name, value in (expected or {}).items():
        actual = headers.get(name)
        if actual is None or actual != value:
            return False
    return True


def log_request(entry):
    with LOCK:
        with open(State.log_path, "a", encoding="utf-8") as f:
            f.write(json.dumps(entry, sort_keys=True) + "\n")
            f.flush()
            os.fsync(f.fileno())


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "MockBookFusion/1"

    def log_message(self, fmt, *args):  # keep stderr quiet; the JSONL log is the record
        pass

    def read_body(self):
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            chunks = []
            while True:
                size = int(self.rfile.readline().strip() or b"0", 16)
                if size == 0:
                    self.rfile.readline()
                    break
                chunks.append(self.rfile.read(size))
                self.rfile.readline()
            return b"".join(chunks)
        length = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(length) if length > 0 else b""

    def handle_any(self):
        body = self.read_body()
        host = self.headers.get("Host", "www.bookfusion.com").split(":")[0]
        url = "https://%s%s" % (host, self.path)
        text = body.decode("utf-8", "replace")
        try:
            parsed = json.loads(text) if text else None
        except ValueError:
            parsed = None
        entry = {
            "t": round(time.time(), 3),
            "method": self.command,
            "url": url,
            "path": self.path,
            "headers": redacted_headers(self.headers),
            "authorization_present": self.headers.get("Authorization") is not None,
            "body": text,
            "json": parsed,
            "route": None,
            "status": None,
        }
        route = None
        for candidate in State.routes:
            if candidate.get("method", "GET").upper() != self.command.upper():
                continue
            if candidate.get("url") != url:
                continue
            if not header_matches(self.headers, candidate.get("request_headers")):
                continue
            route = candidate
            break
        builtin = highlight_answer(self.command.upper(), self.path, self.headers, parsed) if route is None else None
        if builtin is not None:
            rid, status, data, extra = builtin
            with LOCK:
                n = State.counts.get(rid, 0)
                State.counts[rid] = n + 1
            entry["route"] = rid
            entry["call"] = n
            if status == "drop":
                entry["status"] = None
                entry["dropped_after_commit"] = True
                log_request(entry)
                self.close_connection = True
                try:
                    self.connection.shutdown(2)
                except OSError:
                    pass
                return
            payload = (data if isinstance(data, str) else json.dumps(data)).encode("utf-8")
            cut = None
            if rid == "hl_search" and status == 200:
                payload += b" " * int(State.hl_faults.get("search_pad_bytes") or 0)
                cut = State.hl_faults.get("search_cut_after")
            entry["status"] = status
            if cut is not None:
                entry["body_cut_after"] = int(cut)
            log_request(entry)
            self.send_response(status)
            headers = {"Content-Type": "application/json; charset=utf-8"}
            headers.update(extra)
            for name, value in headers.items():
                self.send_header(name, value)
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            if cut is not None:
                # The headers promise the whole body; the connection ends after its first bytes.
                self.wfile.write(payload[:int(cut)])
                self.wfile.flush()
                self.close_connection = True
                try:
                    self.connection.shutdown(2)
                except OSError:
                    pass
                return
            if payload:
                self.wfile.write(payload)
            self.wfile.flush()
            return
        if route is None:
            if State.unmatched == "fail":
                log_request(entry)
                self.close_connection = True
                try:
                    self.connection.shutdown(2)
                except OSError:
                    pass
                return
            response = {"status": int(State.unmatched), "body": {"error": "unmatched"}}
        else:
            rid = route.get("id") or url
            with LOCK:
                n = State.counts.get(rid, 0)
                State.counts[rid] = n + 1
            seq = route.get("responses")
            response = seq[min(n, len(seq) - 1)] if seq else route
            entry["route"] = rid
            entry["call"] = n
            store = route.get("position_store")
            if store and self.command == "GET":
                with LOCK:
                    stored = State.positions.get(store)
                if stored is not None:
                    response = {"status": 200, "body": stored}
                    entry["from_position_store"] = True
        delay = response.get("delay_ms", 0)
        if delay:
            time.sleep(delay / 1000.0)
        status = int(response.get("status", 200))
        if response.get("body_file"):
            with open(os.path.join(State.routes_dir, response["body_file"]), "rb") as f:
                payload = f.read()
        else:
            data = response.get("body", "")
            payload = (data if isinstance(data, str) else json.dumps(data)).encode("utf-8")
        store = route.get("position_store") if route else None
        if store and self.command == "POST" and 200 <= status < 300 and isinstance(parsed, dict):
            stored = dict(parsed)
            try:
                answer = json.loads(payload.decode("utf-8") or "{}")
            except ValueError:
                answer = {}
            if isinstance(answer, dict) and answer.get("updated_at"):
                stored["updated_at"] = answer["updated_at"]
            with LOCK:
                State.positions[store] = stored
        entry["status"] = status
        log_request(entry)
        self.send_response(status)
        headers = {"Content-Type": "application/json; charset=utf-8"}
        headers.update(response.get("headers") or {})
        for name, value in headers.items():
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()

    do_GET = handle_any
    do_POST = handle_any
    do_PUT = handle_any
    do_PATCH = handle_any
    do_DELETE = handle_any


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--routes", required=True)
    ap.add_argument("--log", required=True)
    ap.add_argument("--cert", required=True)
    ap.add_argument("--key", required=True)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=443)
    args = ap.parse_args()
    with open(args.routes, encoding="utf-8") as f:
        spec = json.load(f)
    State.routes = spec.get("routes", [])
    State.unmatched = spec.get("unmatched", "fail")
    State.log_path = args.log
    State.routes_dir = os.path.dirname(os.path.abspath(args.routes))
    State.highlights = {str(k): list(v) for k, v in (spec.get("highlights") or {}).items()}
    State.hl_faults = spec.get("highlight_faults") or {}
    State.hl_next_id = int(spec.get("highlight_next_id", State.hl_next_id))
    if spec.get("highlight_dump"):
        State.hl_dump = os.path.join(os.path.dirname(os.path.abspath(args.log)), spec["highlight_dump"])
        dump_highlights()
    open(args.log, "a").close()

    httpd = http.server.ThreadingHTTPServer((args.host, args.port), Handler)
    httpd.daemon_threads = True
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(args.cert, args.key)
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    print("mock_bookfusion listening on %s:%d" % (args.host, args.port), flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
