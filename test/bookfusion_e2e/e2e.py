#!/usr/bin/env python3
"""BookFusion sync end-to-end scenarios on the headless X4 Pro simulator.

  python3 test/bookfusion_e2e/e2e.py [--only s01,s04] [--list]

Needs: the simulator binary (.pio/build/x4-pro-simulator/program), bfpos_cli from
test/bookfusion_position (BF_E2E_BFPOS, default ~/build-e2e-bfpos/bfpos_cli), unshare (user
namespaces), ip, openssl, cc. Every run gets a fresh SD card under BF_E2E_WORK (default
~/sim-e2e/<scenario>) and an isolated network namespace whose only "internet" is the mock
BookFusion server (mock_bookfusion.py; unmatched requests fail). Results: printed table,
BF_E2E_WORK/results.json; exit status 1 when a scenario fails. See README.md.
"""
import argparse
import json
import os
import re
import sys
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bfe2e as b  # noqa: E402

BFPOS = os.environ.get("BF_E2E_BFPOS", os.path.expanduser("~/build-e2e-bfpos/bfpos_cli"))
URL = b.position_url()
SEARCH_URL = b.BASE + "/api/user/books/search"
POST_HEADERS = dict(b.AUTH_HEADERS, **{"Content-Type": "application/json"})

# UI coordinates (logical 480x800 portrait, X4 Pro simulator, Lyra theme, default UI scale).
TAP_HOME_SETTINGS = "TAP:127,535"
TAP_SETTINGS_SYSTEM = "TAP:415,112"
TAP_SYSTEM_BOOKFUSION = "TAP:98,535"
TAP_BF_ROW2 = "TAP:100,192"  # "Sign in" / "Sign out"
TAP_BF_OPEN_SYNC = "TAP:157,297"
TAP_POPUP_MANUAL = "TAP:238,484"
TAP_HOME_BOOK = "TAP:240,180"
SETTINGS_PATH = ["2500:" + TAP_HOME_SETTINGS, "4500:" + TAP_SETTINGS_SYSTEM, "6000:" + TAP_SYSTEM_BOOKFUSION]

T_OLD = "2026-12-17T10:00:00Z"
T_REMOTE = "2026-12-17T15:47:33Z"
T_POST = "2026-12-17T16:00:00Z"
T_POST2 = "2026-12-17T16:05:00Z"


class Result:
    def __init__(self, sid, name):
        self.sid, self.name = sid, name
        self.evidence, self.problems = [], []

    def ok(self, cond, what, detail=""):
        line = ("OK   " if cond else "FAIL ") + what + (": " + detail if detail else "")
        self.evidence.append(line)
        if not cond:
            self.problems.append(what + (": " + detail if detail else ""))
        return cond

    def note(self, text):
        self.evidence.append("     " + text)

    @property
    def passed(self):
        return not self.problems


def get_route(body=None, status=200, responses=None, store=None):
    r = b.route("get", "GET", URL, status=status, body=body, responses=responses)
    if store:
        r["position_store"] = store
    return r


def post_route(status=200, body=None, responses=None, store=None):
    r = b.route("post", "POST", URL, status=status, body=body if body is not None else {"updated_at": T_POST},
                responses=responses, headers=POST_HEADERS)
    if store:
        r["position_store"] = store
    return r


def routes(*items):
    return {"unmatched": "fail", "routes": list(items)}


def common_checks(res, log, reqs, code):
    res.ok(code == 0, "simulator exited cleanly", "exit %d" % code)
    res.ok("netns_run: isolated" in log, "network isolated (only the mock BookFusion is reachable)")
    unmatched = [r for r in reqs if r["route"] is None]
    res.ok(not unmatched, "no request outside the mocked routes (unmatched=fail)",
           "; ".join("%s %s" % (r["method"], r["path"]) for r in unmatched))
    leaks = [p for p in ("test-token", "Bearer ", "e2e-device-code") if p in log]
    res.ok(not leaks, "no token / Authorization / device code in the firmware log", ",".join(leaks))


def req_summary(reqs):
    return ["%s %s -> %s %s" % (r["method"], r["path"], r["status"], r["body"][:160]) for r in reqs]


def jumps(log):
    return b.grep(log, r"\[BFSYNC\] Jump")


def state(base):
    return b.read_sd_json(base, "/.crosspoint/bookfusion/book_%d.json" % b.BOOK_ID) or {}


def store(base):
    return b.read_sd_json(base, "/.crosspoint/bookfusion.json") or {}


def device_settings(base):
    return b.read_sd_json(base, "/.crosspoint/crossink-settings.json") or {}


# The two BookFusion shortcut actions as CrossPointSettings saves them now, and as the first fork firmware saved
# them (41/42, moved on load while the settings file has no "bookFusionShortcutIds" marker).
SYNC_NOW, SYNC_SLEEP = 240, 241
OLD_SYNC_NOW, OLD_SYNC_SLEEP = 41, 42
SHORTCUT_IDS_KEY, SHORTCUT_IDS = "bookFusionShortcutIds", 2


def pending_ids(base):
    doc = b.read_sd_json(base, "/.crosspoint/bookfusion/pending.json")
    return [str(i) for i in (doc or {}).get("ids", [])]


# ---------------------------------------------------------------------------------------------


def s01_settings(ctx):
    res = Result("s01", "Settings > BookFusion renders the DESIGN 5.5/5.6 rows (signed in)")
    base = b.make_sd("s01-settings")
    code, log, reqs, _ = b.run_sim(base, routes(), SETTINGS_PATH + ["7500:" + TAP_BF_OPEN_SYNC,
                                                                  "9500:" + TAP_POPUP_MANUAL, "11500:QUIT"],
                                   shots=[(7200, "bookfusion-settings"), (9200, "open-sync-popup"),
                                          (11200, "after-manual")])
    common_checks(res, log, reqs, code)
    res.ok(bool(b.grep(log, r"Entering activity: BookFusionSettings")), "BookFusionSettings activity opened",
           "; ".join(b.grep(log, r"Entering activity: (Settings|BookFusion)")))
    res.ok(not reqs, "the settings screen sends no request", "%d requests" % len(reqs))
    doc = store(base)
    res.ok(doc.get("openSync") == 2, "choosing Manual in the popup persists openSync=2", "openSync=%s" % doc.get("openSync"))
    res.ok(doc.get("closeSync") == 0, "closeSync unchanged (Automatic)", "closeSync=%s" % doc.get("closeSync"))
    res.note("screenshots: %s/shots/bookfusion-settings.png, open-sync-popup.png, after-manual.png (rows checked "
             "visually: 'Account  Signed in as e2e-reader', 'Sign out', 'Sync Options', 'When opening a book or "
             "waking  Automatic', 'When closing a book or sleeping  Automatic' (labels wrap to two lines), "
             "'Last sync  Never'; popup Automatic/Ask first/Manual)"
             % base)

    # Relink and signed-out variants of the account rows.
    for variant, doc in (("relink", b.store_json(needs_relink=True)), ("signedout", b.store_json(signed_in=False))):
        vbase = b.make_sd("s01-settings-" + variant, store=doc)
        code, log, reqs, _ = b.run_sim(vbase, routes(), SETTINGS_PATH + ["8500:QUIT"],
                                       shots=[(7800, "bookfusion-settings-" + variant)])
        res.ok(code == 0 and bool(b.grep(log, r"Entering activity: BookFusionSettings")) and not reqs,
               "%s variant renders without requests" % variant, "%s/shots/bookfusion-settings-%s.png" % (vbase, variant))

    # "Last sync" row once a status exists (every sync writes one): the text must stay on screen.
    # A typical status, and one at the store's cap (BookFusionStore::MAX_STATUS_LEN, 96 bytes).
    res_status = Result("s01b", "Settings > BookFusion 'Last sync' row with a status (DESIGN 5.5 status line)")
    long_status = ("BookFusion: a deliberately long status text that has to wrap below the Last sync label "
                   "and then stop")[:96]
    for name, text in (("status", "BookFusion: moved to 60%"), ("status-long", long_status)):
        doc = b.store_json()
        doc.update({"lastStatus": text, "lastStatusEpoch": 1797548878})
        vbase = b.make_sd("s01-settings-" + name, store=doc)
        code, log, reqs, _ = b.run_sim(vbase, routes(), SETTINGS_PATH + ["8500:QUIT"],
                                       shots=[(7800, "bookfusion-settings-" + name)])
        shot = os.path.join(vbase, "shots", "bookfusion-settings-%s.bmp" % name)
        left, right = b.ink_at_side_edges(shot) if os.path.exists(shot) else (-1, -1)
        common_checks(res_status, log, reqs, code)
        res_status.ok(bool(b.grep(log, r"Entering activity: BookFusionSettings")), "BookFusionSettings opened")
        res_status.ok(left == 0 and right == 0,
                      "'Last sync' row with the status %r (%d bytes) + time stays inside the screen" % (text, len(text)),
                      "%d / %d dark pixels in the 6 px left / right screen margins; %s/shots/bookfusion-settings-%s.png"
                      % (left, right, vbase, name))
    res_status.note("layout checked visually: label 'Last sync' with the date/time as its value, the status wrapped "
                    "on up to two lines below (ellipsis past that)")
    return [res, res_status]


def s02_sign_in(ctx):
    res = Result("s02", "Sign-in: user code + QR from mocked /auth/device, finishes on token + profile")
    base = b.make_sd("s02-sign-in", store=b.store_json(signed_in=False))
    complete = "https://www.bookfusion.com/device?user_code=WXYZ-2345"
    unauth = {"Accept": "application/json; api_version=10", "Content-Type": "application/json"}
    r = routes(
        b.route("device", "POST", b.BASE + "/api/user/auth/device", body={
            "device_code": "e2e-device-code-0123456789", "user_code": "WXYZ-2345",
            "verification_uri": "https://www.bookfusion.com/device", "verification_uri_complete": complete,
            "expires_in": 600, "interval": 2}, headers=unauth),
        b.route("token", "POST", b.BASE + "/api/user/auth/token", headers=unauth, responses=[
            {"status": 400, "body": {"error": "authorization_pending"}},
            {"status": 400, "body": {"error": "slow_down"}},
            {"status": 200, "body": {"access_token": b.TOKEN, "token_type": "Bearer"}}]),
        b.route("profile", "GET", b.BASE + "/api/user/profile", body={
            "id": b.ACCOUNT_ID, "username": b.USERNAME, "full_name": "Private Name", "email": "private@example.invalid"},
            headers={"Accept": "application/json; api_version=10", "Authorization": "Bearer " + b.TOKEN}),
    )
    code, log, reqs, _ = b.run_sim(base, r, SETTINGS_PATH + ["7500:" + TAP_BF_ROW2, "26000:CONFIRM", "30000:QUIT"],
                                   shots=[(7200, "signed-out-settings"), (10000, "code-and-qr"),
                                          (24000, "signed-in-done"), (29000, "after-done")], timeout=60)
    common_checks(res, log, reqs, code)
    order = [r["route"] for r in reqs]
    res.ok(order[:1] == ["device"] and order.count("token") == 3 and order[-1] == "profile",
           "requests: device, 3 token polls (pending, slow_down, token), profile", " ".join(map(str, order)))
    dev = next((r for r in reqs if r["route"] == "device"), None)
    res.ok(dev is not None and dev["json"] == {"client_id": "koreader"}, "device body {client_id: koreader}",
           dev["body"] if dev else "missing")
    polls = [r for r in reqs if r["route"] == "token"]
    res.ok(all(p["json"] and p["json"].get("grant_type") == "urn:ietf:params:oauth:grant-type:device_code" and
               p["json"].get("device_code") == "e2e-device-code-0123456789" for p in polls),
           "token polls carry the device-code grant and device_code")
    if len(polls) == 3:
        gap1 = polls[1]["t"] - polls[0]["t"]
        gap2 = polls[2]["t"] - polls[1]["t"]
        res.ok(gap1 >= 1.9 and gap2 >= 6.8, "poll interval honoured (2 s, then +5 s after slow_down)",
               "gaps %.2f s, %.2f s" % (gap1, gap2))
    res.ok(all(not r["authorization_present"] for r in reqs if r["route"] in ("device", "token")),
           "device/token requests carry no Authorization header")
    shot = os.path.join(base, "shots", "code-and-qr.bmp")
    if os.path.exists(shot):
        expected = b.expected_qr(complete)
        got, box = b.screenshot_qr(shot, len(expected))
        n = len(expected)
        same = sum(expected[y][x] == got[y][x] for y in range(n) for x in range(n))
        res.ok(same == n * n, "QR on screen encodes verification_uri_complete",
               "%d/%d modules match (box %s)" % (same, n * n, box))
    else:
        res.ok(False, "code screenshot taken", shot)
    res.ok(bool(b.grep(log, r"\[BFAUTH\] Signed in to BookFusion")), "firmware logged the sign-in")
    doc = store(base)
    res.ok(doc.get("token_obf") == b.obfuscate(b.TOKEN), "store holds the obfuscated token (same bytes the harness "
           "writes for the other scenarios)", "token_obf=%s" % doc.get("token_obf"))
    res.ok(doc.get("accountId") == b.ACCOUNT_ID and doc.get("username") == b.USERNAME,
           "accountId and username from /profile stored", "%s %s" % (doc.get("accountId"), doc.get("username")))
    text = b.sd_text(base, "/.crosspoint/bookfusion.json") or ""
    res.ok("Private Name" not in text and "private@" not in text, "personal profile fields not stored")
    res.note("screenshots: %s/shots/code-and-qr.png (code WXYZ-2345, www.bookfusion.com/device, QR), "
             "signed-in-done.png ('Signed in to BookFusion / Signed in as e2e-reader'), after-done.png" % base)
    return res


