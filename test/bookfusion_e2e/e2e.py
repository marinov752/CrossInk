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
    res_b = Result("s14b", "Slow device, the same jump cut short by a low-heap restart (old radio order): the "
                           "restart keeps the target, the reopened reader re-lands, and nothing is pushed")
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
    base = b.make_sd("s14b-slow-jump-restart", open_book=True)
    env = dict(SLOW_JUMP_ENV)
    env["CROSSINK_SIM_BF_JUMP_KEEPS_RADIO"] = "1"
    env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT"] = "32000:BACK;40000:QUIT"
    env["CROSSPOINT_SIM_SCREENSHOTS_AFTER_REBOOT"] = "30000:%s" % os.path.join(base, "shots", "relanded.bmp")
    code, log, reqs, snaps = b.run_sim(base, r, ["45000:BACK", "53000:QUIT"], timeout=150, extra_env=env,
                                       watch=[BOOK_JSON])
    common_checks(res_b, log, reqs, code)
    for line in req_summary(reqs):
        res_b.note(line)
    res_b.ok(bool(b.grep(log, r"Low heap during initial EPUB layout")) and
             bool(b.grep(log, r"silent restarting")), "the radio heap aborted the layout: low-heap silent restart",
             "; ".join(b.grep(log, r"Low heap during|silent restarting")))
    kept = b.grep(log, r"Silent restart keeps visible text offset \d+")
    res_b.ok(bool(kept), "the restart saved the jump's visible text offset, not the chapter start", "; ".join(kept))
    resolved = [int(m.group(1)) for m in (re.search(r"Resolved visible text offset \d+ to page (\d+)", l)
                                          for l in b.grep(log, r"Resolved visible text offset")) if m]
    res_b.ok(bool(resolved) and resolved[-1] > 0, "the restarted reader resolved it past page 0", str(resolved))
    res_b.ok(bool(b.grep(log, r"Jump not landed before the last restart: back to spine=4")),
             "the reopened reader re-landed the unlanded jump (no network needed)")
    check_unread_landing(res_b, book, target, log, reqs, snaps, base)
    res_b.note("screenshots: %s/shots/relanded.png (shows 'TARGETWORD')" % base)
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
                           "split heap pauses the layout, the reader restarts once on the same page and skips the "
                           "pull it just ran")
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
    base = b.make_sd("s15b-heap-split-restart", open_book=True)
    env = dict(HEAP_SPLIT_ENV)
    env["CROSSINK_SIM_BF_OLD_SESSION_POLICY"] = "1"
    env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT"] = "12000:BACK;20000:QUIT"
    code, log, reqs, _ = b.run_sim(base, r, ["3000:DOWN", "40000:QUIT"], timeout=120, extra_env=env)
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
    i_restart = next((i for i, l in enumerate(lines) if "Silent restart (target=reader" in l), None)
    before = lines[:i_restart] if i_restart is not None else lines
    res_b.ok(any("Pausing background section build: low heap (free=89936, maxAlloc=30000" in l for l in before),
             "the split heap paused the background layout of chapter 1")
    split = b.grep(log, r"Internal heap split after a BookFusion radio session")
    res_b.ok(len(split) == 1 and i_restart is not None, "the reader restarted once (safety net)", "; ".join(split))
    res_b.ok(" reader book=101 http=0 heap_restart " in synclog, "sync.log: heap_restart line")
    res_b.ok(persisted_pages(before) == [2], "the pages laid out so far were kept for the restarted reader",
             str(persisted_pages(before)))
    after = lines[i_restart:] if i_restart is not None else []
    res_b.ok(any("Partial cache found (2 pages)" in l for l in after) and
             any("Resolved visible text offset 0 to page 0" in l for l in after) and
             any("Start incremental section build: spine=1" in l for l in after),
             "the restarted reader reopened chapter 1 on the same page")
    res_b.ok(" open book=101 http=0 skip:heap_restart " in synclog, "the reopened book skipped its automatic pull "
             "(sync.log open skip:heap_restart)")
    gets = [q for q in reqs if q["method"] == "GET"]
    hreqs = b.highlight_requests(base)
    res_b.ok(len(hreqs) == 1 and len(gets) == 2 and len(radio) == 2 and radio[1][0] == "deliver",
             "no second pull or highlights job: one open GET, one highlights search, then only the close delivery "
             "(guard GET + POST)", "%s; %d highlight requests" % (req_summary(reqs), len(hreqs)))
    res_b.ok(not any("Pausing background section build" in l for l in after),
             "after the restart the layout is not paused")
    res_b.ok(bool(persisted_pages(after)) and persisted_pages(after)[0] >= 5,
             "after the restart chapter 1 kept being laid out in the background", str(persisted_pages(after)))
    return [res, res_b]


