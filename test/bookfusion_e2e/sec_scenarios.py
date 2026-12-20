#!/usr/bin/env python3
"""Security scenarios (x01...): what stays on the card after sign-out, the size of the recovery file, and
the certificate and clock checks of the BookFusion connection. Imported by e2e.py.

All text in the fixtures is invented. The connection scenarios use certificates made for the run
(bfe2e.ensure_cert): the simulator trusts only the test authority named in CROSSINK_SIM_BF_CA_FILE.
"""
import json
import os
import re

import bfe2e as b
import bfhl
import hl_scenarios as h

T_REMOTE = "2026-12-17T15:47:33Z"
TAP_BF_ROW2 = "TAP:100,192"  # "Sign in" / "Sign out"
RECOVERY_OLD = "/.crosspoint/bookfusion-recovery/removed-clippings.1.jsonl"
RECOVERY_MAX = 256 * 1024  # hlsync::kRecoveryMaxBytes


def sd_path(base, rel):
    return os.path.join(base, "sd", rel.lstrip("/"))


def put(base, rel, text):
    path = sd_path(base, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


# ---- x01 -----------------------------------------------------------------------------------------------

def x01_sign_out_wipe(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("x01", "Sign-out: the confirmation names what is dropped; the token, the per-book states, the "
                        "highlight maps and the recovery file leave the card")
    base = b.make_sd("x01-sign-out", book_state={"v": 1})
    put(base, "/.crosspoint/bookfusion-hl/b101.map", "synthetic map bytes")
    put(base, "/.crosspoint/bookfusion-hl/pending.bin", "synthetic pending bytes")
    put(base, "/.crosspoint/bookfusion-recovery/removed-clippings.jsonl",
        json.dumps({"kind": "note", "book_id": 101, "note": "synthetic note kept for recovery"}) + "\n")
    put(base, RECOVERY_OLD, json.dumps({"kind": "note", "book_id": 101, "note": "older synthetic note"}) + "\n")
    put(base, "/.crosspoint/bookfusion-hlx/keep.map", "not BookFusion's")
    code, log, reqs, _ = b.run_sim(base, {"unmatched": "fail", "routes": []},
                                   ctx["SETTINGS_PATH"] + ["7500:" + TAP_BF_ROW2, "10000:TAP:238,463", "13000:QUIT"],
                                   shots=[(9500, "sign-out-confirm"), (12500, "signed-out")])
    common(res, log, reqs, code)
    res.ok(not reqs, "sign-out sends no request", "%d requests" % len(reqs))
    doc = b.read_sd_json(base, "/.crosspoint/bookfusion.json") or {}
    res.ok("token_obf" not in doc and doc.get("accountId") == 0 and doc.get("username") == "",
           "bookfusion.json holds no token, account id or user name", str(sorted(doc.keys())))
    for rel, what in (("/.crosspoint/bookfusion", "per-book states"),
                      ("/.crosspoint/bookfusion-hl", "highlight maps and the unsent-changes queue"),
                      ("/.crosspoint/bookfusion-recovery", "recovery file (note and clipping text)")):
        left = []
        for root, _, files in os.walk(sd_path(base, rel)):
            left += [os.path.join(root, f) for f in files]
        res.ok(not os.path.exists(sd_path(base, rel)), "%s removed: %s" % (what, rel), "left: %s" % left)
    res.ok(os.path.exists(sd_path(base, "/.crosspoint/bookfusion-hlx/keep.map")),
           "a folder with a similar name is untouched")
    res.ok(doc.get("lastStatus", "") == "", "a clean sign-out leaves no error status",
           repr(doc.get("lastStatus")))
    res.ok(not b.grep(log, r"Sign-out did not finish cleanly|Cannot delete"), "no wipe error in the log")
    res.note("screenshots: %s/shots/sign-out-confirm.png (the question also says that positions and notes not "
             "sent yet are removed from this device), signed-out.png ('Not signed in')" % base)
    return res


# ---- x02 -----------------------------------------------------------------------------------------------

def x02_recovery_cap(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("x02", "Recovery file cap: a file at the limit becomes the one older generation, the new line "
                        "starts a new file, and the generation before that is dropped")
    ch = bfhl.chapter_texts(b.fixture_epub())
    rng = h.span(ch[2], "Para 2.20: ", 5, 8)
    r1 = h.remote_item(7101, 2, ch[2], rng, note="first note")
    position = b.remote_position(ctx["early"], T_REMOTE)
    base_a = b.make_sd("x02a-import", open_book=True)
    code, log, reqs, _ = b.run_sim(base_a, h.routes(position, [r1]), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)

    # The device edits the note (as the note editor stores it) and sends it.
    base_b = b.clone_sd(base_a, "x02b-local-edit", open_book=True)
    m = bfhl.read_map(base_b, 101)
    h.entry_for(m, 7101)["note"] = "device note"
    m["generation"] += 1
    bfhl.write_map(base_b, 101, m)
    b.wait_pull_rate_limit(base_b)
    items, next_id = h.carried(base_a)
    code, log, reqs, _ = b.run_sim(base_b, h.routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)

    # The recovery file is 20 bytes under the limit, and an older generation exists. BookFusion then
    # replaces the device's note, which writes one more line.
    base_c = b.clone_sd(base_b, "x02c-rotate", open_book=True)
    filler_line = json.dumps({"at": 1, "kind": "note", "book_id": 101, "note": "filler " + "x" * 200}) + "\n"
    filler = filler_line * (RECOVERY_MAX // len(filler_line) - 1)
    filler += json.dumps({"kind": "note", "pad": "x" * (RECOVERY_MAX - 20 - len(filler) - 31)}) + "\n"
    assert RECOVERY_MAX - 40 < len(filler) <= RECOVERY_MAX, len(filler)
    put(base_c, bfhl.RECOVERY, filler)
    put(base_c, RECOVERY_OLD, json.dumps({"kind": "note", "book_id": 101, "note": "oldest generation"}) + "\n")

    def remote_edit(items_):
        for i in items_:
            if i["id"] == 7101:
                i["note"], i["updated_at"] = "changed on BookFusion", "2026-12-17T18:00:00.000Z"
        return items_

    b.wait_pull_rate_limit(base_c)
    items, next_id = h.carried(base_b, remote_edit)
    code, log, reqs, _ = b.run_sim(base_c, h.routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    rec = bfhl.read_recovery(base_c)
    res.ok(len(rec) == 1 and rec[0].get("kind") == "note_replaced" and rec[0].get("note") == "device note",
           "the new file holds exactly the new line (the replaced device note)",
           str([(r.get("kind"), len(r.get("note", ""))) for r in rec[:3]]) + " of %d lines" % len(rec))
    old = b.sd_text(base_c, RECOVERY_OLD) or ""
    res.ok(old == filler, "the previous file is kept whole as removed-clippings.1.jsonl",
           "%d bytes, expected %d" % (len(old), len(filler)))
    res.ok("oldest generation" not in old, "the generation before that is gone")
    sizes = [os.path.getsize(sd_path(base_c, p)) for p in (bfhl.RECOVERY, RECOVERY_OLD)]
    res.ok(all(s <= RECOVERY_MAX for s in sizes), "both files are within the limit (%d bytes)" % RECOVERY_MAX,
           str(sizes))
    res.ok(bool(b.grep(log, r"Recovery file rotated")), "the rotation is logged (size only)",
           "; ".join(b.grep(log, r"Recovery file")))
    e = h.entry_for(bfhl.read_map(base_c, 101), 7101)
    res.ok(e is not None and e["note"] == "changed on BookFusion", "the note itself still follows BookFusion",
           str(e and e["note"]))
    h.no_text_leak(res, base_c, log, ["device note", "changed on BookFusion", "oldest generation"])
    return res


# ---- x03 / x04: the connection --------------------------------------------------------------------------

POSITION_URL = b.position_url()
POST_HEADERS = dict(b.AUTH_HEADERS, **{"Content-Type": "application/json"})
READ_AND_LEAVE = ["4000:DOWN", "5500:BACK", "11000:QUIT"]  # one page forward, back to Home (as s04)
REFUSED = r"BookFusion connection failed: .*certificate was refused"


def position_routes():
    """No position on BookFusion yet; a POST is accepted."""
    get = b.route("get", "GET", POSITION_URL, status=404, body={})
    post = b.route("post", "POST", POSITION_URL, body={"updated_at": "2026-12-17T16:00:00Z"}, headers=POST_HEADERS)
    return {"unmatched": "fail", "routes": [get, post]}


def all_requests(base):
    return b.read_requests(os.path.join(base, "requests.jsonl"))


def book_state(base):
    return b.read_sd_json(base, "/.crosspoint/bookfusion/book_%d.json" % b.BOOK_ID) or {}


def pending_ids(base):
    doc = b.read_sd_json(base, "/.crosspoint/bookfusion/pending.json")
    return [str(i) for i in (doc or {}).get("ids", [])]


def nothing_sent(res, base, log, label):
    """The mock saw no request at all (so no token and no note text left the device), and the log says why."""
    got = all_requests(base)
    res.ok(not got, "%s: no request reaches the server (the token is never sent)" % label,
           "; ".join("%s %s" % (r["method"], r["path"]) for r in got))
    pending = (book_state(base).get("pending") or {}).get("cfi")
    res.ok(bool(pending) and pending_ids(base) == ["101"],
           "%s: reading went on and the page read is kept for the next sync" % label,
           "pending cfi %s, pending.json %s" % (pending, pending_ids(base)))
    return pending


def delivered_later(res, common, src_base, name, pending, label):
    """The same card against the real (test-authority) certificate: the kept position is sent."""
    base = b.clone_sd(src_base, name, open_book=True)
    b.wait_pull_rate_limit(base)
    code, log, reqs, _ = b.run_sim(base, position_routes(), ["5500:BACK", "11000:QUIT"])
    common(res, log, reqs, code)
    posts = [r for r in reqs if r["method"] == "POST"]
    res.ok(len(posts) == 1 and (posts[0]["json"] or {}).get("cfi") == pending,
           "%s: with the trusted certificate the kept position is delivered (one POST, same cfi)" % label,
           "%d POSTs, cfi %s" % (len(posts), posts and (posts[0]["json"] or {}).get("cfi")))
    res.ok(pending_ids(base) == [] and "pending" not in book_state(base), "%s: nothing left pending" % label,
           "pending.json %s" % pending_ids(base))
    res.ok(not b.grep(log, REFUSED), "%s: no certificate refusal in the log" % label)


def x03_certificate(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("x03", "Certificate check: a certificate from another authority, or for another host name, "
                        "makes every BookFusion request fail before anything is sent; the trusted one works")
    # A: the right host name, signed by an authority the device does not trust (a fake hotspot).
    base_a = b.make_sd("x03a-wrong-authority", open_book=True)
    code, log, reqs, _ = b.run_sim(base_a, position_routes(), READ_AND_LEAVE, cert="wrong-ca")
    common(res, log, reqs, code)
    pending = nothing_sent(res, base_a, log, "other authority")
    refused = b.grep(log, REFUSED)
    res.ok(len(refused) >= 2, "other authority: the open pull and the exit delivery are both refused, with the "
                               "reason in the log", "%d log lines" % len(refused))
    # Like any other failed connection, it is retried later (sync.log: http=-1 retry_later).
    sync_log = b.sd_text(base_a, "/.crosspoint/bookfusion/sync.log") or ""
    res.ok(bool(re.search(r" open book=101 http=-1 retry_later", sync_log)) and
           bool(re.search(r" deliver book=101 http=-1 retry_later", sync_log)),
           "other authority: sync.log records both jobs as failed connections to retry",
           "; ".join(l[:60] for l in sync_log.splitlines()))
    res.ok(not (b.read_sd_json(base_a, "/.crosspoint/bookfusion.json") or {}).get("needsRelink"),
           "other authority: the sign-in is kept (no 'sign in again')")
    delivered_later(res, common, base_a, "x03b-trusted-again", pending, "afterwards")

    # C: signed by the trusted authority, but the certificate names another host.
    base_c = b.make_sd("x03c-wrong-host", open_book=True)
    code, log, reqs, _ = b.run_sim(base_c, position_routes(), READ_AND_LEAVE, cert="wrong-host")
    common(res, log, reqs, code)
    nothing_sent(res, base_c, log, "other host name")
    res.ok(len(b.grep(log, REFUSED)) >= 2, "other host name: refused, with the reason in the log",
           "%d log lines" % len(b.grep(log, REFUSED)))

    # D: sign-in. The device code request is refused too, so no code or QR from a fake server is shown.
    base_d = b.make_sd("x03d-sign-in", store=b.store_json(signed_in=False))
    unauth = {"Accept": "application/json; api_version=10", "Content-Type": "application/json"}
    r = {"unmatched": "fail", "routes": [b.route("device", "POST", b.BASE + "/api/user/auth/device", body={
        "device_code": "e2e-device-code-0123456789", "user_code": "WXYZ-2345",
        "verification_uri": "https://www.bookfusion.com/device", "expires_in": 600, "interval": 2}, headers=unauth)]}
    code, log, reqs, _ = b.run_sim(base_d, r, ctx["SETTINGS_PATH"] + ["7500:" + TAP_BF_ROW2, "14000:QUIT"],
                                   shots=[(12000, "sign-in-refused")], cert="wrong-ca")
    common(res, log, reqs, code)
    res.ok(not all_requests(base_d), "sign-in: the device-code request is not sent to the untrusted server",
           "%d requests" % len(all_requests(base_d)))
    res.ok(bool(b.grep(log, REFUSED)), "sign-in: refused, with the reason in the log")
    res.ok("token_obf" not in (b.read_sd_json(base_d, "/.crosspoint/bookfusion.json") or {}),
           "sign-in: nothing is stored")
    res.note("screenshot: %s/shots/sign-in-refused.png (the sign-in screen reports the failure, no code or QR)"
             % base_d)
    return res


def x04_clock(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("x04", "Clock: with the clock not set no BookFusion request is sent (one bounded wait for the "
                        "network time, the reason in the log); with the clock set the kept position is sent")
    base_a = b.make_sd("x04a-clock-not-set", open_book=True)
    code, log, reqs, _ = b.run_sim(base_a, position_routes(), ["4000:DOWN", "15000:BACK", "21000:QUIT"],
                                   extra_env={"CROSSINK_SIM_BF_CLOCK_EPOCH": "0"}, timeout=60)
    common(res, log, reqs, code)
    pending = nothing_sent(res, base_a, log, "clock not set")
    waits = b.grep(log, r"Clock not set: waiting up to 8000 ms")
    not_sent = b.grep(log, r"BookFusion request not sent: the clock is not set")
    res.ok(len(waits) == 1, "clock not set: one wait for the network time, not one per request",
           "%d waits" % len(waits))
    # The page turn at 4 s is laid out first and cuts the check on open off inside that wait ("reading comes
    # first"): the next request waits for what is left of the 8 s, not for another 8 s.
    budgets = [int(m) for m in re.findall(r"Clock not set: waiting up to (\d+) ms", log)]
    res.ok(len(budgets) <= 2 and sum(budgets[1:]) < 8000 and (len(budgets) < 2 or 3000 <= budgets[1] <= 5000),
           "clock not set: a wait cut off by a page layout goes on with the rest of its 8 s", str(budgets))
    res.ok(len(not_sent) >= 2, "clock not set: every request is refused with the reason in the log",
           "%d log lines" % len(not_sent))
    res.ok(not b.grep(log, REFUSED), "clock not set: no connection was tried")
    delivered_later(res, common, base_a, "x04b-clock-set", pending, "clock set")
    return res


def x05_restored_clock(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("x05", "Clock restored after a power-off, no time service: the first BookFusion request waits "
                        "once, briefly, for the network time and is then sent; later requests do not wait")
    base = b.make_sd("x05-clock-restored", open_book=True)
    code, log, reqs, _ = b.run_sim(base, position_routes(), ["4000:DOWN", "15000:BACK", "21000:QUIT"],
                                   extra_env={"CROSSINK_SIM_BF_CLOCK_RESTORED": "1"}, timeout=60)
    common(res, log, reqs, code)
    waits = b.grep(log, r"Clock restored from before the power-off: waiting up to 3000 ms")
    gave_up = b.grep(log, r"No network time yet: the certificate dates are checked against the restored clock")
    res.ok(len(waits) == 1 and len(gave_up) == 1,
           "one short wait (3 s of the request's 8 s), then on with the restored clock",
           "%d waits, %d 'no network time' lines" % (len(waits), len(gave_up)))
    gets = [r for r in reqs if r["method"] == "GET"]
    posts = [r for r in reqs if r["method"] == "POST"]
    res.ok(len(gets) >= 1, "the open pull is sent after the wait", "%d GETs" % len(gets))
    res.ok(len(posts) == 1 and pending_ids(base) == [] and "pending" not in book_state(base),
           "the page read is delivered on exit, without a second wait",
           "%d POSTs, pending.json %s" % (len(posts), pending_ids(base)))
    res.ok(not b.grep(log, REFUSED) and not b.grep(log, r"BookFusion request not sent"),
           "no request is refused or dropped")
    return res


SEC_SCENARIOS = [x01_sign_out_wipe, x02_recovery_cap, x03_certificate, x04_clock, x05_restored_clock]