def s03_s04_jump_and_push(ctx):
    book = ctx["book"]
    target = ctx["target"]
    res3 = Result("s03", "Open linked book (openSync=Automatic): GET cfi in a later chapter -> lands on that page")
    res4 = Result("s04", "Turn a page, exit to Home: one guard GET then one POST with the expected position")
    base = b.make_sd("s03-s04-jump-push", open_book=True)
    r = routes(get_route(b.remote_position(target, T_REMOTE, 65.77)), post_route())
    code, log, reqs, snaps = b.run_sim(base, r, ["4000:DOWN", "5500:BACK", "11000:QUIT"],
                                       shots=[(900, "jump-toast"), (3500, "landed"), (5000, "next-page"),
                                              (9000, "home")],
                                       watch=["/.crosspoint/bookfusion/book_101.json"])
    for res in (res3, res4):
        common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res4.note(line)

    # --- scenario 3 --------------------------------------------------------------------------
    res3.ok(bool(reqs) and reqs[0]["method"] == "GET", "first request is the open pull GET",
            req_summary(reqs[:1])[0] if reqs else "none")
    res3.ok(any("Jump: reopen spine=4" in l or "Jump: spine=4" in l for l in jumps(log)),
            "reader jumped to spine 4 (chapter 4)", "; ".join(jumps(log)))
    landed = None
    for _, text in snaps["/.crosspoint/bookfusion/book_101.json"]:
        doc = json.loads(text)
        if doc.get("syncedLocalCfi"):
            landed = doc
            break
    res3.ok(landed is not None and landed.get("syncedCfi") == target["cfi"] and
            landed.get("remoteUpdatedAt") == T_REMOTE,
            "state after the jump: syncedCfi = remote cfi, remoteUpdatedAt recorded",
            json.dumps(landed) if landed else "no state with syncedLocalCfi")
    status = store(base).get("lastStatus", "")
    res3.ok(re.match(r"BookFusion: moved to \d+%", status) is not None, "status/toast 'BookFusion: moved to N%'", status)
    page_start = None
    if landed:
        page_start = book.decode([landed["syncedLocalCfi"]])[0]
        res3.note("landed page first word: %s -> spine %s sourceOffset %s" % (
            landed["syncedLocalCfi"], page_start.get("spineIndex"), page_start.get("sourceOffset")))
    posts = [r for r in reqs if r["method"] == "POST"]
    next_start = None
    if posts and posts[0]["json"]:
        next_start = book.decode([posts[0]["json"]["cfi"]])[0]
        res3.note("next page first word (POST after one page turn): %s -> sourceOffset %s" % (
            posts[0]["json"]["cfi"], next_start.get("sourceOffset")))
    t_off = target["sourceOffset"]
    res3.ok(page_start is not None and next_start is not None and page_start.get("spineIndex") == 4 and
            page_start["sourceOffset"] <= t_off < next_start["sourceOffset"],
            "TARGETWORD (sourceOffset %d) lies on the landed page" % t_off,
            "page [%s, %s)" % (page_start and page_start.get("sourceOffset"), next_start and next_start.get("sourceOffset")))
    res3.note("screenshots: %s/shots/jump-toast.png (toast), landed.png (shows 'TARGETWORD', footer 'Chapter 4')" % base)

    # --- scenario 4 --------------------------------------------------------------------------
    methods = [(r["method"], r["route"]) for r in reqs]
    res4.ok(methods == [("GET", "get"), ("GET", "get"), ("POST", "post")],
            "exactly: open GET, then guard GET, then one POST", str(methods))
    if posts:
        body = posts[0]["json"] or {}
        res4.ok(set(body) == {"cfi", "chapter_index", "page_position_in_book", "percentage"},
                "POST body has cfi/chapter_index/page_position_in_book/percentage", posts[0]["body"])
        exp = book.encodes.get((4, next_start.get("sourceOffset") if next_start else -1))
        res4.ok(exp is not None and body.get("cfi") == exp["cfi"] and body.get("chapter_index") == exp["chapter_index"]
                and abs(body.get("page_position_in_book", -1) - exp["page_position_in_book"]) < 1e-6,
                "POST matches bfpos_cli's encoding of the page's first word",
                "expected %s" % json.dumps({k: exp[k] for k in ("cfi", "chapter_index", "page_position_in_book")})
                if exp else "no bfpos_cli encoding at that offset")
        res4.ok(0 <= body.get("percentage", -1) <= 100, "percentage in 0..100", str(body.get("percentage")))
        res4.ok(posts[0]["headers"].get("Content-Type") == "application/json", "Content-Type application/json")
    st = state(base)
    res4.ok(st.get("syncedCfi") == (posts[0]["json"] or {}).get("cfi") if posts else False,
            "after 2xx: syncedCfi = posted cfi", st.get("syncedCfi", ""))
    res4.ok(st.get("remoteUpdatedAt") == T_POST, "remoteUpdatedAt = POST response updated_at", st.get("remoteUpdatedAt", ""))
    res4.ok("pending" not in st and pending_ids(base) == [], "pending cleared, pending.json empty",
            "%s %s" % (st.get("pending"), pending_ids(base)))
    res4.ok(bool(b.grep(log, r"Entering activity: Home")) and bool(b.grep(log, r"deliver book=101 http=200 synced")),
            "delivery ran after the exit to Home (sync.log 'deliver ... synced')")
    return [res3, res4]


def s05_sleep(ctx):
    target = ctx["target"]
    res = Result("s05", "Sleep (S key) in the reader -> push delivered at sleep; wake pull sees the echo")
    base = b.make_sd("s05-sleep", open_book=True)
    r = routes(get_route(b.remote_position(target, T_REMOTE), store="b101"), post_route(store="b101"))
    code, log, reqs, _ = b.run_sim(base, r, ["4000:DOWN", "6000:SLEEP", "30000:CONFIRM"],
                                   shots=[(5000, "before-sleep")], after_wake=["6000:QUIT"],
                                   after_wake_shots=[(5000, "after-wake")], timeout=70)
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    methods = [r["method"] for r in reqs]
    res.ok(methods[:3] == ["GET", "GET", "POST"], "open GET, then at sleep guard GET + POST", str(methods))
    sleep_at = next((l for l in log.splitlines() if "Entering activity: Sleep" in l), "")
    deliver = b.grep(log, r"deliver book=101 http=200 synced")
    res.ok(bool(sleep_at) and bool(deliver), "delivery logged after the sleep screen", "%s | %s" % (
        sleep_at.strip(), deliver[0].strip() if deliver else "none"))
    if len(reqs) >= 3:
        res.ok(reqs[2]["json"] and reqs[2]["json"].get("chapter_index") == 4, "posted position is in chapter 4",
               reqs[2]["body"])
    res.ok(len(methods) == 4 and methods[3] == "GET" and reqs[3].get("from_position_store"),
           "after wake (> 20 s later): one pull GET answered with the posted position", str(methods))
    res.ok(not b.grep(log.split("Render task started")[-1], r"Jump"), "no jump after wake (echo of our own push)")
    st = state(base)
    res.ok(st.get("remoteUpdatedAt") == T_POST and "pending" not in st, "state synced, nothing pending",
           json.dumps(st))
    return res


def s06_conflict(ctx):
    book = ctx["book"]
    target = ctx["target"]
    early = ctx["early"]
    res = Result("s06", "Conflict (remote AND local changed): prompt; Stay here keeps local, Continue jumps")
    # Phase A: open (remote = chapter 2), jump, read two pages, exit; the POST fails (503), so the
    # local position stays pending.
    base_a = b.make_sd("s06a-conflict-setup", open_book=True)
    r = routes(get_route(b.remote_position(early, T_OLD)), post_route(status=503, body={"error": "unavailable"}))
    code, log, reqs, _ = b.run_sim(base_a, r, ["3000:DOWN", "4000:DOWN", "5500:BACK", "10000:QUIT"],
                                   shots=[(5000, "local-after-reading")])
    common_checks(res, log, reqs, code)
    st_a = state(base_a)
    local = (st_a.get("pending") or {}).get("cfi")
    res.ok(st_a.get("syncedCfi") == early["cfi"] and bool(local) and pending_ids(base_a) == ["101"],
           "setup: synced to the chapter-2 remote, local reading pending after a failed POST (503)",
           json.dumps(st_a))

    prompt_re = r"Entering activity: BookFusionPrompt"
    # Phase B1: remote moved to chapter 4 meanwhile -> conflict prompt -> Stay here.
    base_b1 = b.clone_sd(base_a, "s06b-conflict-stay", open_book=True)
    b.wait_pull_rate_limit(base_b1)
    r = routes(get_route(b.remote_position(target, T_REMOTE), store="b101"), post_route(store="b101"))
    code, log, reqs, _ = b.run_sim(base_b1, r, ["4000:CONFIRM", "6500:BACK", "12000:QUIT"],
                                   shots=[(3000, "conflict-prompt"), (5500, "after-stay"), (10000, "home")])
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note("B1 " + line)
    res.ok(bool(b.grep(log, prompt_re)), "B1: prompt shown", "; ".join(b.grep(log, r"BookFusionPrompt|open book=")))
    res.ok(not jumps(log), "B1: Stay here does not move", "; ".join(jumps(log)))
    methods = [r["method"] for r in reqs]
    res.ok(methods == ["GET", "GET", "POST"], "B1: guard GET on open (no POST: conflict), then exit pushes local",
           str(methods))
    post = next((r for r in reqs if r["method"] == "POST"), None)
    res.ok(post is not None and (post["json"] or {}).get("cfi") == local, "B1: the local position wins (POST cfi = "
           "the pending local cfi)", "%s vs %s" % ((post or {}).get("body"), local))
    res.ok(bool(b.grep(log, r"open book=101 http=200 (prompt|conflict)")), "B1: sync.log shows the conflict/prompt",
           "; ".join(b.grep(log, r"open book=101")))

    # Phase B2: same starting point -> Continue.
    base_b2 = b.clone_sd(base_a, "s06c-conflict-continue", open_book=True)
    b.wait_pull_rate_limit(base_b2)
    code, log, reqs, _ = b.run_sim(base_b2, r, ["4000:DOWN", "4600:CONFIRM", "8000:BACK", "13000:QUIT"],
                                   shots=[(3000, "conflict-prompt"), (4300, "continue-selected"),
                                          (7000, "after-continue")])
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note("B2 " + line)
    res.ok(bool(b.grep(log, prompt_re)), "B2: prompt shown")
    res.ok(any("spine=4" in l for l in jumps(log)), "B2: Continue jumps to chapter 4", "; ".join(jumps(log)))
    st = state(base_b2)
    res.ok(st.get("syncedCfi") == target["cfi"] and "pending" not in st and not st.get("conflict"),
           "B2: syncedCfi = remote cfi, the old pending push and the conflict dropped", json.dumps(st))
    res.ok([r["method"] for r in reqs] == ["GET"], "B2: nothing posted (closing on the jumped-to page)",
           str([r["method"] for r in reqs]))
    res.note("screenshots: %s/shots/conflict-prompt.png, %s/shots/after-continue.png" % (base_b1, base_b2))
    return res


def s07_open_sync_modes(ctx):
    target = ctx["target"]
    res = Result("s07", "openSync=Ask prompts even when only BookFusion changed; openSync=Manual sends nothing")
    base = b.make_sd("s07a-ask", open_book=True, store=b.store_json(open_sync=1))
    r = routes(get_route(b.remote_position(target, T_REMOTE)))
    code, log, reqs, _ = b.run_sim(base, r, ["4000:CONFIRM", "7000:QUIT"],
                                   shots=[(3000, "ask-prompt"), (6000, "after-stay")])
    common_checks(res, log, reqs, code)
    res.ok(len(reqs) == 1 and reqs[0]["method"] == "GET", "Ask: one pull GET", str(req_summary(reqs)))
    res.ok(bool(b.grep(log, r"Entering activity: BookFusionPrompt")), "Ask: prompt shown (fresh book, at its start, "
           "only the remote changed)", "; ".join(b.grep(log, r"open book=")))
    res.ok(not jumps(log), "Ask: Stay here does not move", "; ".join(jumps(log)))
    st = state(base)
    res.ok(st.get("remoteUpdatedAt") == T_REMOTE and not st.get("syncedCfi"), "Ask: Stay here records the remote "
           "write as seen and clears the agreed position", json.dumps(st))

    base = b.make_sd("s07b-manual", open_book=True, store=b.store_json(open_sync=2))
    code, log, reqs, _ = b.run_sim(base, routes(get_route(b.remote_position(target, T_REMOTE))),
                                   ["3000:DOWN", "9000:QUIT"], shots=[(8000, "manual-open")])
    common_checks(res, log, reqs, code)
    res.ok(not reqs, "Manual: no request on open (9 s)", str(req_summary(reqs)))
    res.ok(bool(b.grep(log, r"Entering activity: EpubReader")) and not jumps(log), "Manual: reader open, no jump")
    return res