def s16_heap_split_jump(ctx):
    """The safety net in the jump path. The open pull jumps into chapter 4, which is not laid out yet: the radio
    goes off for its layout and the highlights follow-up waits for the landing (s14). With the old placement the
    session leaves the heap split, so the layout of chapter 4 pauses for memory right after the landing. The
    deferred highlights run anyway (a layout paused for memory is settled), then the reader restarts once on the
    landed page, and reading on is laid out in the background. Without that the follow-up waited forever, the
    reader never restarted, and the page turns below ran into the split heap ("Indexing")."""
    book = ctx["book"]
    target = ctx["target"]
    t_off = target["sourceOffset"]
    res = Result("s16", "Split heap after the open jump into a chapter not laid out: the deferred highlights run, "
                        "the reader restarts once on the landed page, and the pages turned after it are laid out "
                        "in the background")
    base = b.make_sd("s16-heap-split-jump", open_book=True)
    r = routes(get_route(b.remote_position(target, T_REMOTE, 65.77)), post_route())
    r["highlights"] = {"101": []}
    r["highlight_dump"] = "highlights.json"
    env = dict(HEAP_SPLIT_ENV)
    env["CROSSINK_SIM_BF_OLD_SESSION_POLICY"] = "1"
    # After the restart: chapter 4's layout first catches up with the pages kept for it (1 s per page), then
    # four pages are turned and the book is closed.
    turns_after = ["26000:DOWN", "28000:DOWN", "30000:DOWN", "32000:DOWN"]
    env["CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT"] = ";".join(turns_after + ["40000:BACK", "48000:QUIT"])
    env["CROSSPOINT_SIM_SCREENSHOTS_AFTER_REBOOT"] = "38000:%s" % os.path.join(base, "shots", "after-restart.bmp")
    # Reached only without the restart (the bug): the same four page turns in the split heap.
    script = ["45000:DOWN", "47000:DOWN", "49000:DOWN", "51000:DOWN", "60000:BACK", "68000:QUIT"]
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
    res.ok(not b.grep(log, r"Low heap during|silent restarting"), "no low-heap layout abort",
           "; ".join(b.grep(log, r"Low heap during|silent restarting")))

    # The landing, before anything else.
    i_landed = next((i for i, l in enumerate(lines) if "Jump landed: spine=4" in l), None)
    landed = [int(m.group(1)) for m in (re.search(r"Jump landed: spine=4 page=(\d+)", l) for l in lines) if m]
    res.ok(len(landed) == 1 and landed[0] > 0, "the jump landed once in chapter 4, past its first page",
           "; ".join(jumps(log)))
    landed_page = landed[0] if landed else -1
    rec = next((d for _, d in landed_states(snaps) if d.get("syncedLocalCfi")), None)
    res.ok(rec is not None and rec.get("syncedCfi") == target["cfi"],
           "the landing was recorded (syncedLocalCfi) while syncedCfi is the remote cfi",
           json.dumps(rec) if rec else "no state with syncedLocalCfi")
    i_pause = next((i for i, l in enumerate(lines) if "Pausing background section build: low heap" in l), None)
    res.ok(i_pause is not None, "the split heap paused the layout of chapter 4")
    def log_ms(i):
        m = re.match(r"\s*\[(\d+)\]", lines[i]) if i is not None else None
        return int(m.group(1)) if m else None
    i_wait = next((i for i, l in enumerate(lines) if "Deferred highlights: the layout waits for memory" in l), None)
    t_from = max([t for t in (log_ms(i_landed), log_ms(i_pause)) if t is not None], default=None)
    t_wait = log_ms(i_wait)
    res.ok(t_wait is not None and t_from is not None and t_wait - t_from >= 950,
           "the deferred highlights waited ~1 s for the paused layout before starting",
           "wait line @%s ms, landing/pause @%s ms" % (t_wait, t_from))

    # The deferred highlights, then the restart.
    i_hl = next((i for i, l in enumerate(lines) if re.search(r"\[BFSYNC\] .*highlights book=101 .*hl:list", l)), None)
    i_restart = next((i for i, l in enumerate(lines) if "Silent restart (target=reader" in l), None)
    res.ok(i_landed is not None and i_hl is not None and i_landed < i_hl and
           (i_restart is None or i_hl < i_restart),
           "the deferred highlights ran after the landing, before any restart (sync.log hl:list)",
           "landed@%s hl@%s restart@%s" % (i_landed, i_hl, i_restart))
    res.ok(len(radio) >= 2 and radio[1][0] == "highlights", "the highlights job had a radio session of its own",
           str(radio))
    split = b.grep(log, r"Internal heap split after a BookFusion radio session")
    res.ok(len(split) == 1 and i_restart is not None and i_hl is not None and i_hl < i_restart,
           "then the reader restarted once (safety net)", "; ".join(split) or "no heap restart")
    slines = synclog.splitlines()
    j_radio2 = next((i for i, l in enumerate(slines) if " radio#2 " in l), None)
    j_restart = next((i for i, l in enumerate(slines) if " reader book=101 http=0 heap_restart " in l), None)
    res.ok(j_radio2 is not None and j_restart is not None and j_radio2 < j_restart,
           "sync.log: heap_restart after the highlights session (radio#2)",
           "radio#2@%s heap_restart@%s" % (j_radio2, j_restart))

    # The restarted reader: same page, no pull, no re-land, the layout no longer paused.
    after = lines[i_restart:] if i_restart is not None else []
    before = lines[:i_restart] if i_restart is not None else lines
    kept = persisted_pages(before)
    res.ok(bool(kept) and kept[-1] > landed_page, "the pages laid out so far were kept for the restarted reader",
           str(kept))
    reopened = [int(m.group(1)) for m in (re.search(r"Resolved visible text offset \d+ to page (\d+)", l)
                                          for l in after) if m]
    res.ok(any("Partial cache found (%d pages)" % kept[-1] in l for l in after) if kept else False,
           "the restarted reader reopened chapter 4 from those pages")
    res.ok(reopened[:1] == [landed_page], "on the landed page (%d)" % landed_page, str(reopened))
    res.ok(" open book=101 http=0 skip:heap_restart " in synclog,
           "the reopened book skipped its automatic pull (sync.log open skip:heap_restart)")
    res.ok(not any("Jump not landed before the last restart" in l for l in after),
           "the landed jump is not re-landed after the restart")
    res.ok(i_restart is not None and not any("Pausing background section build" in l for l in after),
           "after the restart the layout is not paused")
    shown = landed_page + len(turns_after)
    exit_pages = persisted_pages(after)
    res.ok(bool(exit_pages) and exit_pages[-1] > shown + 1,
           "the %d pages turned after the restart were laid out ahead in the background (pages kept on exit "
           "> page %d + 1)" % (len(turns_after), shown), str(exit_pages))

    # The network: one pull, one highlights search, and the close delivery of the page read on to.
    gets = [q for q in reqs if q["method"] == "GET"]
    posts = [q for q in reqs if q["method"] == "POST"]
    hreqs = b.highlight_requests(base)
    res.ok(len(gets) == 2 and len(hreqs) == 1, "one open GET, one highlights search, and the close guard GET",
           "%d GET, %d highlight requests" % (len(gets), len(hreqs)))
    pushed = book.decode([posts[0]["json"]["cfi"]])[0] if len(posts) == 1 and posts[0].get("json") else None
    res.ok(pushed is not None and pushed.get("spineIndex") == 4 and pushed.get("sourceOffset", -1) > t_off,
           "one POST on close: a page of chapter 4 after the landed one (the page read on to, never the jump "
           "before it landed)", json.dumps(pushed) if pushed else "; ".join(req_summary(posts)))
    final = state(base)
    res.ok(bool(posts) and final.get("syncedCfi") == posts[-1]["json"]["cfi"] and not final.get("landPending") and
           not final.get("pending"), "final state: the pushed page is agreed, no landPending, nothing pending",
           json.dumps(final))
    res.note("screenshots: %s/shots/landed.png, %s/shots/after-restart.png" % (base, base))
    return [res]


import hl_scenarios  # noqa: E402  (stage-2 scenarios h01-h11; s13 covers "Highlights & notes" Off)

SCENARIOS = [s01_settings, s02_sign_in, s03_s04_jump_and_push, s05_sleep, s06_conflict, s07_open_sync_modes,
             s08_close_manual, s09_errors, s10_title_link, s11_sync_sleep, s12_highlights, s13_highlights_off,
             s14_slow_jump, s15_heap_split, s16_heap_split_jump]
SCENARIOS += hl_scenarios.HL_SCENARIOS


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
