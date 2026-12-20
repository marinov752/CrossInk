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


SEC_SCENARIOS = [x01_sign_out_wipe]