def s08_close_manual(ctx):
    target = ctx["target"]
    res = Result("s08", "closeSync=Manual: no request on exit, pending kept; BOOKFUSION_SYNC button sends it")
    # A settings file of the first fork firmware: "sync now" saved as 41, no marker.
    settings = {"shortPwrBtn": OLD_SYNC_NOW, "longPwrBtn": 0}
    base = b.make_sd("s08a-close-manual", open_book=True, store=b.store_json(close_sync=1), settings=settings)
    r = routes(get_route(b.remote_position(target, T_REMOTE), store="b101"), post_route(store="b101"))
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "4500:BACK", "12000:QUIT"], shots=[(10000, "home")])
    common_checks(res, log, reqs, code)
    res.ok([x["method"] for x in reqs] == ["GET"], "exit sends nothing (only the open GET)", str(req_summary(reqs)))
    st = state(base)
    res.ok(bool((st.get("pending") or {}).get("cfi")) and pending_ids(base) == ["101"],
           "pending push kept in book_101.json and pending.json", json.dumps(st.get("pending")))
    local = (st.get("pending") or {}).get("cfi")

    # Short power press on Home = "BookFusion: sync now" (drains pending pushes).
    base2 = b.clone_sd(base, "s08b-sync-button-home", open_book=False)
    code, log, reqs, _ = b.run_sim(base2, r, ["3000:POWER", "8000:QUIT"], shots=[(3300, "popup"), (6000, "home-after")])
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note("Home button: " + line)
    res.ok([x["method"] for x in reqs] == ["GET", "POST"], "button on Home: guard GET + POST", str(req_summary(reqs)))
    post = next((x for x in reqs if x["method"] == "POST"), None)
    res.ok(post is not None and (post["json"] or {}).get("cfi") == local, "the pending position is the one sent")
    st = state(base2)
    res.ok("pending" not in st and pending_ids(base2) == [], "pending cleared after the button sync", json.dumps(st))
    res.ok(store(base2).get("lastStatus") == "BookFusion: synced", "status 'BookFusion: synced'",
           store(base2).get("lastStatus"))
    saved = device_settings(base2)
    res.ok(saved.get("shortPwrBtn") == SYNC_NOW and saved.get(SHORTCUT_IDS_KEY) == SHORTCUT_IDS,
           "the old saved value 41 was moved to 240 and the settings file marked",
           "shortPwrBtn=%s %s=%s" % (saved.get("shortPwrBtn"), SHORTCUT_IDS_KEY, saved.get(SHORTCUT_IDS_KEY)))
    res.ok(saved.get("longPwrBtn") == 0, "the other shortcut is unchanged", str(saved.get("longPwrBtn")))

    # Short power press inside the reader = capture + push + pull (manual). A current settings file (240, marked).
    settings = {"shortPwrBtn": SYNC_NOW, "longPwrBtn": 0, SHORTCUT_IDS_KEY: SHORTCUT_IDS}
    base3 = b.make_sd("s08c-sync-button-reader", open_book=True, store=b.store_json(close_sync=1), settings=settings)
    code, log, reqs, _ = b.run_sim(base3, r, ["3000:DOWN", "4500:POWER", "9000:QUIT"],
                                   shots=[(4700, "reader-syncing"), (5500, "reader-synced")])
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note("Reader button: " + line)
    res.ok([x["method"] for x in reqs] == ["GET", "GET", "POST"],
           "button in the reader: open GET, then guard GET + POST of the current page", str(req_summary(reqs)))
    res.ok(store(base3).get("lastStatus") == "BookFusion: synced", "reader status 'BookFusion: synced'",
           store(base3).get("lastStatus"))
    saved = device_settings(base3)
    res.ok(saved.get("shortPwrBtn") in (None, SYNC_NOW), "a current settings file keeps 240",
           str(saved.get("shortPwrBtn")))

    # A marked settings file holding 41: that is not a BookFusion action (upstream's next shortcut action will
    # use the number), so it is not moved and the press on Home is no "sync now": nothing is delivered. (The value
    # is unknown to this firmware and falls back to the default; the press may open the book, which pulls.)
    base4 = b.clone_sd(base, "s08d-marked-41-is-not-bookfusion", open_book=False)
    b.write_json(os.path.join(base4, "sd", ".crosspoint", "crossink-settings.json"),
                 {"shortPwrBtn": OLD_SYNC_NOW, "longPwrBtn": 0, SHORTCUT_IDS_KEY: SHORTCUT_IDS})
    code, log, reqs, _ = b.run_sim(base4, r, ["3000:POWER", "8000:QUIT"])
    common_checks(res, log, reqs, code)
    res.ok("POST" not in [x["method"] for x in reqs], "41 in a marked settings file is not 'sync now': no POST",
           str(req_summary(reqs)))
    res.ok(pending_ids(base4) == ["101"], "the pending push is still waiting", str(pending_ids(base4)))
    saved = device_settings(base4)
    res.ok(saved.get("shortPwrBtn") not in (SYNC_NOW, SYNC_SLEEP), "41 was not turned into a BookFusion action",
           str(saved.get("shortPwrBtn")))
    return res


def s09_errors(ctx):
    target = ctx["target"]
    res = Result("s09", "401 -> needsRelink, no further automatic requests; 404 on POST -> notFound, no retries")
    base = b.make_sd("s09a-401", open_book=True)
    r = routes(get_route(status=401, body={"error": "unauthorized"}), post_route())
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "4500:BACK", "8000:SLEEP", "12000:CONFIRM"],
                                   after_wake=["3000:QUIT"], timeout=40)
    common_checks(res, log, reqs, code)
    res.ok([x["status"] for x in reqs] == [401], "401: exactly one request (exit and sleep send nothing)",
           str(req_summary(reqs)))
    doc = store(base)
    res.ok(doc.get("needsRelink") is True, "needsRelink stored", "needsRelink=%s lastStatus=%r" % (
        doc.get("needsRelink"), doc.get("lastStatus")))
    st = state(base)
    res.ok(bool((st.get("pending") or {}).get("cfi")), "the exit position is still captured as pending",
           json.dumps(st.get("pending")))
    # The store the firmware wrote, on a fresh card (a card with reading stats adds a Home row,
    # which would move the Settings tap target).
    vbase = b.make_sd("s09a-401-settings", store=doc)
    code, log, reqs, _ = b.run_sim(vbase, r, SETTINGS_PATH + ["8500:QUIT"], shots=[(7800, "settings-relink")])
    res.ok(code == 0 and bool(b.grep(log, r"Entering activity: BookFusionSettings")) and not reqs,
           "settings after 401 open BookFusionSettings without requests (account row 'Sign in again')",
           "%s/shots/settings-relink.png" % vbase)

    base = b.make_sd("s09b-404-post", open_book=True)
    r = routes(get_route(b.remote_position(target, T_REMOTE)), post_route(status=404, body={"code": "not_found"}))
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "4500:BACK", "30000:" + TAP_HOME_BOOK, "34000:DOWN",
                                             "35500:BACK", "39000:SLEEP", "43000:CONFIRM"],
                                   shots=[(29000, "home"), (33000, "reopened")], after_wake=["3000:QUIT"], timeout=80)
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note("404: " + line)
    res.ok([(x["method"], x["status"]) for x in reqs] == [("GET", 200), ("GET", 200), ("POST", 404)],
           "404: open GET, guard GET, POST 404, then nothing (reopen after 25 s, exit, sleep)", str(req_summary(reqs)))
    st = state(base)
    res.ok(st.get("notFound") is True and "101" not in pending_ids(base), "notFound stored, book out of pending.json",
           json.dumps(st))
    res.ok(len(b.grep(log, r"Entering activity: EpubReader")) >= 2, "the book was reopened during the run")
    res_status = Result("s09b", "After an automatic POST 404 the status line explains it (DESIGN 4, Push 3)")
    common_checks(res_status, log, reqs, code)
    status = store(base).get("lastStatus", "")
    res_status.ok(status == "BookFusion: book not in your library",
                  "lastStatus explains the 404 ('book not in your library') after 'deliver ... book_gone'",
                  "lastStatus=%r; sync.log: %s" % (status, "; ".join(
                      b.grep(b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or "", "deliver"))))

    # Manual sync on Home ("BookFusion: sync now" on the power button) whose POST gets 404: the
    # result names the missing book, not the generic "did not accept" text.
    res_manual = Result("s09c", "Manual sync with a POST 404 reports 'book not in your library'")
    settings = {"shortPwrBtn": 41, "longPwrBtn": 0}
    base = b.make_sd("s09c-404-manual", open_book=True, store=b.store_json(close_sync=1), settings=settings)
    r = routes(get_route(b.remote_position(target, T_REMOTE)), post_route(status=404, body={"code": "not_found"}))
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "4500:BACK", "10000:QUIT"])
    common_checks(res_manual, log, reqs, code)
    res_manual.ok([x["method"] for x in reqs] == ["GET"], "setup: closeSync=Manual keeps the exit push pending",
                  str(req_summary(reqs)))
    base2 = b.clone_sd(base, "s09c-404-manual-home", open_book=False)
    code, log, reqs, _ = b.run_sim(base2, r, ["3000:POWER", "8000:QUIT"], shots=[(3300, "popup")])
    common_checks(res_manual, log, reqs, code)
    res_manual.ok([(x["method"], x["status"]) for x in reqs] == [("GET", 200), ("POST", 404)],
                  "button on Home: guard GET + POST answered 404", str(req_summary(reqs)))
    status = store(base2).get("lastStatus", "")
    res_manual.ok(status == "BookFusion: book not in your library", "manual result 'BookFusion: book not in your "
                  "library'", "lastStatus=%r; popup %s/shots/popup.png" % (status, base2))
    res_manual.ok(state(base2).get("notFound") is True, "notFound stored", json.dumps(state(base2)))
    return [res, res_status, res_manual]


def s10_title_link(ctx):
    target = ctx["target"]
    res = Result("s10", "Book without sidecar: title link via mocked books/search writes the sidecar")
    base = b.make_sd("s10-title-link", open_book=True, sidecar=False)
    results = [
        {"id": 999, "title": "BookFusion E2E Fixture (Annotated)", "authors": [{"name": "CrossInk Tests"}],
         "format": "epub"},
        {"id": b.BOOK_ID, "title": "BookFusion  E2E fixture ", "authors": [{"name": "CrossInk Tests"}],
         "format": "epub", "download_size": 12345},
        {"id": 555, "title": "BookFusion E2E Fixture", "authors": [{"name": "CrossInk Tests"}], "format": "pdf"},
    ]
    r = routes(b.route("search", "POST", SEARCH_URL, body=results, headers=POST_HEADERS),
               get_route(b.remote_position(target, T_REMOTE)))
    code, log, reqs, _ = b.run_sim(base, r, ["8000:QUIT"], shots=[(4000, "linked")])
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    search = next((x for x in reqs if x["route"] == "search"), None)
    res.ok(search is not None and (search["json"] or {}).get("query") == "BookFusion E2E Fixture" and
           (search["json"] or {}).get("per_page") == 20, "search body {query: OPF title, per_page: 20}",
           search["body"] if search else "no search")
    side = b.read_sd_json(base, b.BOOK_PATH + ".meta.json")
    res.ok(side == {"bookfusion_id": str(b.BOOK_ID), "source": "crossink-title-link"},
           "sidecar written for the unique exact epub match (normalised title, author)", json.dumps(side))
    res.ok([x["route"] for x in reqs] == ["search", "get"], "after linking, the pull GET for the linked id runs",
           str([x["route"] for x in reqs]))
    res.ok(bool(b.grep(log, r"link book=101 http=200 linked")), "sync.log: link ... linked",
           "; ".join(b.grep(log, r"link book=")))

    # No acceptable match (only a PDF and a different title): no sidecar, no pull, and no new
    # search when the book is reopened within 24 h (unlinked.json backoff).
    base = b.make_sd("s10b-title-no-match", open_book=True, sidecar=False)
    r = routes(b.route("search", "POST", SEARCH_URL, body=[results[0], results[2]], headers=POST_HEADERS))
    code, log, reqs, _ = b.run_sim(base, r, ["3000:BACK", "6000:" + TAP_HOME_BOOK, "10000:QUIT"],
                                   shots=[(2000, "no-match")])
    common_checks(res, log, reqs, code)
    res.ok([x["route"] for x in reqs] == ["search"], "no match: one search, no pull, no search on reopen",
           str([x["route"] for x in reqs]))
    res.ok(not os.path.exists(os.path.join(base, "sd", b.BOOK_PATH.lstrip("/") + ".meta.json")),
           "no match: no sidecar written")
    res.ok(b.sd_text(base, "/.crosspoint/bookfusion/unlinked.json") is not None,
           "no match: attempt recorded in unlinked.json", b.sd_text(base, "/.crosspoint/bookfusion/unlinked.json") or "")
    res.ok(len(b.grep(log, r"Entering activity: EpubReader")) >= 2, "no match: the book was reopened")
    res.note("no match: sync.log %s; lastStatus %r" % (
        "; ".join(b.grep(b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or "", "link")),
        store(base).get("lastStatus")))
    return res


def s11_sync_sleep(ctx):
    target = ctx["target"]
    res = Result("s11", "BOOKFUSION_SYNC_SLEEP on power long press -> push, then sleep (even with closeSync=Manual)")
    base = b.make_sd("s11-sync-sleep", open_book=True, store=b.store_json(close_sync=1),
                     settings={"shortPwrBtn": 0, "longPwrBtn": OLD_SYNC_SLEEP})
    r = routes(get_route(b.remote_position(target, T_REMOTE), store="b101"), post_route(store="b101"))
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "5000:POWER:1000", "12000:CONFIRM"],
                                   shots=[(4500, "before")], after_wake=["4000:QUIT"],
                                   after_wake_shots=[(3000, "after-wake")], timeout=40)
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    res.ok([x["method"] for x in reqs] == ["GET", "GET", "POST"], "open GET, then guard GET + POST on the long press",
           str(req_summary(reqs)))
    lines = log.splitlines()
    i_sleep = next((i for i, l in enumerate(lines) if "Entering activity: Sleep" in l), None)
    i_deliver = next((i for i, l in enumerate(lines) if "deliver book=101 http=200 synced" in l), None)
    res.ok(i_sleep is not None and i_deliver is not None, "device went to sleep and delivered",
           "sleep line %s, deliver line %s" % (i_sleep, i_deliver))
    st = state(base)
    res.ok("pending" not in st and st.get("remoteUpdatedAt") == T_POST, "pending cleared after the push",
           json.dumps(st))
    res.ok(store(base).get("lastStatus") == "BookFusion: synced", "status line 'BookFusion: synced'",
           store(base).get("lastStatus"))
    saved = device_settings(base)
    res.ok(saved.get("longPwrBtn") == SYNC_SLEEP and saved.get(SHORTCUT_IDS_KEY) == SHORTCUT_IDS,
           "the old saved value 42 was moved to 241 and the settings file marked",
           "longPwrBtn=%s %s=%s" % (saved.get("longPwrBtn"), SHORTCUT_IDS_KEY, saved.get(SHORTCUT_IDS_KEY)))
    return res


