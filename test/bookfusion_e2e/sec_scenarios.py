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


SEC_SCENARIOS = [x01_sign_out_wipe, x02_recovery_cap]
