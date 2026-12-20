#!/usr/bin/env python3
"""Shared helpers for the BookFusion simulator scenarios (fixtures, runner, log parsing).

Fixture files use the firmware's own formats:
  - /.crosspoint/bookfusion.json: BookFusionStore::toJson (cfgVersion 2); the token is obfuscated
    exactly like lib/Serialization/ObfuscationUtils (prefix "CPV1", FNV-1a checksum over the
    hardware key + plaintext, XOR with the key, base64). The simulator's hardware key is the fake
    MAC DE:AD:BE:EF:00:01 (simulator src/esp_mac.h). Scenario 2 checks that the firmware's own
    sign-in writes the same token_obf for the same token.
  - /.crosspoint/wifi.json: WifiCredentialStore::toJson.
  - /.crosspoint/state.json: CrossPointState (openEpubPath + lastSleepFromReader = boot into the
    reader, which is how a wake from deep sleep reopens the book).
  - <book>.meta.json: the Plugin Hub sidecar ({"bookfusion_id": "..."}).
"""
import base64
import glob
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SIM_BIN = os.environ.get("BF_E2E_SIM_BIN", os.path.join(REPO, ".pio", "build", "x4-pro-simulator", "program"))
WORK = os.environ.get("BF_E2E_WORK", os.path.expanduser("~/sim-e2e"))

SIM_MAC = bytes([0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01])
TOKEN = "test-token"
BOOK_ID = 101
ACCOUNT_ID = 4242
USERNAME = "e2e-reader"
WIFI_SSID = "Simulator WiFi (fake)"
BOOK_PATH = "/books/fixture.epub"
BASE = "https://www.bookfusion.com"
AUTH_HEADERS = {"Authorization": "Bearer " + TOKEN, "Accept": "application/json; api_version=10"}


def fnv1a(data, h=2166136261):
    for b in data:
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def obfuscate(plaintext):
    """ObfuscationUtils::obfuscateToBase64 with the simulator's hardware key."""
    raw = plaintext.encode("utf-8")
    payload = b"CPV1" + struct.pack("<I", fnv1a(SIM_MAC + raw)) + raw
    xored = bytes(b ^ SIM_MAC[i % len(SIM_MAC)] for i, b in enumerate(payload))
    return base64.b64encode(xored).decode("ascii")


def store_json(open_sync=0, close_sync=0, needs_relink=False, signed_in=True):
    doc = {"cfgVersion": 2}
    if signed_in:
        doc["token_obf"] = obfuscate(TOKEN)
    doc.update({
        "clientId": "koreader",
        "accountId": ACCOUNT_ID if signed_in else 0,
        "username": USERNAME if signed_in else "",
        "openSync": open_sync,
        "closeSync": close_sync,
        "syncHighlights": True,
        "needsRelink": needs_relink,
        "lastStatus": "",
        "lastStatusEpoch": 0,
        "wifiFailEpoch": 0,
    })
    return doc


def write_json(path, doc):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=2)
        f.write("\n")


def fixture_epub():
    path = os.path.join(WORK, "fixture.epub")
    if not os.path.exists(path):
        os.makedirs(WORK, exist_ok=True)
        subprocess.run([sys.executable, os.path.join(HERE, "make_fixture_epub.py"), path], check=True)
    return path


def fixture_image_epub():
    """The stage-1 book with a PNG on the title page and in chapter 1 (s22), rebuilt every run (deterministic)."""
    path = os.path.join(WORK, "fixture-images.epub")
    os.makedirs(WORK, exist_ok=True)
    subprocess.run([sys.executable, os.path.join(HERE, "make_fixture_epub.py"), path, "--images"], check=True)
    return path


def fixture_hl_epub():
    """The stage-2 book (style/script inside <body>, Cyrillic, an entity), rebuilt every run (deterministic)."""
    path = os.path.join(WORK, "fixture-hl.epub")
    os.makedirs(WORK, exist_ok=True)
    subprocess.run([sys.executable, os.path.join(HERE, "make_fixture_hl_epub.py"), path], check=True)
    return path