def s12_highlights(ctx):
    book = ctx["book"]
    target = ctx["target"]
    res = Result("s12", "Highlights: a BookFusion highlight becomes a clipping on open; exit sends nothing back")
    text = book.body_text(2)
    start = text.index("Para 2.10:")
    quote = text[start:start + 48]
    note = "e2e highlight note"
    seed = {"101": [{"id": 4242, "book_id": 101, "chapter_index": 2, "start_offset": start,
                     "end_offset": start + len(quote), "quote_text": quote,
                     "quote_prefix": text[max(0, start - 32):start],
                     "quote_suffix": text[start + len(quote):start + len(quote) + 32], "note": note,
                     "color": "#ffff33", "added_at": "2026-01-02T03:04:05.000Z",
                     "updated_at": "2026-01-02T03:04:05.000Z"}]}
    base = b.make_sd("s12-highlights", open_book=True)
    r = routes(get_route(b.remote_position(target, T_REMOTE, 65.77)), post_route())
    r["highlights"] = seed
    r["highlight_dump"] = "highlights.json"
    code, log, reqs, _ = b.run_sim(base, r, ["16000:BACK", "24000:QUIT"],
                                   shots=[(14000, "after-import"), (22000, "home")])
    common_checks(res, log, reqs, code)
    hreqs = b.highlight_requests(base)
    for line in req_summary(hreqs):
        res.note(line)
    searches = [q for q in hreqs if q["route"] == "hl_search"]
    res.ok(bool(searches) and searches[0]["json"] == {"book_id": 101} and searches[0]["status"] == 200,
           "open: POST highlights/search {book_id: 101} answered 200", str(req_summary(searches[:1])))
    gets = [q for q in reqs if q["method"] == "GET"]
    res.ok(bool(gets) and bool(searches) and gets[0]["t"] <= searches[0]["t"] and bool(jumps(log)),
           "the position pull and its jump come first (M6)", "; ".join(jumps(log)))
    found = []
    for path in b.clipping_files(base):
        with open(path, "rb") as f:
            if quote.encode("utf-8") in f.read():
                found.append(os.path.basename(path))
    res.ok(bool(found), "the highlight is a clipping of the book (its quote is in the clipping store)",
           ",".join(found) or "no clipping file holds the quote")
    synclog = b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or ""
    hl_lines = [l for l in synclog.splitlines() if "hl:" in l]
    for line in hl_lines:
        res.note(line)
    res.ok(any("hl:pull i1 " in l for l in hl_lines), "sync.log: the pull imported one highlight")
    res.ok(quote not in synclog and note not in synclog and "Para 2.10" not in synclog,
           "sync.log has counts only (no quote or note text)")
    writes = [q for q in hreqs if q["method"] in ("PATCH", "DELETE") or q["route"] == "hl_create"]
    res.ok(not writes, "nothing written back to BookFusion (the import is paired)", str(req_summary(writes)))
    res.ok(b.sd_text(base, "/.crosspoint/bookfusion-hl/b101.map") is not None, "highlight map saved")
    return res


def hl_state_files(base):
    """Files in the highlight state folder other than deletion evidence (*.rm)."""
    folder = os.path.join(base, "sd", ".crosspoint", "bookfusion-hl")
    if not os.path.isdir(folder):
        return []
    return sorted(n for n in os.listdir(folder) if not n.endswith(".rm"))


def s13_highlights_off(ctx):
    book = ctx["book"]
    target = ctx["target"]
    res = Result("s13", "Highlights Off: open, manual sync, exit and sleep send no highlight request (stage 1 only)")
    text = book.body_text(2)
    start = text.index("Para 2.10:")
    quote = text[start:start + 48]
    seed = {"101": [{"id": 4242, "book_id": 101, "chapter_index": 2, "start_offset": start,
                     "end_offset": start + len(quote), "quote_text": quote, "quote_prefix": "", "quote_suffix": "",
                     "note": "e2e note", "color": "#ffff33", "added_at": "2026-01-02T03:04:05.000Z",
                     "updated_at": "2026-01-02T03:04:05.000Z"}]}
    runs = []

    # Open (automatic pull), the reader's "sync now" button, then exit.
    doc = b.store_json()
    doc["syncHighlights"] = False
    base = b.make_sd("s13a-highlights-off-reader", open_book=True, store=doc,
                     settings={"shortPwrBtn": 41, "longPwrBtn": 0})
    r = routes(get_route(b.remote_position(target, T_REMOTE), store="b101"), post_route(store="b101"))
    r["highlights"] = seed
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "4500:POWER", "9000:BACK", "15000:QUIT"],
                                   shots=[(12000, "home")])
    common_checks(res, log, reqs, code)
    runs.append(("reader", base, reqs))
    res.ok(any(x["method"] == "POST" for x in reqs), "positions still sync (a POST was sent)", str(req_summary(reqs)))

    # Sync and sleep on a long power press.
    doc = b.store_json(close_sync=1)
    doc["syncHighlights"] = False
    base = b.make_sd("s13b-highlights-off-sleep", open_book=True, store=doc,
                     settings={"shortPwrBtn": 0, "longPwrBtn": 42})
    r = routes(get_route(b.remote_position(target, T_REMOTE), store="b101"), post_route(store="b101"))
    r["highlights"] = seed
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "5000:POWER:1000", "12000:CONFIRM"],
                                   after_wake=["4000:QUIT"], timeout=40)
    common_checks(res, log, reqs, code)
    runs.append(("sleep", base, reqs))

    for name, base, reqs in runs:
        for line in req_summary(reqs):
            res.note("%s: %s" % (name, line))
        hreqs = b.highlight_requests(base)
        res.ok(not hreqs, "%s: no request to /api/user/highlights" % name, str(req_summary(hreqs)))
        res.ok(not hl_state_files(base), "%s: no highlight state files" % name, ",".join(hl_state_files(base)))
        synclog = b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or ""
        hl_lines = [l for l in synclog.splitlines() if "hl:" in l or " highlights " in l]
        res.ok(not hl_lines, "%s: sync.log has no highlight line" % name, "; ".join(hl_lines))
        res.ok(not any(quote.encode("utf-8") in open(p, "rb").read() for p in b.clipping_files(base)),
               "%s: nothing imported into the clippings" % name)
    return res


# Slow-device jump (the X4 Pro case, simulated): the internal heap is 140000 bytes, the radio holds 96000 of it
# while it is up (EPUB_TEXT_LAYOUT_MIN_FREE is 45056), and every laid-out page takes 1 s, so the target page
# of chapter 4 (page 16 at the simulator's default settings) is laid out 17 s after the jump.
SLOW_JUMP_ENV = {
    "CROSSINK_SIMULATOR_INTERNAL_FREE": "140000",
    "CROSSINK_SIM_WIFI_HEAP_BYTES": "96000",
    "CROSSINK_SIM_LAYOUT_MS_PER_PAGE": "1000",
}
BOOK_JSON = "/.crosspoint/bookfusion/book_%d.json" % b.BOOK_ID


def landed_states(snaps):
    out = []
    for t, text in snaps.get(BOOK_JSON, []):
        try:
            out.append((t, json.loads(text)))
        except ValueError:
            pass
    return out


def check_unread_landing(res, book, target, log, reqs, snaps, base):
    """Shared s14 checks: the jump settled on the target page, recorded it, and nothing was pushed."""
    t_off = target["sourceOffset"]
    landed = [l for l in jumps(log) if "Jump landed: spine=4" in l]
    res.ok(bool(landed), "the jump landed in chapter 4 ('Jump landed: spine=4 page=N')", "; ".join(jumps(log)))
    pages = [int(m.group(1)) for m in (re.search(r"page=(\d+)", l) for l in landed) if m]
    res.ok(bool(pages) and pages[-1] > 0, "landed past the chapter start (not page 0)", str(pages))
    states = landed_states(snaps)
    rec = next((d for _, d in states if d.get("syncedLocalCfi")), None)
    res.ok(rec is not None and rec.get("syncedCfi") == target["cfi"],
           "landing recorded: syncedLocalCfi set while syncedCfi = the remote cfi",
           json.dumps(rec) if rec else "no state with syncedLocalCfi")
    page_start = book.decode([rec["syncedLocalCfi"]])[0] if rec else None
    if page_start:
        res.note("landed page first word: %s -> spine %s sourceOffset %s (target %d)" % (
            rec["syncedLocalCfi"], page_start.get("spineIndex"), page_start.get("sourceOffset"), t_off))
    first_word = min(off for spine, off in book.encodes if spine == 4)
    res.ok(page_start is not None and page_start.get("spineIndex") == 4 and
           first_word < page_start.get("sourceOffset", -1) <= t_off,
           "the landed page starts in chapter 4 past its first page and at or before TARGETWORD",
           json.dumps(page_start) if page_start else "none")
    final = state(base)
    res.ok(final.get("syncedCfi") == target["cfi"] and not final.get("landPending") and not final.get("pending"),
           "final state: syncedCfi = remote cfi, no landPending, nothing pending", json.dumps(final))
    posts = [r for r in reqs if r["method"] == "POST"]
    res.ok(not posts, "closing without turning a page pushes nothing (no POST)", "; ".join(req_summary(posts)))
    return page_start


def s14_slow_jump(ctx):
    book = ctx["book"]
    target = ctx["target"]
    res = Result("s14", "Slow device, radio heap: the open jump into a chapter not laid out lands on the target "
                        "page and closing there pushes nothing")
    res_b = Result("s14b", "Slow device, the same jump with the highlight job on the kept radio (old radio "
                           "order): the jump's layout takes the radio back, there is no restart, the jump lands, "
                           "and the highlights run after it")
    t_off = target["sourceOffset"]

    # --- s14: the fixed order (radio off before the jump's chapter is laid out) ------------------------------
    base = b.make_sd("s14-slow-jump", open_book=True)
    r = routes(get_route(b.remote_position(target, T_REMOTE, 65.77)), post_route())
    env = dict(SLOW_JUMP_ENV)
    # Only if a low-heap restart happens anyway (the failure this scenario guards against): end the relaunch.
    env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT"] = "30000:BACK;38000:QUIT"
    code, log, reqs, snaps = b.run_sim(base, r, ["40000:BACK", "48000:QUIT"],
                                       shots=[(36000, "landed"), (46000, "home")], timeout=150, extra_env=env,
                                       watch=[BOOK_JSON])
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    res.ok(bool(b.grep(log, r"Simulated Wi-Fi heap: 96000 bytes held")), "the simulated radio heap was taken")
    res.ok(any("Jump: reopen spine=4" in l for l in jumps(log)), "reader reopened at spine 4 (chapter 4)",
           "; ".join(jumps(log)))
    res.ok(not b.grep(log, r"Low heap during|silent restarting"), "no low-heap layout abort, no silent restart",
           "; ".join(b.grep(log, r"Low heap during|silent restarting")))
    lines = log.splitlines()
    i_released = next((i for i, l in enumerate(lines) if "Simulated Wi-Fi heap released" in l), None)
    i_reopen = next((i for i, l in enumerate(lines) if "Jump: reopen spine=4" in l), None)
    i_layout = next((i for i, l in enumerate(lines) if i_reopen is not None and i > i_reopen and
                     re.search(r"Start incremental section build: spine=4|Create section start: spine=4", l)), None)
    res.ok(i_released is not None and i_reopen is not None and i_layout is not None and i_released < i_layout,
           "the radio went off before chapter 4 was laid out",
           "released@%s reopen@%s layout@%s" % (i_released, i_reopen, i_layout))
    page_start = check_unread_landing(res, book, target, log, reqs, snaps, base)
    methods = [(q["method"], q["route"]) for q in reqs]
    res.ok(methods == [("GET", "get")], "requests: the open pull GET only", str(methods))
    i_landed = next((i for i, l in enumerate(lines) if "Jump landed: spine=4" in l), None)
    i_hl = next((i for i, l in enumerate(lines) if re.search(r"\[BFSYNC\] .*highlights book=101 .*hl:", l)), None)
    res.ok(i_landed is not None and i_hl is not None and i_landed < i_hl,
           "the highlight follow-up ran after the landing (sync.log hl: line)",
           "landed@%s hl@%s" % (i_landed, i_hl))

    # Reopen (fast) and turn one page: the push is the next page, so the landed page held TARGETWORD.
    b.wait_pull_rate_limit(base)
    base2 = b.clone_sd(base, "s14-slow-jump-next", open_book=True)
    code2, log2, reqs2, _ = b.run_sim(base2, r, ["5000:DOWN", "6500:BACK", "14000:QUIT"],
                                      shots=[(4500, "reopened"), (6000, "next-page")])
    common_checks(res, log2, reqs2, code2)
    for line in req_summary(reqs2):
        res.note("reopen: " + line)
    res.ok(not jumps(log2), "reopen: the unchanged remote does not move the reader", "; ".join(jumps(log2)))
    posts = [q for q in reqs2 if q["method"] == "POST"]
    next_start = book.decode([posts[0]["json"]["cfi"]])[0] if posts and posts[0]["json"] else None
    res.ok(page_start is not None and next_start is not None and next_start.get("spineIndex") == 4 and
           page_start["sourceOffset"] <= t_off < next_start.get("sourceOffset", -1),
           "TARGETWORD (sourceOffset %d) lies on the landed page" % t_off,
           "page [%s, %s)" % (page_start and page_start.get("sourceOffset"),
                              next_start and next_start.get("sourceOffset")))
    res.note("screenshots: %s/shots/landed.png (shows 'TARGETWORD'), %s/shots/next-page.png" % (base, base2))

    # --- s14b: the old order (the radio kept for highlights while chapter 4 is laid out) ---------------------
    # Before "reading first" this layout ran short of memory and the reader restarted silently. Now the layout
    # stops the highlight job and switches its radio off first.
    base = b.make_sd("s14b-slow-jump-radio", open_book=True)
    r_b = routes(get_route(b.remote_position(target, T_REMOTE, 65.77)), post_route())
    r_b["highlights"] = {"101": []}
    r_b["highlight_dump"] = "highlights.json"
    env = dict(SLOW_JUMP_ENV)
    env["CROSSINK_SIM_BF_JUMP_KEEPS_RADIO"] = "1"
    # Reached only when the reader restarts (the failure this scenario guards against): end the relaunch.
    env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT"] = "32000:BACK;40000:QUIT"
    code, log, reqs, snaps = b.run_sim(base, r_b, ["45000:BACK", "53000:QUIT"], shots=[(40000, "landed")],
                                       timeout=150, extra_env=env, watch=[BOOK_JSON])
    common_checks(res_b, log, reqs, code)
    for line in req_summary(reqs):
        res_b.note(line)
    lines = log.splitlines()
    bad = b.grep(log, r"Low heap during|silent restarting|Silent restart|Resuming low-memory partial build|"
                      r"Jump not landed before the last restart")
    res_b.ok(not bad, "no low-heap layout abort, no silent restart, no re-landing", "; ".join(bad[:4]))
    i_reopen = next((i for i, l in enumerate(lines) if "Jump: reopen spine=4" in l), None)
    i_yield = next((i for i, l in enumerate(lines) if i_reopen is not None and i > i_reopen and
                    "Layout needs memory: BookFusion sync stopped" in l), None)
    i_off = next((i for i, l in enumerate(lines) if i_yield is not None and i > i_yield and
                  "Simulated Wi-Fi heap released" in l), None)
    i_layout = next((i for i, l in enumerate(lines) if i_reopen is not None and i > i_reopen and
                     re.search(r"Start incremental section build: spine=4|Create section start: spine=4", l)), None)
    res_b.ok(i_yield is not None and i_off is not None and i_layout is not None and i_off < i_layout,
             "the jump's layout stopped the highlight job and the radio went off before chapter 4 was laid out",
             "reopen@%s yield@%s off@%s layout@%s" % (i_reopen, i_yield, i_off, i_layout))
    check_unread_landing(res_b, book, target, log, reqs, snaps, base)
    synclog = b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or ""
    for line in synclog.splitlines():
        res_b.note("sync.log: " + line)
    res_b.ok(" highlights book=101 http=0 skip:layout " in synclog,
             "sync.log: the highlight job gave way to the layout (highlights skip:layout)")
    i_landed = next((i for i, l in enumerate(lines) if "Jump landed: spine=4" in l), None)
    i_hl = next((i for i, l in enumerate(lines) if re.search(r"\[BFSYNC\] .*highlights book=101 .*hl:list", l)), None)
    res_b.ok(i_landed is not None and i_hl is not None and i_landed < i_hl,
             "the highlights ran again after the landing (sync.log hl:list)", "landed@%s hl@%s" % (i_landed, i_hl))
    res_b.note("screenshot: %s/shots/landed.png (shows 'TARGETWORD')" % base)
    return [res, res_b]


# Heap split by a radio session (the X4 Pro case, simulated): 90000 bytes of internal heap whose largest block
# is 60000, the radio holds 30000 of it, and the session makes one small allocation that outlives it
# (CROSSINK_SIM_BF_SESSION_PIN_BYTES). With the session policy it goes to PSRAM; with the firmware before it
# (CROSSINK_SIM_BF_OLD_SESSION_POLICY=1) it lands in internal RAM right after the radio's buffers, so their
# release leaves two blocks of about 30000 (EPUB_TEXT_LAYOUT_MIN_MAX_ALLOC is 32768) and the background layout
# of the chapter waits for heap that never comes back.
HEAP_SPLIT_ENV = {
    "CROSSINK_SIMULATOR_INTERNAL_FREE": "90000",
    "CROSSINK_SIMULATOR_INTERNAL_LARGEST": "60000",
    "CROSSINK_SIM_WIFI_HEAP_BYTES": "30000",
    "CROSSINK_SIM_BF_SESSION_PIN_BYTES": "64",
    "CROSSINK_SIM_LAYOUT_MS_PER_PAGE": "1000",
}
RADIO_LINE = re.compile(r"(\w+) book=101 radio#(\d+) blk=(\d+)>(\d+)>(\d+) free=(\d+)>(\d+)>(\d+)"
                        r"(?: low=(\d+)/(\d+))?")


def radio_lines(base):
    synclog = b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or ""
    return [m.groups() for m in (RADIO_LINE.search(l) for l in synclog.splitlines()) if m], synclog


def persisted_pages(lines):
    return [int(m.group(1)) for m in (re.search(r"Suspended build: (\d+) pages persisted", l) for l in lines) if m]


def s15_heap_split(ctx):
    res = Result("s15", "Radio session heap: after the open pull and its highlights job the largest internal block "
                        "is whole again and the background layout of the chapter keeps running")
    res_b = Result("s15b", "The same session with the old placement (a session block left in internal RAM): the "
                           "split heap pauses the layout, the reader does not restart, and closing still delivers")
    # GET 404 (no remote position): no jump, the highlight follow-up runs at once on the kept radio. DOWN at 3 s
    # leaves the title page for chapter 1, laid out at 1 s per page after the radio is off.
    r = routes(get_route(status=404, body={"error": "not_found"}), post_route())
    r["highlights"] = {"101": []}
    r["highlight_dump"] = "highlights.json"

    # --- s15: the session policy ------------------------------------------------------------------------------
    base = b.make_sd("s15-heap-split", open_book=True)
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "14000:BACK", "22000:QUIT"], timeout=90,
                                   extra_env=dict(HEAP_SPLIT_ENV))
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    lines = log.splitlines()
    res.ok(bool(b.grep(log, r"Simulated session allocation: 64 bytes in PSRAM")),
           "the session's long-lived allocation went to PSRAM, not between the radio buffers")
    i_off = next((i for i, l in enumerate(lines) if "Radio session 1 off" in l), None)
    res.ok(i_off is not None and "largest internal block 60000 -> 60000" in lines[i_off],
           "radio off: the largest internal block is whole again (60000 -> 60000)",
           lines[i_off] if i_off is not None else "no 'Radio session 1 off' line")
    radio, synclog = radio_lines(base)
    for line in synclog.splitlines():
        res.note("sync.log: " + line)
    res.ok(bool(radio) and radio[0][0] == "highlights" and radio[0][2:5] == ("60000", "60000", "60000"),
           "sync.log: the session of the open pull and its highlights job logs blk=60000>60000>60000", str(radio))
    res.ok(" hl:list " in synclog, "the highlights job ran in that session (hl:list)")
    res.ok(bool(radio) and radio[0][8] is not None and int(radio[0][8]) <= int(radio[0][5]) - 30000 and
           int(radio[0][9]) <= int(radio[0][2]),
           "sync.log: low= is the lowest internal heap while the radio was on (the simulated Wi-Fi heap held)",
           str(radio[:1]))
    res.ok(len(radio) == 2 and radio[1][0] == "deliver" and radio[1][3] == "60000",
           "the close delivery is a second session, logged the same way", str(radio))
    after = lines[i_off:] if i_off is not None else lines
    paused = [l for l in after if "Pausing background section build" in l]
    res.ok(not paused, "no background layout pause after the session", "; ".join(paused))
    res.ok(not b.grep(log, r"heap split|Silent restart|heap_restart"), "no heap restart")
    pages = persisted_pages(after)
    res.ok(bool(pages) and pages[0] >= 5, "chapter 1 kept being laid out in the background (pages persisted on "
           "exit, 2 when it is paused)", str(pages))

    # --- s15b: the old placement (the firmware before the session policy) ------------------------------------
    # The fork's own "restart when the heap is split" safety net is gone (reading first: no restart the reader
    # did not ask for). The layout stays paused, the reader stays on its page, and the close delivery still runs.
    base = b.make_sd("s15b-heap-split-no-restart", open_book=True)
    env = dict(HEAP_SPLIT_ENV)
    env["CROSSINK_SIM_BF_OLD_SESSION_POLICY"] = "1"
    # Reached only when the reader restarts (the failure this scenario guards against): end the relaunch.
    env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT"] = "12000:BACK;20000:QUIT"
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "14000:BACK", "22000:QUIT"], timeout=120, extra_env=env)
    common_checks(res_b, log, reqs, code)
    for line in req_summary(reqs):
        res_b.note(line)
    lines = log.splitlines()
    res_b.ok(bool(b.grep(log, r"Simulated session allocation: 64 bytes in internal RAM")),
             "the session's long-lived allocation stayed in internal RAM (old placement)")
    radio, synclog = radio_lines(base)
    for line in synclog.splitlines():
        res_b.note("sync.log: " + line)
    res_b.ok(bool(radio) and radio[0][0] == "highlights" and radio[0][2:4] == ("60000", "30000") and
             int(radio[0][7]) >= 45056, "sync.log: blk=60000>30000 with free >= 45056 (split, not exhausted)",
             str(radio[:1]))
    res_b.ok(any("Pausing background section build: low heap (free=89936, maxAlloc=30000" in l for l in lines),
             "the split heap paused the background layout of chapter 1")
    bad = b.grep(log, r"Internal heap split|Silent restart|silent restarting|heap_restart")
    res_b.ok(not bad and "heap_restart" not in synclog, "the reader did not restart (no heap restart any more)",
             "; ".join(bad[:3]))
    res_b.ok(persisted_pages(lines) == [2], "the reader stayed on its page: the 2 pages laid out were kept on exit",
             str(persisted_pages(lines)))
    gets = [q for q in reqs if q["method"] == "GET"]
    hreqs = b.highlight_requests(base)
    res_b.ok(len(hreqs) == 1 and len(gets) == 2 and len(radio) == 2 and radio[1][0] == "deliver",
             "one open GET, one highlights search, then the close delivery (guard GET + POST)",
             "%s; %d highlight requests" % (req_summary(reqs), len(hreqs)))
    posts = [q for q in reqs if q["method"] == "POST"]
    res_b.ok(len(posts) == 1 and not state(base).get("pending"), "the page read is delivered on close (one POST)",
             "; ".join(req_summary(posts)))
    return [res, res_b]


def s16_heap_split_jump(ctx):
    """The split heap in the jump path. The open pull jumps into chapter 4, which is not laid out yet: the radio
    goes off for its layout and the highlights follow-up waits for the landing (s14). With the old placement the
    session leaves the heap split, so the layout of chapter 4 pauses for memory right after the landing. Reading
    first: the reader does not restart, and the automatic highlights follow-up does not start a radio session
    while the reader is short on memory (sync.log: highlights skip:low_memory, once). The pages turned after it
    are laid out one by one, and closing the book still delivers the position."""
    book = ctx["book"]
    target = ctx["target"]
    t_off = target["sourceOffset"]
    res = Result("s16", "Split heap after the open jump into a chapter not laid out: the jump lands, the reader "
                        "does not restart, no automatic radio session starts while it is short on memory, and "
                        "closing delivers the page read on to")
    base = b.make_sd("s16-heap-split-jump", open_book=True)
    r = routes(get_route(b.remote_position(target, T_REMOTE, 65.77)), post_route())
    r["highlights"] = {"101": []}
    r["highlight_dump"] = "highlights.json"
    env = dict(HEAP_SPLIT_ENV)
    env["CROSSINK_SIM_BF_OLD_SESSION_POLICY"] = "1"
    # Reached only when the reader restarts (the failure this scenario guards against): end the relaunch.
    env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT"] = "30000:BACK;38000:QUIT"
    script = ["45000:DOWN", "49000:DOWN", "60000:BACK", "68000:QUIT"]
    code, log, reqs, snaps = b.run_sim(base, r, script, shots=[(24000, "landed")], timeout=200, extra_env=env,
                                       watch=[BOOK_JSON])
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    lines = log.splitlines()
    radio, synclog = radio_lines(base)
    for line in synclog.splitlines():
        res.note("sync.log: " + line)
    res.ok(bool(radio) and radio[0][0] == "open" and radio[0][2:4] == ("60000", "30000"),
           "the open pull's session left the heap split (old placement: blk=60000>30000)", str(radio[:1]))
    bad = b.grep(log, r"Low heap during|silent restarting|Silent restart|Internal heap split|heap_restart")
    res.ok(not bad and "heap_restart" not in synclog, "no low-heap layout abort and no restart of any kind",
           "; ".join(bad[:4]))

    # The landing.
    landed = [int(m.group(1)) for m in (re.search(r"Jump landed: spine=4 page=(\d+)", l) for l in lines) if m]
    res.ok(len(landed) == 1 and landed[0] > 0, "the jump landed once in chapter 4, past its first page",
           "; ".join(jumps(log)))
    rec = next((d for _, d in landed_states(snaps) if d.get("syncedLocalCfi")), None)
    res.ok(rec is not None and rec.get("syncedCfi") == target["cfi"],
           "the landing was recorded (syncedLocalCfi) while syncedCfi is the remote cfi",
           json.dumps(rec) if rec else "no state with syncedLocalCfi")
    res.ok(any("Pausing background section build: low heap" in l for l in lines),
           "the split heap paused the layout of chapter 4")

    # Short on memory: no automatic radio session until the book closes.
    skips = [l for l in synclog.splitlines() if " highlights book=101 http=0 skip:low_memory " in l]
    res.ok(len(skips) == 1, "sync.log: the automatic highlights follow-up waits for memory (skip:low_memory, "
           "logged once)", "%d lines" % len(skips))
    hreqs = b.highlight_requests(base)
    res.ok(len(radio) == 2 and radio[1][0] == "deliver" and not hreqs,
           "no radio session between the open pull and the close delivery, no highlight request",
           "%s; %d highlight requests" % (str([x[0] for x in radio]), len(hreqs)))

    # The network: one pull, and the close delivery of the page read on to.
    gets = [q for q in reqs if q["method"] == "GET"]
    posts = [q for q in reqs if q["method"] == "POST"]
    res.ok(len(gets) == 2, "one open GET and the close guard GET", "%d GET" % len(gets))
    pushed = book.decode([posts[0]["json"]["cfi"]])[0] if len(posts) == 1 and posts[0].get("json") else None
    res.ok(pushed is not None and pushed.get("spineIndex") == 4 and pushed.get("sourceOffset", -1) > t_off,
           "one POST on close: a page of chapter 4 after the landed one (the page read on to, never the jump "
           "before it landed)", json.dumps(pushed) if pushed else "; ".join(req_summary(posts)))
    final = state(base)
    res.ok(bool(posts) and final.get("syncedCfi") == posts[-1]["json"]["cfi"] and not final.get("landPending") and
           not final.get("pending"), "final state: the pushed page is agreed, no landPending, nothing pending",
           json.dumps(final))
    res.note("screenshot: %s/shots/landed.png" % base)
    return [res]