def make_sd(name, store=None, sidecar=True, open_book=False, settings=None, book_state=None, wifi=True, epub=None):
    """Fresh SD folder for one scenario run: WORK/<name>/sd. Returns the scenario directory. `epub`: the
    book copied to BOOK_PATH (default: the stage-1 fixture)."""
    base = os.path.join(WORK, name)
    if os.path.exists(base):
        shutil.rmtree(base)
    sd = os.path.join(base, "sd")
    os.makedirs(os.path.join(sd, "books"))
    os.makedirs(os.path.join(sd, ".crosspoint"))
    os.makedirs(os.path.join(base, "shots"))
    shutil.copy(epub or fixture_epub(), sd + BOOK_PATH)
    if sidecar:
        write_json(sd + BOOK_PATH + ".meta.json", {"bookfusion_id": str(BOOK_ID), "source": "bookfusion"})
    if store is not False:
        write_json(os.path.join(sd, ".crosspoint", "bookfusion.json"), store or store_json())
    if wifi:
        write_json(os.path.join(sd, ".crosspoint", "wifi.json"), {
            "lastConnectedSsid": WIFI_SSID,
            "credentials": [{"ssid": WIFI_SSID, "password_obf": obfuscate("e2e-password")}],
        })
    if open_book:
        write_json(os.path.join(sd, ".crosspoint", "state.json"),
                   {"openEpubPath": BOOK_PATH, "lastSleepFromReader": True, "readerActivityLoadCount": 0,
                    "showBootScreen": False})
    if settings:
        write_json(os.path.join(sd, ".crosspoint", "crossink-settings.json"), settings)
    if book_state:
        write_json(os.path.join(sd, ".crosspoint", "bookfusion", "book_%d.json" % BOOK_ID), book_state)
    return base


def set_open_book(base, open_book=True):
    """Edits the firmware-written state.json so the next boot opens (or does not open) the reader."""
    path = os.path.join(base, "sd", ".crosspoint", "state.json")
    doc = {}
    if os.path.exists(path):
        with open(path) as f:
            doc = json.load(f)
    doc["openEpubPath"] = BOOK_PATH if open_book else ""
    doc["lastSleepFromReader"] = bool(open_book)
    doc["readerActivityLoadCount"] = 0
    write_json(path, doc)


def clone_sd(src_base, name, open_book=None):
    """New scenario directory WORK/<name> whose SD card is a copy of src_base's (a later phase)."""
    base = os.path.join(WORK, name)
    if os.path.exists(base):
        shutil.rmtree(base)
    os.makedirs(os.path.join(base, "shots"))
    shutil.copytree(os.path.join(src_base, "sd"), os.path.join(base, "sd"))
    if open_book is not None:
        set_open_book(base, open_book)
    return base


def wait_pull_rate_limit(base, seconds=21):
    """Real-time wait so a later phase's open pull is past the 20 s per-book pull limit
    (book_<id>.json lastPullEpoch; the simulator's clock is the host clock)."""
    doc = read_sd_json(base, "/.crosspoint/bookfusion/book_%d.json" % BOOK_ID) or {}
    last = doc.get("lastPullEpoch", 0)
    delay = last + seconds - time.time()
    if delay > 0:
        time.sleep(delay)


class FixtureBook:
    """CFIs of the fixture EPUB computed with test/bookfusion_position's bfpos_cli (the same
    lib/BookFusionPosition code the firmware runs)."""

    def __init__(self, epub, cli):
        self.epub = epub
        self.cli = cli
        out = subprocess.run([cli, epub, "--samples", "100000", "--no-stdin"], capture_output=True, text=True,
                             check=True).stdout
        self.encodes = {}
        self.chapter_starts = {}
        for line in out.splitlines():
            item = json.loads(line)
            if item.get("type") != "encode" or item.get("status") != "Ok":
                continue
            if item.get("chapterStart"):
                self.chapter_starts[item["spineIndex"]] = item
            else:
                self.encodes[(item["spineIndex"], item["sourceOffset"])] = item

    def body_text(self, spine):
        """Source-offset text of a chapter of the generated fixture (no entities, no excluded elements)."""
        import zipfile
        name = "OEBPS/title.xhtml" if spine == 0 else "OEBPS/ch%d.xhtml" % spine
        xhtml = zipfile.ZipFile(self.epub).read(name).decode("utf-8")
        body = xhtml[xhtml.index("<body>") + len("<body>"):xhtml.index("</body>")]
        return re.sub(r"<[^>]+>", "", body)

    def word(self, spine, needle):
        """bfpos_cli's encoding of the word that starts with `needle` in spine item `spine`."""
        offset = self.body_text(spine).index(needle)
        return self.encodes[(spine, offset)]

    def decode(self, cfis):
        text = "\n".join(cfis) + "\n"
        out = subprocess.run([self.cli, self.epub, "--samples", "0"], input=text, capture_output=True, text=True,
                             check=True).stdout
        return [json.loads(l) for l in out.splitlines() if '"type":"decode"' in l]


def remote_position(encoded, updated_at, percentage=None):
    """A GET reading_position body for a bfpos_cli encoding."""
    return {
        "chapter_index": encoded["chapter_index"],
        "page_position_in_book": encoded["page_position_in_book"],
        "percentage": percentage if percentage is not None else round(encoded["page_position_in_book"] * 100, 4),
        "cfi": encoded["cfi"],
        "updated_at": updated_at,
    }


def expected_qr(payload):
    """Module matrix the firmware draws for `payload` (qr_modules.c + the linked QRCode library)."""
    exe = os.path.join(WORK, "qr_modules")
    if not os.path.exists(exe):
        src = os.path.join(REPO, ".pio", "libdeps", "x4-pro-simulator", "QRCode", "src")
        subprocess.run(["cc", "-O1", "-I" + src, os.path.join(HERE, "qr_modules.c"), os.path.join(src, "qrcode.c"),
                        "-o", exe], check=True)
    out = subprocess.run([exe, payload], capture_output=True, text=True, check=True).stdout.split()
    size = int(out[0])
    return [[c == "1" for c in row] for row in out[1:1 + size]]


def screenshot_qr(bmp, size):
    """Samples a size x size QR from a screenshot: the tallest block of rows with dark pixels is the
    code; its dark bounding box is divided into modules and each module centre is sampled."""
    sys.path.insert(0, HERE)
    from bmp2png import read_bmp
    width, height, rows = read_bmp(bmp)

    def dark(x, y):
        r = rows[y]
        return r[3 * x] + r[3 * x + 1] + r[3 * x + 2] < 3 * 96

    inked = [any(dark(x, y) for x in range(width)) for y in range(height)]
    blocks, start = [], None
    for y, ink in enumerate(inked + [False]):
        if ink and start is None:
            start = y
        elif not ink and start is not None:
            blocks.append((start, y - 1))
            start = None
    top, bottom = max(blocks, key=lambda b: b[1] - b[0])
    xs = [x for y in range(top, bottom + 1) for x in range(width) if dark(x, y)]
    left, right = min(xs), max(xs)
    mw = (right - left + 1) / size
    mh = (bottom - top + 1) / size
    return [[dark(int(left + (cx + 0.5) * mw), int(top + (cy + 0.5) * mh)) for cx in range(size)]
            for cy in range(size)], (left, top, right, bottom)


def ink_at_side_edges(bmp, margin=6):
    """(left, right): dark pixels in the leftmost / rightmost `margin` columns below the header,
    i.e. text pushed off a side of the screen (every screen keeps a side margin)."""
    sys.path.insert(0, HERE)
    from bmp2png import read_bmp
    width, height, rows = read_bmp(bmp)

    def dark(columns):
        return sum(1 for y in range(90, height - 40) for x in columns if sum(rows[y][3 * x:3 * x + 3]) < 3 * 128)

    return dark(range(margin)), dark(range(width - margin, width))