def s17_page_turn_during_sync(ctx):
    res = Result("s17", "Reading first: a page turn into a chapter not laid out while the open sync holds the "
                        "radio stops the sync at once, the page is laid out without a restart, and the sync runs "
                        "again once the page turns have stopped")
    # The open pull's GET is answered after 8 s, so the radio (96000 of the 140000 bytes of internal heap) is
    # still up when DOWN at 3.5 s leaves the title page for chapter 1, which is not laid out: 44000 bytes are
    # free, under the 45056 the layout needs. A second DOWN at 6 s is a page turn while the retry waits.
    slow = {"status": 404, "body": {"error": "not_found"}, "delay_ms": 8000}
    fast = {"status": 404, "body": {"error": "not_found"}}
    r = routes(get_route(responses=[slow, fast]), post_route())
    r["highlights"] = {"101": []}
    r["highlight_dump"] = "highlights.json"
    base = b.make_sd("s17-page-turn-during-sync", open_book=True)
    env = dict(SLOW_JUMP_ENV)
    # Reached only when the reader restarts (the bug): end the relaunched run.
    env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT"] = "20000:BACK;28000:QUIT"
    code, log, reqs, _ = b.run_sim(base, r, ["3500:DOWN", "6000:DOWN", "30000:BACK", "38000:QUIT"],
                                   shots=[(9000, "page-turned")], timeout=120, extra_env=env)
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    lines = log.splitlines()
    synclog = b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or ""
    for line in synclog.splitlines():
        res.note("sync.log: " + line)

    def log_ms(i):
        m = re.match(r"\s*\[(\d+)\]", lines[i]) if i is not None else None
        return int(m.group(1)) if m else None

    def first(pattern, start=0):
        return next((i for i, l in enumerate(lines) if i >= start and re.search(pattern, l)), None)

    i_held = first(r"Simulated Wi-Fi heap: 96000 bytes held")
    i_layout = first(r"(Start incremental section build|Create section start): spine=1")
    res.ok(i_held is not None and i_layout is not None and i_held < i_layout,
           "the page turn into chapter 1 came while the open sync held the radio",
           "held@%s layout@%s" % (i_held, i_layout))
    bad = b.grep(log, r"Low heap during|silent restarting|Silent restart|Resuming low-memory partial build|"
                      r"showing last readable page")
    res.ok(not bad, "no low-heap layout abort, no silent restart, no 'last readable page'", "; ".join(bad[:4]))
    res.ok(not b.grep(log, r"heap_restart|Internal heap split"), "no heap restart")
    i_yield = first(r"\[BFSYNC\] Layout needs memory")
    i_released = first(r"Simulated Wi-Fi heap released")
    res.ok(i_yield is not None and i_released is not None and i_layout is not None and i_released < i_layout,
           "the sync gave way: the radio went off before chapter 1 was laid out",
           "yield@%s released@%s layout@%s" % (i_yield, i_released, i_layout))
    t_yield, t_released = log_ms(i_yield), log_ms(i_released)
    res.ok(t_yield is not None and t_released is not None and t_released - t_yield < 1000,
           "the radio was off within 1 s of the page turn (no 5 s wait)",
           "yield @%s ms, radio off @%s ms" % (t_yield, t_released))
    # The sync again, later.
    i_second = first(r"Simulated Wi-Fi heap: 96000 bytes held", (i_released or 0) + 1)
    res.ok(i_second is not None, "the sync ran again after the page turns (a second radio session)")
    t_second = log_ms(i_second)
    res.ok(t_second is not None and t_second >= 6000 + 4000,
           "the retry waited a few seconds after the last page turn (6.0 s)", "second session @%s ms" % t_second)
    gets = [q for q in reqs if q["method"] == "GET"]
    res.ok(any(q["status"] == 404 for q in gets) and len(gets) >= 2,
           "requests: the cut-off GET and the retried pull's GET", str([(q["method"], q["status"]) for q in reqs]))
    res.ok(bool(re.search(r" open book=101 http=0 .*layout", synclog)),
           "sync.log: the cut-off pull is logged as given up for the layout")
    res.ok(bool(re.search(r" open book=101 http=404 ", synclog)),
           "sync.log: the retried open pull got its answer (http=404: nothing on BookFusion yet)")
    final = state(base)
    posts = [q for q in reqs if q["method"] == "POST"]
    res.ok(len(posts) == 1 and not final.get("pending"),
           "closing the book pushed the page read on to (one POST, nothing pending)",
           "%d POST; %s" % (len(posts), json.dumps(final)))
    res.note("screenshot: %s/shots/page-turned.png" % base)
    return [res]


def s17b_page_turn_during_stuck_sync(ctx):
    """Task 1, the worst case of "reading comes first": the open sync is stuck (as in DNS or a TCP connect,
    which do not look at the cancel) with the radio holding 96000 of the 140000 bytes when a page turn needs a
    chapter laid out. The layout cannot take the radio at once: the page waits, for a bounded time, and the
    reader does not restart."""
    res = Result("s17b", "Reading first, stuck sync: a page turn into a chapter not laid out while the open sync "
                         "is stuck waits a bounded time (about 10 s here, 20 s at most), then the page is laid "
                         "out with no restart and the sync runs again later")
    fast = {"status": 404, "body": {"error": "not_found"}}
    r = routes(get_route(responses=[fast, fast, fast]), post_route())
    r["highlights"] = {"101": []}
    r["highlight_dump"] = "highlights.json"
    base = b.make_sd("s17b-page-turn-stuck-sync", open_book=True)
    env = dict(SLOW_JUMP_ENV)
    env["CROSSINK_SIM_BF_STUCK_MS"] = "12000"
    # Reached only when the reader restarts: end the relaunched run.
    env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT"] = "20000:BACK;28000:QUIT"
    code, log, reqs, _ = b.run_sim(base, r, ["3500:DOWN", "45000:BACK", "53000:QUIT"], timeout=120, extra_env=env)
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    lines = log.splitlines()

    def log_ms(i):
        m = re.match(r"\s*\[(\d+)\]", lines[i]) if i is not None else None
        return int(m.group(1)) if m else None

    def first(pattern, start=0):
        return next((i for i, l in enumerate(lines) if i >= start and re.search(pattern, l)), None)

    i_stuck = first(r"Simulated stuck request: 12000 ms")
    i_yield = first(r"\[BFSYNC\] Layout needs memory")
    res.ok(i_stuck is not None and i_yield is not None and i_stuck < i_yield,
           "the page turn came while the open sync was stuck with the radio on",
           "stuck@%s yield@%s" % (i_stuck, i_yield))
    for line in b.grep(log, r"Radio (off for the layout|still on) after|Low heap during"):
        res.note("log: " + line[:200])
    bad = b.grep(log, r"silent restarting|Silent restart|Resuming low-memory partial build|"
                      r"showing last readable page|heap_restart|Internal heap split")
    res.ok(not bad, "no silent restart, no 'last readable page', no heap restart", "; ".join(bad[:4]))
    i_released = first(r"Simulated Wi-Fi heap released", i_yield or 0)
    i_layout = first(r"primary section cache built: spine=1 ", i_released or 0)
    res.ok(i_released is not None and i_layout is not None,
           "chapter 1 was laid out once the radio was off", "released@%s built@%s" % (i_released, i_layout))
    t_yield, t_layout = log_ms(i_yield), log_ms(i_layout)
    res.ok(t_yield is not None and t_layout is not None and t_layout - t_yield <= 21000,
           "the page waited a bounded time for the stuck sync (20 s at most, plus the layout itself)",
           "page turn @%s ms, chapter laid out @%s ms" % (t_yield, t_layout))
    i_second = first(r"Simulated Wi-Fi heap: 96000 bytes held", (i_released or 0) + 1)
    res.ok(i_second is not None, "the sync ran again after the page turns (a second radio session)")
    posts = [q for q in reqs if q["method"] == "POST"]
    res.ok(len(posts) == 1 and not state(base).get("pending"),
           "closing the book pushed the page read on to (one POST, nothing pending)", "; ".join(req_summary(reqs)))
    return [res]


def s18_cut_off_sync(ctx):
    res = Result("s18", "A sync job that does not stop in time (stuck as in DNS or a TCP connect): it is cut off "
                        "after one 5 s wait, later steps do not wait again, Wi-Fi goes off when the job ends, and "
                        "the next open pulls again")
    # The first request of the boot is stuck for 14 s without looking at the cancel (simulator knob). BACK at
    # 4 s closes the book: one 5 s wait, then the radio is revoked. The book is opened and closed again while
    # the job is still stuck (no second wait). When the job ends (~15 s) nobody has taken its radio, so it is
    # switched off. The third open (18 s) pulls: the cut-off pull did not use up the 20 s limit.
    r = routes(get_route(status=404, body={"error": "not_found"}), post_route())
    r["highlights"] = {"101": []}
    r["highlight_dump"] = "highlights.json"
    base = b.make_sd("s18-cut-off-sync", open_book=True)
    env = {"CROSSINK_SIMULATOR_INTERNAL_FREE": "140000", "CROSSINK_SIM_WIFI_HEAP_BYTES": "20000",
           "CROSSINK_SIM_BF_STUCK_MS": "14000"}
    script = ["4000:BACK", "10500:" + TAP_HOME_BOOK, "12500:BACK", "18000:" + TAP_HOME_BOOK, "23000:BACK",
              "30000:QUIT"]
    code, log, reqs, _ = b.run_sim(base, r, script, timeout=120, extra_env=env)
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    lines = log.splitlines()
    synclog = b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or ""
    for line in synclog.splitlines():
        res.note("sync.log: " + line)

    def log_ms(i):
        m = re.match(r"\s*\[(\d+)\]", lines[i]) if i is not None else None
        return int(m.group(1)) if m else None

    def find(pattern, start=0):
        return next((i for i, l in enumerate(lines) if i >= start and re.search(pattern, l)), None)

    i_stuck = find(r"Simulated stuck request: 14000 ms")
    i_over = find(r"Simulated stuck request over")
    res.ok(i_stuck is not None and i_over is not None, "the open pull's request was stuck for 14 s")
    revoked = [i for i, l in enumerate(lines) if "Sync worker still busy after cancel: radio revoked" in l]
    res.ok(len(revoked) == 1 and i_over is not None and revoked[0] < i_over,
           "closing the book cut the job off after one wait (radio revoked once)", "%d times" % len(revoked))
    res.ok(synclog.count(" skip:cancel_timeout ") == 1, "sync.log: one cancel_timeout line")
    i_again = find(r"Sync job already cut off: not waiting again")
    res.ok(i_again is not None and i_over is not None and revoked and revoked[0] < i_again < i_over,
           "the second close, with the job still stuck, did not wait again", "again@%s over@%s" % (i_again, i_over))
    i_exit2 = find(r"reader exit after caches", i_again or 0)
    t_again, t_exit2 = log_ms(i_again), log_ms(i_exit2)
    res.ok(t_again is not None and t_exit2 is not None and t_exit2 - t_again < 1000,
           "the second close took under 1 s (it was 5 s more)", "cancel @%s ms, reader exit @%s ms" % (t_again, t_exit2))
    # Wi-Fi off once the cut-off job has ended.
    i_orphan = find(r"Radio of a cut-off sync job switched off", i_over or 0)
    i_released = find(r"Simulated Wi-Fi heap released", i_over or 0)
    res.ok(i_orphan is not None and i_released is not None and i_orphan < i_released,
           "when the cut-off job ended, its radio was switched off",
           "over@%s off@%s released@%s" % (i_over, i_orphan, i_released))
    t_over, t_released = log_ms(i_over), log_ms(i_released)
    res.ok(t_over is not None and t_released is not None and t_released - t_over < 2000,
           "within 2 s of the job's end", "job over @%s ms, radio off @%s ms" % (t_over, t_released))
    # The next open: its own radio session, a pull with an answer, the radio off again.
    held = [i for i, l in enumerate(lines) if "Simulated Wi-Fi heap: 20000 bytes held" in l]
    released = [i for i, l in enumerate(lines) if "Simulated Wi-Fi heap released" in l]
    res.ok(len(held) >= 2 and len(held) == len(released) and held[-1] < released[-1],
           "the next open connected Wi-Fi itself and switched it off again (every session ended with the radio "
           "off)", "held %s released %s" % (held, released))
    res.ok(bool(re.search(r" open book=101 http=404 ", synclog)),
           "the third open pulled at once: the cut-off pull did not use up the 20 s limit",
           "; ".join(l for l in synclog.splitlines() if " open " in l))
    return [res]


def s19_stalled_jump(ctx):
    """A-H2. The layout stalls short of the jump's target (simulator knob: the reader shows the page 3 pages
    before the one the jump put on screen and the refine is told the target is not laid out yet, so the 20 s
    refine window runs out with no new page). The page shown must not be recorded as the landing: the jump
    stays open, closing the book there pushes nothing, and the next open goes to the target."""
    book = ctx["book"]
    target = ctx["target"]
    t_off = target["sourceOffset"]
    res = Result("s19", "A jump whose layout stalls short of the target stays open: the stalled page is not "
                        "recorded, closing there pushes nothing, and the next open finishes the jump")
    res_b = Result("s19b", "A page turn after a stalled jump ends it: the page read on to is pushed")
    res_c = Result("s19c", "A page turn after a stalled jump ends it on the SD card at once: after a session "
                           "that ends with no close, the next open does not jump back and its page is pushed")
    stall_env = {"CROSSINK_SIM_BF_JUMP_STALL_PAGES": "3"}

    def stalled_page(log):
        m = None
        for line in log.splitlines():
            m = re.search(r"Jump refine stopped: .*spine=(\d+) page=(\d+)", line) or m
        return (int(m.group(1)), int(m.group(2))) if m else None

    # --- s19: stall, close without a page turn, reopen -----------------------------------------------------
    base = b.make_sd("s19-stalled-jump", open_book=True)
    r = routes(get_route(b.remote_position(target, T_REMOTE, 65.77)), post_route())
    code, log, reqs, snaps = b.run_sim(base, r, ["30000:BACK", "38000:QUIT"], shots=[(28000, "stalled")],
                                       timeout=120, extra_env=stall_env, watch=[BOOK_JSON])
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    res.ok(any("Jump: reopen spine=4" in l for l in jumps(log)), "the open pull jumped into chapter 4",
           "; ".join(jumps(log)))
    stopped = b.grep(log, r"Jump refine stopped")
    res.ok(len(stopped) == 1, "the refine stopped once after 20 s without a new page", "; ".join(stopped))
    where = stalled_page(log)
    res.ok(where is not None and where[0] == 4, "the stalled page is in chapter 4", str(where))
    res.ok(not b.grep(log, r"Jump landed"), "the stalled page was not taken for the landing (no 'Jump landed')",
           "; ".join(b.grep(log, r"Jump landed")))
    recorded = [d for _, d in landed_states(snaps) if d.get("syncedLocalCfi")]
    res.ok(not recorded, "no state ever recorded the stalled page (syncedLocalCfi)",
           json.dumps(recorded[0]) if recorded else "")
    st = state(base)
    res.ok(st.get("syncedCfi") == target["cfi"] and st.get("landPending") is True and not st.get("pending") and
           not st.get("syncedLocalCfi"),
           "after closing: syncedCfi = remote cfi, landPending kept, nothing pending", json.dumps(st))
    methods = [(q["method"], q["route"]) for q in reqs]
    res.ok(methods == [("GET", "get")], "closing on the stalled page sent nothing (the open GET only)", str(methods))
    res.ok(pending_ids(base) == [], "pending.json is empty", str(pending_ids(base)))

    # Reopen with a layout that does not stall: the jump is finished without the network deciding it.
    b.wait_pull_rate_limit(base)
    base2 = b.clone_sd(base, "s19-stalled-jump-reopen", open_book=True)
    code2, log2, reqs2, snaps2 = b.run_sim(base2, r, ["9000:BACK", "17000:QUIT"], shots=[(8000, "landed")],
                                           watch=[BOOK_JSON])
    common_checks(res, log2, reqs2, code2)
    for line in req_summary(reqs2):
        res.note("reopen: " + line)
    res.ok(bool(b.grep(log2, r"Jump not landed before the last restart: back to spine=4")),
           "reopen: the open jump is taken up again (back to chapter 4)", "; ".join(jumps(log2)))
    landed = [l for l in jumps(log2) if "Jump landed: spine=4" in l]
    res.ok(len(landed) == 1, "reopen: the jump landed", "; ".join(jumps(log2)))
    st2 = state(base2)
    res.ok(st2.get("syncedCfi") == target["cfi"] and not st2.get("landPending") and not st2.get("pending") and
           bool(st2.get("syncedLocalCfi")),
           "reopen: the landing is recorded (syncedLocalCfi), landPending cleared, nothing pending",
           json.dumps(st2))
    page_start = book.decode([st2["syncedLocalCfi"]])[0] if st2.get("syncedLocalCfi") else None
    res.ok(page_start is not None and page_start.get("spineIndex") == 4 and
           page_start.get("sourceOffset", t_off + 1) <= t_off,
           "reopen: the landed page starts in chapter 4 at or before TARGETWORD",
           json.dumps(page_start) if page_start else "none")
    m = re.search(r"page=(\d+)", landed[0]) if landed else None
    res.ok(m is not None and where is not None and int(m.group(1)) == where[1] + 3,
           "reopen: the landed page is 3 pages past the stalled one (the page of the target)",
           "stalled %s, landed %s" % (where, m.group(1) if m else None))
    posts = [q for q in reqs2 if q["method"] == "POST"]
    res.ok(not posts, "reopen: closing on the landed page pushes nothing", "; ".join(req_summary(posts)))

    # Reopen once more and turn one page: the push is the page after the landed one, so that one held the target.
    b.wait_pull_rate_limit(base2)
    base3 = b.clone_sd(base2, "s19-stalled-jump-next", open_book=True)
    code3, log3, reqs3, _ = b.run_sim(base3, r, ["5000:DOWN", "6500:BACK", "14000:QUIT"])
    common_checks(res, log3, reqs3, code3)
    res.ok(not jumps(log3), "second reopen: nothing moves the reader", "; ".join(jumps(log3)))
    posts = [q for q in reqs3 if q["method"] == "POST"]
    next_start = book.decode([posts[0]["json"]["cfi"]])[0] if posts and posts[0]["json"] else None
    res.ok(page_start is not None and next_start is not None and next_start.get("spineIndex") == 4 and
           page_start["sourceOffset"] <= t_off < next_start.get("sourceOffset", -1),
           "TARGETWORD (sourceOffset %d) lies on the landed page" % t_off,
           "page [%s, %s)" % (page_start and page_start.get("sourceOffset"),
                              next_start and next_start.get("sourceOffset")))
    res.note("screenshots: %s/shots/stalled.png, %s/shots/landed.png (shows 'TARGETWORD')" % (base, base2))

    # --- s19b: stall, then a page turn: the user reads on from the stalled page ---------------------------
    base = b.make_sd("s19b-stalled-jump-turn", open_book=True)
    code, log, reqs, snaps = b.run_sim(base, r, ["30000:DOWN", "33000:BACK", "41000:QUIT"], timeout=120,
                                       extra_env=stall_env, watch=[BOOK_JSON])
    common_checks(res_b, log, reqs, code)
    for line in req_summary(reqs):
        res_b.note(line)
    res_b.ok(len(b.grep(log, r"Jump refine stopped")) == 1 and not b.grep(log, r"Jump landed"),
             "the jump stalled and was not recorded as landed", "; ".join(jumps(log)))
    posts = [q for q in reqs if q["method"] == "POST"]
    pushed = book.decode([posts[0]["json"]["cfi"]])[0] if len(posts) == 1 and posts[0].get("json") else None
    first_word = min(off for spine, off in book.encodes if spine == 4)
    res_b.ok(pushed is not None and pushed.get("spineIndex") == 4 and
             first_word < pushed.get("sourceOffset", -1) < t_off,
             "one POST on close: the page read on to, in chapter 4 before TARGETWORD (2 pages short of it)",
             json.dumps(pushed) if pushed else "; ".join(req_summary(posts)))
    st = state(base)
    res_b.ok(bool(posts) and st.get("syncedCfi") == posts[-1]["json"]["cfi"] and not st.get("landPending") and
             not st.get("pending"), "final state: the pushed page is agreed, no landPending, nothing pending",
             json.dumps(st))

    # --- s19c: stall, the user reads on, then the session ends with no close (crash, power loss, restart) ----
    # The simulator quits inside the reader: no capture runs. The page turn alone must end the open jump on
    # the SD card, or the next open goes back to the BookFusion position and drops the pages read since.
    base = b.make_sd("s19c-stalled-jump-read-on", open_book=True)
    turns = ["%d:DOWN" % t for t in (30000, 32000, 34000, 36000, 38000, 40000)]
    code, log, reqs, snaps = b.run_sim(base, r, turns + ["43000:QUIT"], timeout=120, extra_env=stall_env,
                                       watch=[BOOK_JSON])
    for line in req_summary(reqs):
        res_c.note(line)
    where = stalled_page(log)
    res_c.ok(len(b.grep(log, r"Jump refine stopped")) == 1 and where is not None and where[0] == 4 and
             not b.grep(log, r"Jump landed"), "the jump stalled in chapter 4 and was not recorded as landed",
             "; ".join(jumps(log)))
    res_c.ok([(q["method"], q["route"]) for q in reqs] == [("GET", "get")],
             "the session ended inside the reader: nothing was captured or sent (the open GET only)",
             "; ".join(req_summary(reqs)))
    res_c.ok(len(b.grep(log, r"Stalled jump ended by a page turn")) == 1,
             "the first page turn after the stall ended the open jump, once",
             "; ".join(b.grep(log, r"Stalled jump ended")))
    st = state(base)
    res_c.ok(st.get("syncedCfi") == target["cfi"] and not st.get("landPending") and not st.get("pending") and
             not st.get("syncedLocalCfi"),
             "saved before the session ended: landPending cleared, the stalled page not recorded",
             json.dumps(st))

    b.wait_pull_rate_limit(base)
    base2 = b.clone_sd(base, "s19c-stalled-jump-read-on-reopen", open_book=True)
    code2, log2, reqs2, _ = b.run_sim(base2, r, ["9000:BACK", "17000:QUIT"])
    common_checks(res_c, log2, reqs2, code2)
    for line in req_summary(reqs2):
        res_c.note("reopen: " + line)
    res_c.ok(not jumps(log2), "reopen: BookFusion does not move the reader (no jump back to its position)",
             "; ".join(jumps(log2)))
    posts = [q for q in reqs2 if q["method"] == "POST"]
    pushed = book.decode([posts[0]["json"]["cfi"]])[0] if len(posts) == 1 and posts[0].get("json") else None
    # Which page that is belongs to the reader: its own progress file is saved with a delay, so a session
    # that ends with no close can reopen some pages back.
    res_c.ok(pushed is not None and pushed.get("spineIndex") == 4,
             "reopen: closing sends the page the reader reopened on (chapter 4), as after any page turn",
             json.dumps(pushed) if pushed else "; ".join(req_summary(posts)))
    st2 = state(base2)
    res_c.ok(bool(posts) and st2.get("syncedCfi") == posts[-1]["json"]["cfi"] and not st2.get("landPending") and
             not st2.get("pending"), "reopen: the pushed page is agreed, no landPending, nothing pending",
             json.dumps(st2))
    return [res, res_b, res_c]


def s20_resend_unsent(ctx):
    """A-M1 / B-H3. A delivery cut short is sent again when Home is next in front, and after a restart."""
    res = Result("s20", "File Transfer opened right after closing a book cuts the delivery; back on Home the "
                        "position is delivered at once, without a sleep or another book close")
    res_b = Result("s20b", "A delivery lost to a restart (File Transfer restarts the device) is sent on the first "
                           "Home after the boot")
    res_c = Result("s20c", "Nothing unsent: Home sends no request at boot; a push held back by a conflict is not "
                           "sent again from Home")
    not_found = {"status": 404, "body": {"error": "not_found"}}
    slow_guard = {"status": 404, "body": {"error": "not_found"}, "delay_ms": 6000}
    settings = {"shortPwrBtn": 13, "longPwrBtn": 0}  # short power press = File Transfer

    def deliveries(base):
        text = b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or ""
        return [l for l in text.splitlines() if " deliver " in l]

    # --- s20: in one session --------------------------------------------------------------------------------
    # The open pull gets 404 (nothing on BookFusion). One page forward, Back at 5.5 s: the close delivery's
    # guard GET is answered after 6 s. The power button at 7.5 s opens File Transfer (its mode list), which
    # takes the radio: the delivery is cancelled. Back at 10.5 s returns to Home.
    base = b.make_sd("s20-file-transfer", open_book=True, settings=settings)
    r = routes(get_route(responses=[not_found, slow_guard, not_found]), post_route())
    r["highlights"] = {"101": []}
    r["highlight_dump"] = "highlights.json"
    # After a restart (only if File Transfer restarts the simulator on the way back): wait on Home, then end.
    env = {"CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT": "12000:QUIT"}
    code, log, reqs, _ = b.run_sim(base, r, ["4000:DOWN", "5500:BACK", "7500:POWER", "10500:BACK", "20000:QUIT"],
                                   shots=[(9500, "file-transfer"), (18000, "home")], timeout=90, extra_env=env)
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    for line in deliveries(base):
        res.note("sync.log: " + line)
    lines = log.splitlines()

    def find(pattern, start=0):
        return next((i for i, l in enumerate(lines) if i >= start and re.search(pattern, l)), None)

    i_home = find(r"Entering activity: Home")
    i_ft = find(r"Entering activity: CrossPointWebServer", i_home or 0)
    res.ok(i_home is not None and i_ft is not None, "the book was closed to Home and File Transfer opened after it",
           "home@%s file transfer@%s" % (i_home, i_ft))
    posts = [q for q in reqs if q["method"] == "POST"]
    i_home2 = find(r"Entering activity: Home", (i_ft or 0) + 1)
    res.ok(i_home2 is not None, "Back returned to Home")
    i_resend = find(r"\[BFSYNC\] Home in front: unsent work is delivered", i_ft or 0)
    res.ok(i_resend is not None, "back on Home the unsent position was found and its delivery started")
    res.ok(len(posts) == 1, "the position was delivered: one POST", "; ".join(req_summary(reqs)))
    st = state(base)
    res.ok(bool(posts) and st.get("syncedCfi") == posts[0]["json"]["cfi"] and not st.get("pending") and
           pending_ids(base) == [], "final state: the pushed page is agreed, nothing pending", json.dumps(st))
    res.ok(any(" http=200 synced " in l for l in deliveries(base)), "sync.log: deliver ... synced",
           "; ".join(deliveries(base)))
    res.ok(not b.grep(log, r"Entering activity: Sleep"), "no sleep was needed")

    # --- s20b: the delivery lost to a restart, sent at the next boot ---------------------------------------
    # The same close, but the simulator ends 1.5 s into the delivery (as the restart into File Transfer does:
    # it cancels the job and reboots). The next boot starts on Home with no input at all.
    base = b.make_sd("s20b-restart-cut", open_book=True)
    r = routes(get_route(responses=[not_found, slow_guard, not_found]), post_route())
    r["highlights"] = {"101": []}
    r["highlight_dump"] = "highlights.json"
    code, log, reqs, _ = b.run_sim(base, r, ["4000:DOWN", "5500:BACK", "7000:QUIT"], timeout=60)
    res_b.ok(code == 0, "first run ended", "exit %d" % code)
    st = state(base)
    local = (st.get("pending") or {}).get("cfi")
    res_b.ok(bool(local) and pending_ids(base) == ["101"] and not any(q["method"] == "POST" for q in reqs),
             "the restart cut the delivery: the position is still pending, no POST", json.dumps(st.get("pending")))
    base2 = b.clone_sd(base, "s20b-boot-resend", open_book=False)
    r2 = routes(get_route(status=404, body={"error": "not_found"}), post_route())
    r2["highlights"] = {"101": []}
    r2["highlight_dump"] = "highlights.json"
    code, log, reqs, _ = b.run_sim(base2, r2, ["12000:QUIT"], shots=[(10000, "home")], timeout=60)
    common_checks(res_b, log, reqs, code)
    for line in req_summary(reqs):
        res_b.note("boot: " + line)
    res_b.ok(bool(b.grep(log, r"\[BFSYNC\] Home in front: unsent work is delivered")),
             "boot: Home found the unsent position")
    res_b.ok([q["method"] for q in reqs] == ["GET", "POST"], "boot: guard GET + POST with no key pressed",
             str([q["method"] for q in reqs]))
    post = next((q for q in reqs if q["method"] == "POST"), None)
    res_b.ok(post is not None and (post["json"] or {}).get("cfi") == local, "boot: the pending position is the one sent")
    st = state(base2)
    res_b.ok("pending" not in st and pending_ids(base2) == [], "boot: nothing pending afterwards", json.dumps(st))

    # --- s20c: no loop, no needless radio ------------------------------------------------------------------
    # Booting the synced card again: nothing is unsent, so Home sends nothing and starts no radio session.
    base3 = b.clone_sd(base2, "s20c-boot-nothing", open_book=False)
    code, log, reqs, _ = b.run_sim(base3, r2, ["8000:QUIT"], timeout=60)
    common_checks(res_c, log, reqs, code)
    res_c.ok(not reqs and not b.grep(log, r"Home in front: unsent work"), "nothing unsent: no request at boot",
             "; ".join(req_summary(reqs)))
    # A pending push held back by a conflict (BookFusion has a newer write): Home leaves it for the next open.
    base4 = b.clone_sd(base, "s20c-boot-conflict", open_book=False)
    path = os.path.join(base4, "sd", ".crosspoint", "bookfusion", "book_%d.json" % b.BOOK_ID)
    doc = json.load(open(path))
    doc["conflict"] = True
    b.write_json(path, doc)
    code, log, reqs, _ = b.run_sim(base4, r2, ["8000:QUIT"], timeout=60)
    common_checks(res_c, log, reqs, code)
    st = state(base4)
    res_c.ok(not reqs and bool((st.get("pending") or {}).get("cfi")),
             "conflict: no request from Home, the push stays pending for the next open",
             "; ".join(req_summary(reqs)) + " " + json.dumps(st.get("pending")))
    return [res, res_b, res_c]