CERT_KINDS = ("good", "wrong-ca", "wrong-host")


def _openssl(*args):
    subprocess.run(["openssl"] + list(args), check=True, capture_output=True)


def _make_ca(folder, name):
    os.makedirs(folder, exist_ok=True)
    _openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "3650", "-subj", "/CN=" + name,
             "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign",
             "-keyout", os.path.join(folder, "ca.key"), "-out", os.path.join(folder, "ca.pem"))


def _make_leaf(folder, ca_folder, hosts):
    """A server certificate for `hosts` signed by the CA in ca_folder: folder/cert.pem + key.pem."""
    os.makedirs(folder, exist_ok=True)
    csr = os.path.join(folder, "leaf.csr")
    ext = os.path.join(folder, "leaf.ext")
    with open(ext, "w") as f:
        f.write("basicConstraints=CA:FALSE\nkeyUsage=digitalSignature,keyEncipherment\n"
                "extendedKeyUsage=serverAuth\nsubjectAltName=%s\n" % ",".join("DNS:" + h for h in hosts))
    _openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=" + hosts[0], "-keyout",
             os.path.join(folder, "key.pem"), "-out", csr)
    _openssl("x509", "-req", "-in", csr, "-CA", os.path.join(ca_folder, "ca.pem"), "-CAkey",
             os.path.join(ca_folder, "ca.key"), "-CAcreateserial", "-days", "3650", "-extfile", ext, "-out",
             os.path.join(folder, "cert.pem"))


def ensure_cert(kind="good"):
    """Certificates for the mock, made once per work folder with a test authority that exists only there. The
    simulator is told to trust that authority alone (CROSSINK_SIM_BF_CA_FILE = test_ca_file()); the device
    build never does. Kinds (the folder returned holds cert.pem and key.pem for the mock):
      good        www.bookfusion.com, signed by the test authority
      wrong-ca    www.bookfusion.com, signed by another authority the simulator does not trust
      wrong-host  signed by the test authority, but for another host name"""
    assert kind in CERT_KINDS, kind
    root = os.path.join(WORK, "cert-v2")
    if not os.path.exists(os.path.join(root, "done")):
        if os.path.exists(root):
            shutil.rmtree(root)
        _make_ca(os.path.join(root, "ca"), "CrossInk e2e test authority")
        _make_ca(os.path.join(root, "other-ca"), "CrossInk e2e untrusted authority")
        _make_leaf(os.path.join(root, "good"), os.path.join(root, "ca"), ["www.bookfusion.com", "bookfusion.com"])
        _make_leaf(os.path.join(root, "wrong-ca"), os.path.join(root, "other-ca"),
                   ["www.bookfusion.com", "bookfusion.com"])
        _make_leaf(os.path.join(root, "wrong-host"), os.path.join(root, "ca"), ["mock.bookfusion.invalid"])
        open(os.path.join(root, "done"), "w").close()
    return os.path.join(root, kind)


def test_ca_file():
    ensure_cert()
    return os.path.join(WORK, "cert-v2", "ca", "ca.pem")


def run_sim(base, routes, script, shots=(), timeout=90, extra_env=None, after_wake=None, after_wake_shots=(),
            watch=(), cert="good"):
    """Runs the simulator for one scenario. `script`: list of "ms:ACTION" items; `shots`: list of
    (ms, name); `watch`: SD paths whose successive contents are recorded while the simulator runs
    (snapshots[path] = [(seconds since start, text), ...]); `cert`: the certificate the mock presents
    (ensure_cert). Returns (exit_code, log_text, requests, snapshots)."""
    routes_path = os.path.join(base, "routes.json")
    write_json(routes_path, routes)
    req_log = os.path.join(base, "requests.jsonl")
    if os.path.exists(req_log):
        os.remove(req_log)
    env = dict(os.environ)
    env.update({
        "SDL_VIDEODRIVER": "offscreen",
        "SDL_AUDIODRIVER": "dummy",
        "CROSSPOINT_SIM_SD": os.path.join(base, "sd"),
        "CROSSPOINT_SIM_INPUT_SCRIPT": ";".join(script),
        "CROSSPOINT_SIM_SCREENSHOTS": ";".join("%d:%s" % (ms, os.path.join(base, "shots", n + ".bmp"))
                                               for ms, n in shots),
        "CROSSPOINT_SIM_HTTP_PORT": "18080",
        # The only authority the simulator accepts for www.bookfusion.com (src/bookfusion/BookFusionTls.cpp).
        "CROSSINK_SIM_BF_CA_FILE": test_ca_file(),
    })
    if after_wake is not None:
        env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_WAKE"] = ";".join(after_wake)
        env["CROSSPOINT_SIM_SCREENSHOTS_AFTER_WAKE"] = ";".join(
            "%d:%s" % (ms, os.path.join(base, "shots", n + ".bmp")) for ms, n in after_wake_shots)
    env.update(extra_env or {})
    log_path = os.path.join(base, "sim.log")
    cmd = ["unshare", "-rmn", sys.executable, os.path.join(HERE, "netns_run.py"), "--routes", routes_path, "--log",
           req_log, "--certdir", ensure_cert(cert), "--timeout", str(timeout), "--", SIM_BIN]
    snapshots = {rel: [] for rel in watch}
    started = time.time()
    with open(log_path, "w") as out:
        proc = subprocess.Popen(cmd, env=env, stdout=out, stderr=subprocess.STDOUT, cwd=base)
        while proc.poll() is None:
            for rel in watch:
                path = os.path.join(base, "sd", rel.lstrip("/"))
                try:
                    with open(path, errors="replace") as f:
                        text = f.read()
                except OSError:
                    continue
                seen = snapshots[rel]
                if text and (not seen or seen[-1][1] != text):
                    seen.append((round(time.time() - started, 2), text))
            time.sleep(0.05)
        code = proc.returncode
    for bmp in glob.glob(os.path.join(base, "shots", "*.bmp")):
        subprocess.run([sys.executable, os.path.join(HERE, "bmp2png.py"), bmp], check=False, capture_output=True)
    with open(log_path, errors="replace") as f:
        log = f.read()
    # Highlight requests (stage 2) are answered by the mock's highlight store; the position scenarios
    # check the rest. highlight_requests() returns them.
    reqs = [r for r in read_requests(req_log) if not is_highlight_request(r)]
    return code, log, reqs, snapshots


def is_highlight_request(req):
    return req.get("path", "").startswith("/api/user/highlights")


def highlight_requests(base):
    return [r for r in read_requests(os.path.join(base, "requests.jsonl")) if is_highlight_request(r)]


def clipping_files(base):
    return sorted(glob.glob(os.path.join(base, "sd", ".crosspoint", "clippings", "*.bin")))


def read_requests(path):
    out = []
    if os.path.exists(path):
        with open(path) as f:
            for line in f:
                line = line.strip()
                if line:
                    out.append(json.loads(line))
    return out


def read_sd_json(base, rel):
    path = os.path.join(base, "sd", rel.lstrip("/"))
    if not os.path.exists(path):
        return None
    with open(path) as f:
        return json.load(f)


def sd_text(base, rel):
    path = os.path.join(base, "sd", rel.lstrip("/"))
    if not os.path.exists(path):
        return None
    with open(path, errors="replace") as f:
        return f.read()


def position_url(book_id=BOOK_ID):
    return "%s/api/user/books/%d/reading_position" % (BASE, book_id)


def route(rid, method, url, status=200, body=None, responses=None, headers=AUTH_HEADERS):
    r = {"id": rid, "method": method, "url": url, "request_headers": dict(headers)}
    if responses is not None:
        r["responses"] = responses
    else:
        r["status"] = status
        r["body"] = body if body is not None else {}
    return r


def grep(log, pattern):
    return [line for line in log.splitlines() if re.search(pattern, line)]