def s21_sleep_with_stuck_job(ctx):
    """A-H8 / B-M5. Sleep while a sync job is stuck (as in DNS or a TCP connect): the job is waited for once
    (5 s), not again by the reader's exit and by the sleep delivery, and the unsent position stays queued."""
    res = Result("s21", "Sleep while a sync job is stuck: one 5 s wait in all, the position stays queued and "
                        "is sent after the wake")
    # The first request of each boot is stuck for 14 s (simulator knob). DOWN at 2 s turns a page (its layout
    # stops the pull, which does not notice). SLEEP at 5 s: one wait, then the radio is revoked; the reader's
    # exit captures the page and the sleep delivery finds the worker still busy. Wake at 30 s: the open pull
    # sends the queued position first.
    r = routes(get_route(status=404, body={"error": "not_found"}), post_route())
    r["highlights"] = {"101": []}
    r["highlight_dump"] = "highlights.json"
    base = b.make_sd("s21-sleep-stuck-job", open_book=True)
    env = {"CROSSINK_SIM_BF_STUCK_MS": "14000"}
    code, log, reqs, _ = b.run_sim(base, r, ["2000:DOWN", "5000:SLEEP", "30000:CONFIRM"], after_wake=["22000:QUIT"],
                                   timeout=120, extra_env=env)
    common_checks(res, log, reqs, code)
    for line in req_summary(reqs):
        res.note(line)
    synclog = b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or ""
    for line in synclog.splitlines():
        res.note("sync.log: " + line)
    boots = log.split("Render task started")
    first = (boots[1] if len(boots) > 1 else log).splitlines()

    def log_ms(line):
        m = re.match(r"\s*\[(\d+)\]", line or "")
        return int(m.group(1)) if m else None

    def find(pattern):
        return next((l for l in first if re.search(pattern, l)), None)

    revoked = [l for l in first if "Sync worker still busy after cancel: radio revoked" in l]
    res.ok(len(revoked) == 1, "going to sleep cut the stuck job off after one wait (radio revoked once)",
           "%d times" % len(revoked))
    again = [l for l in first if "Sync job already cut off: not waiting again" in l]
    res.ok(len(again) >= 1, "the later steps of the sleep (reader exit, sleep delivery) did not wait again",
           "%d times" % len(again))
    busy = find(r"deliver book=0 http=0 skip:busy_after_cancel")
    res.ok(busy is not None and synclog.count(" skip:busy_after_cancel ") == 1,
           "sync.log: the sleep delivery was skipped once (the worker was still busy)")
    t_revoked, t_busy = log_ms(revoked[0] if revoked else None), log_ms(busy)
    res.ok(t_revoked is not None and t_busy is not None and t_busy - t_revoked < 1500,
           "from the cut-off to the skipped sleep delivery: under 1.5 s (it was 5 s more per step)",
           "revoked @%s ms, sleep delivery skipped @%s ms" % (t_revoked, t_busy))
    res.ok(t_busy is not None and t_busy < 5000 + 5000 + 2000, "the device was on its way to sleep within 7 s of "
           "the key", "sleep delivery decided @%s ms (key at 5000)" % t_busy)
    # After the wake: the queued position goes out with the open pull.
    posts = [q for q in reqs if q["method"] == "POST"]
    st = state(base)
    res.ok(len(posts) == 1 and not st.get("pending") and pending_ids(base) == [] and
           st.get("syncedCfi") == posts[0]["json"]["cfi"],
           "after the wake the queued position was sent (one POST, nothing pending)",
           "%d POST; %s" % (len(posts), json.dumps(st)))
    return [res]


import hl_scenarios  # noqa: E402  (stage-2 scenarios h01-h11; s13 covers "Highlights & notes" Off)

# Images left out for low memory (the X4 Pro after a Wi-Fi session, simulated: plenty of free internal heap
# whose largest block, 40000, is under the 48 KiB a PNG is admitted with). The layout leaves the chapter's
# images out and its finished layout stays on the SD card: before the fix for good.
IMAGE_LOW_ENV = {"CROSSINK_SIMULATOR_INTERNAL_FREE": "140000", "CROSSINK_SIMULATOR_INTERNAL_LARGEST": "40000"}
IMAGE_AGAIN = r"Laying out spine (\d+) again: its images were left out"


def image_marks(base):
    """Layouts on the SD card marked as built without their images (spine numbers)."""
    root = os.path.join(base, "sd")
    return sorted(int(f.split(".")[0]) for _, _, files in os.walk(root) for f in files if f.endswith(".bin.noimg"))


def dark_pixels(bmp):
    sys.path.insert(0, HERE)
    from bmp2png import read_bmp
    _, _, rows = read_bmp(bmp)
    return sum(1 for row in rows for x in range(0, len(row), 3) if row[x] + row[x + 1] + row[x + 2] < 3 * 96)


def s22_images_return(ctx):
    res = Result("s22", "Images left out for low memory: the chapter is marked, kept as it is while memory stays "
                        "low, and laid out again with its images once they fit, at the same place in the text")
    res_b = Result("s22b", "The same on the title page: the picture is back on the page after the next open")
    epub = b.fixture_image_epub()
    book = b.FixtureBook(epub, BFPOS)
    r = routes(get_route(status=404, body={"error": "not_found"}), post_route())
    r["highlights"] = {"101": []}

    # --- phase 1, low memory: the title page, all of chapter 1, into chapter 2 and three pages back ------------
    base = b.make_sd("s22-images", open_book=True, epub=epub)
    script = ["3000:DOWN"] + ["%d:DOWN" % (4000 + 500 * i) for i in range(30)]
    script += ["19800:UP", "20600:UP", "21400:UP", "23700:BACK", "31200:QUIT"]
    code, log, reqs, _ = b.run_sim(base, r, script, timeout=120, extra_env=dict(IMAGE_LOW_ENV))
    res.ok(code == 0, "phase 1 (low memory) ran to its end", "exit %s" % code)
    left_out = b.grep(log, r"Low heap for inline image .*suppressing images/figure\.png")
    res.ok(len(left_out) >= 2, "the layout left the picture out of the title page and of chapter 1",
           "%d 'suppressing' lines" % len(left_out))
    res.ok(image_marks(base) == [0, 1], "both finished layouts are marked on the SD card", str(image_marks(base)))
    res.ok(not b.grep(log, IMAGE_AGAIN), "nothing is laid out again while memory is low")
    posts = [q for q in reqs if q["method"] == "POST"]
    sent = [json.loads(q["body"]) for q in posts]
    res.ok(len(sent) == 1 and sent[0].get("chapter_index") == 1,
           "the reader was closed in chapter 1 (the position sent)", "; ".join(req_summary(posts)))
    cfi_before = sent[0].get("cfi") if sent else None

    # --- phase 2, memory still low: reading comes first, the layout on the card is used as it is ---------------
    b.set_open_book(base, True)
    code, log, reqs, _ = b.run_sim(base, r, ["5000:QUIT"], timeout=60, extra_env=dict(IMAGE_LOW_ENV))
    res.ok(code == 0 and not b.grep(log, IMAGE_AGAIN) and not b.grep(log, r"Cache not found, building\.\.\."),
           "reopened with low memory: the chapter is not laid out again", "exit %s" % code)
    res.ok(bool(b.grep(log, r"Images of spine 1 stay left out for now .*admitted=0")),
           "the reader saw the mark and waited for memory")
    res.ok(image_marks(base) == [0, 1], "the marks stay", str(image_marks(base)))
    placed_low = b.grep(log, r"Resolved visible text offset \d+ to page \d+")

    # --- phase 3, memory is back: chapter 1 is laid out again with its picture, at the same place --------------
    b.set_open_book(base, True)
    code, log, reqs, _ = b.run_sim(base, r, ["6000:BACK", "14000:QUIT"], timeout=60)
    again = [int(m.group(1)) for m in (re.search(IMAGE_AGAIN, l) for l in log.splitlines()) if m]
    res.ok(code == 0 and again == [1], "reopened with memory for images: chapter 1 is laid out again, once",
           "exit %s, spines %s" % (code, again))
    res.ok(not b.grep(log, r"suppressing images/figure\.png"), "this time the picture is not left out")
    res.ok(image_marks(base) == [0], "the mark of chapter 1 is gone (the title page was not opened)",
           str(image_marks(base)))
    placed = b.grep(log, r"Resolved visible text offset \d+ to page \d+")
    offset = lambda lines: re.search(r"offset (\d+)", lines[0]).group(1) if lines else None  # noqa: E731
    res.ok(bool(placed) and offset(placed) == offset(placed_low),
           "the page is found again from the saved place in the text, not from the old page number",
           "%s / %s" % (placed[:1], placed_low[:1]))
    sent = [json.loads(q["body"]) for q in reqs if q["method"] == "POST"]
    cfi_after = sent[0].get("cfi") if sent else cfi_before
    decoded = book.decode([cfi_before, cfi_after]) if cfi_before and cfi_after else []
    moved = None
    if len(decoded) == 2 and all(d.get("status") == "Ok" for d in decoded):
        moved = decoded[0]["sourceOffset"] - decoded[1]["sourceOffset"]
    res.ok(moved is not None and decoded[0]["spineIndex"] == decoded[1]["spineIndex"] and 0 <= moved < 1500,
           "the page shown starts less than a page before the old one (the picture moved the page breaks)",
           "%s -> %s (%s characters)" % (cfi_before, cfi_after, moved))

    # --- phase 4: the next open does not lay it out again --------------------------------------------------------
    b.set_open_book(base, True)
    code, log, reqs, _ = b.run_sim(base, r, ["5000:QUIT"], timeout=60)
    res.ok(code == 0 and not b.grep(log, IMAGE_AGAIN) and not b.grep(log, r"Cache not found, building\.\.\."),
           "the next open uses the new layout (no layout loop)", "exit %s" % code)

    # --- s22b: the title page ---------------------------------------------------------------------------------
    base = b.make_sd("s22b-title-image", open_book=True, epub=epub)
    code, log, reqs, _ = b.run_sim(base, r, ["6000:QUIT"], shots=[(4000, "low")], timeout=60,
                                   extra_env=dict(IMAGE_LOW_ENV))
    res_b.ok(code == 0 and image_marks(base) == [0], "low memory: the title page is laid out without its picture "
             "and marked", "exit %s, marks %s" % (code, image_marks(base)))
    b.set_open_book(base, True)
    code, log, reqs, _ = b.run_sim(base, r, ["6000:QUIT"], shots=[(4000, "back")], timeout=60)
    again = [int(m.group(1)) for m in (re.search(IMAGE_AGAIN, l) for l in log.splitlines()) if m]
    res_b.ok(code == 0 and again == [0] and image_marks(base) == [],
             "memory is back: the title page is laid out again and the mark is gone",
             "exit %s, spines %s, marks %s" % (code, again, image_marks(base)))
    shots = [os.path.join(base, "shots", n + ".bmp") for n in ("low", "back")]
    if all(os.path.exists(s) for s in shots):
        low, back = dark_pixels(shots[0]), dark_pixels(shots[1])
        # The picture is 240x160 with a black frame and stripes: about half of its 38400 pixels are dark.
        res_b.ok(back > low + 8000, "the picture is on the page again (dark pixels of the screenshot)",
                 "%d -> %d" % (low, back))
    else:
        res_b.ok(False, "screenshots of the title page", str(shots))
    res_b.note("screenshots: %s/shots/low.png, back.png" % base)
    return [res, res_b]


SCENARIOS = [s01_settings, s02_sign_in, s03_s04_jump_and_push, s05_sleep, s06_conflict, s07_open_sync_modes,
             s08_close_manual, s09_errors, s10_title_link, s11_sync_sleep, s12_highlights, s13_highlights_off,
             s14_slow_jump, s15_heap_split, s16_heap_split_jump,
             s17_page_turn_during_sync, s17b_page_turn_during_stuck_sync,
             s18_cut_off_sync, s19_stalled_jump, s20_resend_unsent,
             s21_sleep_with_stuck_job, s22_images_return]
SCENARIOS += hl_scenarios.HL_SCENARIOS
import sec_scenarios  # noqa: E402  (x01...: sign-out wipe, recovery cap, certificate and clock checks)

SCENARIOS += sec_scenarios.SEC_SCENARIOS


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="comma-separated scenario prefixes, e.g. s03,s06")
    ap.add_argument("--list", action="store_true")
    args = ap.parse_args()
    if args.list:
        for fn in SCENARIOS:
            print(fn.__name__)
        return 0
    for need in (b.SIM_BIN, BFPOS):
        if not os.path.exists(need):
            print("missing %s (see README.md)" % need, file=sys.stderr)
            return 2
    only = [p for p in args.only.split(",") if p]
    epub = b.fixture_epub()
    book = b.FixtureBook(epub, BFPOS)
    ctx = {
        "book": book,
        "target": book.word(4, "TARGETWORD"),  # chapter 4, paragraph 25
        "early": book.word(2, "Para 2.10:"),   # chapter 2, paragraph 10
        "Result": Result,
        "common_checks": common_checks,
        "SETTINGS_PATH": SETTINGS_PATH,
    }
    if not only or any(p.startswith("h") for p in only):
        ctx["hl_epub"] = b.fixture_hl_epub()
        ctx["hl_book"] = b.FixtureBook(ctx["hl_epub"], BFPOS)
    print("target %s (sourceOffset %d), early %s" % (ctx["target"]["cfi"], ctx["target"]["sourceOffset"],
                                                     ctx["early"]["cfi"]))
    results = []
    for fn in SCENARIOS:
        if only and not any(fn.__name__.startswith(p) for p in only):
            continue
        print("== %s" % fn.__name__, flush=True)
        try:
            out = fn(ctx)
        except Exception:  # a broken scenario is a failed scenario, keep going
            out = Result(fn.__name__[:3], fn.__name__)
            out.ok(False, "scenario raised", traceback.format_exc())
        for res in out if isinstance(out, list) else [out]:
            results.append(res)
            print("%s %s: %s" % ("PASS" if res.passed else "FAIL", res.sid, res.name))
            for line in res.evidence:
                print("   " + line)
    summary = [{"id": r.sid, "name": r.name, "passed": r.passed, "evidence": r.evidence, "problems": r.problems}
               for r in results]
    b.write_json(os.path.join(b.WORK, "results.json"), summary)
    print("\n%d/%d passed" % (sum(r.passed for r in results), len(results)))
    return 0 if all(r.passed for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
