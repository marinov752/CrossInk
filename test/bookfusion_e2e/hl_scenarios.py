#!/usr/bin/env python3
"""Stage-2 scenarios (highlights and notes <-> CrossInk clippings), run by e2e.py (ids h01-h19).

Each scenario seeds the SD card in the firmware's own formats (bfhl.py: clipping store v7, highlight map)
and the mock's highlight store, runs the simulator one or more times (a later phase continues from the SD
card and the mock store of the earlier one), and checks the requests and their bodies, the clipping store,
the highlight map, the recovery file, sync.log and the status line. Screens are saved for the toasts and
lists a person should look at. Every quote and note is invented fixture text.
"""
import json
import os
import re
import struct

import bfe2e as b
import bfhl

T_REMOTE = "2026-12-17T15:47:33Z"
T_POST = "2026-12-17T16:00:00Z"
POST_HEADERS = dict(b.AUTH_HEADERS, **{"Content-Type": "application/json"})
URL = b.position_url()
TITLE, AUTHOR = "BookFusion E2E Fixture", "CrossInk Tests"
HL_TITLE = "BookFusion Highlights Fixture"
ADDED = "2026-11-02T08:00:00.000Z"
TS = 1796200000  # clipping timestamps (2026-12-02)

# Reader drawer -> View Clippings -> hold Confirm on the first item -> Delete (logical 480x800 taps).
UI_DELETE_FIRST = ["3000:CONFIRM", "5000:TAP:330,760", "7000:TAP:100,557", "10000:CONFIRM:1500", "13500:CONFIRM"]
UI_OPEN_CLIPPINGS = ["3000:CONFIRM", "5000:TAP:330,760", "7000:TAP:100,557"]
# ... -> Confirm opens the first clipping (detail with its note) -> hold Confirm -> Down to "Note" -> keyboard.
UI_NOTE_EDITOR = UI_OPEN_CLIPPINGS + ["9000:CONFIRM", "11500:CONFIRM:1500", "14500:DOWN", "16000:CONFIRM"]
# Keyboard keys (QWERTY letter layer, logical 480x800).
KEY_SPACE, KEY_OK = "TAP:237,750", "TAP:432,750"
KEY_O, KEY_I, KEY_K, KEY_H = "TAP:398,567", "TAP:352,567", "TAP:376,629", "TAP:284,629"
TAP_BF_HIGHLIGHTS = "TAP:157,411"


# ---- helpers ----------------------------------------------------------------------------------------

def routes(position, highlights=None, faults=None, next_id=None):
    get = b.route("get", "GET", URL, body=position)
    get["position_store"] = "b101"
    post = b.route("post", "POST", URL, body={"updated_at": T_POST}, headers=POST_HEADERS)
    post["position_store"] = "b101"
    r = {"unmatched": "fail", "routes": [get, post], "highlights": {"101": list(highlights or [])},
         "highlight_dump": "highlights.json"}
    if faults:
        r["highlight_faults"] = faults
    if next_id:
        r["highlight_next_id"] = next_id
    return r


def carried(prev_base, edit=None):
    """The mock store at the end of an earlier run (optionally edited): (items, next_id)."""
    dump = bfhl.mock_dump(prev_base) or {}
    items = [dict(i) for i in (dump.get("highlights") or {}).get("101", [])]
    if edit:
        items = edit(items)
    return items, dump.get("next_id")


def span(ct, marker, first_word, count):
    """fw [start, end) of `count` words starting at word `first_word` after `marker` (one paragraph)."""
    at = ct.fw_text.index(marker) + len(marker)
    words = list(re.finditer(r"\S+", ct.fw_text[at:at + 2000]))
    start = at + words[first_word].start()
    end = at + words[first_word + count - 1].end()
    quote = ct.fw_text[start:end]
    assert ct.fw_text.count(quote) == 1, "fixture passage not unique: %r" % quote
    return start, end


def remote_item(hid, chapter, ct, fw, note=None, color="#ffff33", added=ADDED, updated=None, shift=0, quote=None):
    s16, e16 = ct.u16_range(*fw)
    item = {"id": hid, "book_id": 101, "chapter_index": chapter, "start_offset": s16 + shift,
            "end_offset": e16 + shift, "quote_text": quote if quote is not None else ct.fw_text[fw[0]:fw[1]],
            "quote_prefix": ct.prefix(fw[0]), "quote_suffix": ct.suffix(fw[1]), "color": color,
            "added_at": added, "updated_at": updated or added}
    if note:
        item["note"] = note
    return item


def hreqs(base):
    return b.highlight_requests(base)


def hsummary(reqs):
    return ["%s %s -> %s %s" % (r["method"], r["path"], r["status"], (r["body"] or "")[:200]) for r in reqs]


def writes(reqs):
    return [r for r in reqs if r["method"] in ("PATCH", "DELETE") or r["route"] == "hl_create"]


def creates(reqs):
    return [r for r in reqs if r["route"] == "hl_create"]


def synclog(base):
    return b.sd_text(base, "/.crosspoint/bookfusion/sync.log") or ""


def hl_lines(base):
    return [l.split(" ", 1)[1] if " " in l else l for l in synclog(base).splitlines() if " hl:" in l]


def clips(base, book_path=b.BOOK_PATH):
    store = bfhl.read_clippings(base, book_path)
    return store["records"] if store else []


def store_doc(base):
    return b.read_sd_json(base, "/.crosspoint/bookfusion.json") or {}


def entry_for(m, remote_id=None, fp=None):
    for e in (m or {}).get("entries", []):
        if (remote_id is not None and e["remoteId"] == remote_id) or (fp is not None and e["localFp"] == fp):
            return e
    return None


def no_text_leak(res, base, log, texts, what="sync.log and [BFSYNC]/[BFHL] log lines carry no quote or note text"):
    lines = synclog(base) + "\n" + "\n".join(l for l in log.splitlines() if "[BFSYNC]" in l or "[BFHL]" in l)
    leaked = [t[:24] for t in texts if t and t in lines]
    res.ok(not leaked, what, ", ".join(leaked))


def note_reqs(res, base, label):
    for line in hsummary(hreqs(base)):
        res.note("%s: %s" % (label, line))
    for line in hl_lines(base):
        res.note("%s sync.log: %s" % (label, line))


# ---- h01 -----------------------------------------------------------------------------------------------

def h01_import(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h01", "Open: 3 BookFusion highlights (after <style>/<script>, Cyrillic, with a note) become 3 "
                        "clippings at the right text; reopening adds none")
    epub, hb = ctx["hl_epub"], ctx["hl_book"]
    ch = bfhl.chapter_texts(epub)
    import make_fixture_hl_epub as fx
    h1 = remote_item(5101, 2, ch[2], ch[2].find_fw(fx.CH2_QUOTE), color="#ffff33")
    h2 = remote_item(5102, 3, ch[3], ch[3].find_fw(fx.CH3_QUOTE), color="#ff8800")
    note = "Check the chart against the ship's log"
    h3 = remote_item(5103, 4, ch[4], ch[4].find_fw(fx.CH4_QUOTE), note=note, color="#00aa66")
    res.note("u16 vs fw: ch2 %s vs %s (style+script before), ch3 %s vs %s (emoji + decomposed Yo before), "
             "ch4 %s vs %s" % ((h1["start_offset"], h1["end_offset"]), ch[2].find_fw(fx.CH2_QUOTE),
                               (h2["start_offset"], h2["end_offset"]), ch[3].find_fw(fx.CH3_QUOTE),
                               (h3["start_offset"], h3["end_offset"]), ch[4].find_fw(fx.CH4_QUOTE)))
    position = b.remote_position(hb.word(1, "Para 1.2:"), T_REMOTE)
    base = b.make_sd("h01a-import", open_book=True, epub=epub)
    code, log, reqs, _ = b.run_sim(base, routes(position, [h1, h2, h3]),
                                   UI_OPEN_CLIPPINGS + ["10500:BACK", "12500:BACK", "15000:BACK", "21000:QUIT"],
                                   shots=[(1200, "toast"), (2500, "toast-2"), (9500, "clippings-list"),
                                          (18000, "home")], timeout=60)
    common(res, log, reqs, code)
    note_reqs(res, base, "open")
    hr = hreqs(base)
    res.ok([r["route"] for r in hr if r["route"] != "hl_search"] == [], "no create/PATCH/DELETE (imports are paired)",
           str(hsummary(writes(hr))))
    recs = clips(base)
    by_key = {r["key"][-4:]: r for r in recs}
    res.ok(len(recs) == 3, "3 clippings in the store", "%d records: %s" % (len(recs), [r["key"] for r in recs]))
    scope_ok = all(re.fullmatch(r"[0-9a-f]{16}bf51\d\d", r["key"]) and r["flags"] == 2 for r in recs)
    res.ok(scope_ok, "each import is keyed <scope16>bf<id> and scoped (never uploaded by the CrossPoint sync)",
           str([(r["key"], r["flags"]) for r in recs]))
    for item, spine in ((h1, 2), (h2, 3), (h3, 4)):
        rec = by_key.get(str(item["id"]))
        if not rec:
            res.ok(False, "clipping for highlight %d" % item["id"], "missing")
            continue
        ct = ch[spine]
        covered = ct.fw_text[rec["sourceStart"]:rec["sourceEnd"]] if rec["sourceEnd"] != 0xFFFFFFFF else ""
        res.ok(rec["spine"] == spine and bfhl.norm(covered) == bfhl.norm(item["quote_text"]) and
               rec["text"] == item["quote_text"],
               "highlight %d -> spine %d, source range covers the quote, text = quote" % (item["id"], spine),
               "spine %d range %d..%d covers %r; text %r" % (rec["spine"], rec["sourceStart"], rec["sourceEnd"],
                                                             covered[:60], rec["text"][:60]))
    m = bfhl.read_map(base, 101)
    res.note("map: " + bfhl.map_summary(m))
    e3 = entry_for(m, 5103)
    res.ok(e3 is not None and e3["note"] == note and e3["baseNote"] == bfhl.note_hash(note),
           "the note of 5103 is kept with its pair (map local note = base)", str(e3 and (e3["note"], e3["baseNote"])))
    res.ok(all((entry_for(m, i["id"]) or {}).get("state") == "Paired" for i in (h1, h2, h3)),
           "3 Paired entries", bfhl.map_summary(m))
    res.ok(any(re.search(r"hl:pull i3 ", l) for l in hl_lines(base)), "sync.log: hl:pull i3", "; ".join(hl_lines(base)))
    no_text_leak(res, base, log, [h1["quote_text"], h2["quote_text"], h3["quote_text"], note])
    res.note("look at: %s/shots/toast.png (toast after the import), clippings-list.png (the 3 clippings)" % base)

    # Reopen: nothing new.
    base2 = b.clone_sd(base, "h01b-reopen", open_book=True)
    b.wait_pull_rate_limit(base2)
    items, next_id = carried(base)
    code, log, reqs, _ = b.run_sim(base2, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"],
                                   shots=[(1200, "toast")])
    common(res, log, reqs, code)
    note_reqs(res, base2, "reopen")
    hr = hreqs(base2)
    res.ok(any(r["route"] == "hl_search" for r in hr) and not writes(hr), "reopen: a search, no write",
           str(hsummary(hr)))
    res.ok(len(clips(base2)) == 3, "reopen: still 3 clippings", str(len(clips(base2))))
    last = [l for l in hl_lines(base2) if "hl:pull" in l]
    res.ok(bool(last) and " i0 " in last[-1], "reopen: sync.log hl:pull i0", "; ".join(last))
    return res


# ---- h02 -----------------------------------------------------------------------------------------------

def h02_create(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h02", "Local clippings -> exit -> one POST each with BookFusion anchors (u16 after style/script, "
                        "emoji, decomposed Yo); exit again -> no POST")
    res_x = Result("h02x", "Local clipping without a source range (placed by its unique quote) -> POST with "
                           "offsets and quote_prefix/quote_suffix")
    epub, hb = ctx["hl_epub"], ctx["hl_book"]
    ch = bfhl.chapter_texts(epub)
    a = span(ch[2], "Para 2.6: ", 12, 7)     # after the body <style> and the <script>
    c = span(ch[3], "Абзац 3.5: ", 6, 6)     # after the emoji and the decomposed Yo
    d = span(ch[4], "Para 4.5: ", 9, 8)      # no source range: placed by the unique quote
    locals_ = [
        bfhl.native_clipping(2, ch[2].fw_text[a[0]:a[1]], TS + 1, a[0], a[1], "Styled", 600),
        bfhl.native_clipping(3, ch[3].fw_text[c[0]:c[1]], TS + 2, c[0], c[1], "Cyrillic", 700),
        bfhl.native_clipping(4, ch[4].fw_text[d[0]:d[1]], TS + 3, None, None, "Entity", 500),
    ]
    expected = []
    for spine, rng, clip in ((2, a, locals_[0]), (3, c, locals_[1]), (4, d, locals_[2])):
        s16, e16 = ch[spine].u16_range(*rng)
        expected.append({"book_id": 101, "chapter_index": spine, "start_offset": s16, "end_offset": e16,
                         "quote_text": clip["text"], "quote_prefix": ch[spine].prefix(rng[0]),
                         "quote_suffix": ch[spine].suffix(rng[1]), "added_at": bfhl.iso(clip["timestamp"])})
    position = b.remote_position(hb.word(1, "Para 1.2:"), T_REMOTE)
    base = b.make_sd("h02a-create", open_book=True, epub=epub)
    bfhl.write_clippings(base, b.BOOK_PATH, HL_TITLE, AUTHOR, locals_)
    code, log, reqs, _ = b.run_sim(base, routes(position), ["6000:BACK", "14000:QUIT"], shots=[(1200, "open")])
    common(res, log, reqs, code)
    note_reqs(res, base, "A")
    hr = hreqs(base)
    posts = creates(hr)
    res.ok(len(posts) == 3, "exit: exactly 3 POSTs (one per clipping)", str(hsummary(posts)))
    lines = log.splitlines()
    i_home = next((i for i, l in enumerate(lines) if "Entering activity: Home" in l), None)
    res.ok(i_home is not None, "the POSTs follow the exit to Home (exit delivery)")
    for exp in expected:
        r_ = res_x if exp["chapter_index"] == 4 else res
        got = next((p["json"] for p in posts if (p["json"] or {}).get("chapter_index") == exp["chapter_index"]), None)
        if got is None:
            r_.ok(False, "POST for chapter %d" % exp["chapter_index"], "missing")
            continue
        diff = {k: (got.get(k), v) for k, v in exp.items() if got.get(k) != v}
        r_.ok(not diff, "POST chapter %d: chapter_index/start/end/quote/prefix/suffix/added_at as computed from "
               "the EPUB" % exp["chapter_index"], "diff (got, expected): %s" % json.dumps(diff, ensure_ascii=False)
               if diff else json.dumps({k: got.get(k) for k in ("start_offset", "end_offset", "added_at",
                                                               "chapter_title")}, ensure_ascii=False))
        extra = set(got) - set(exp) - {"chapter_title"}
        r_.ok(not extra, "POST chapter %d sends no note/color it does not have" % exp["chapter_index"], str(extra))
    m = bfhl.read_map(base, 101)
    res.note("map: " + bfhl.map_summary(m))
    created = {(p["json"] or {}).get("chapter_index"): None for p in posts}
    stored = bfhl.remote_items(base)
    for clip in locals_:
        fp = bfhl.local_fp(clip["timestamp"], clip["spine"], clip["text"])
        e = entry_for(m, fp=fp)
        rid = next((i["id"] for i in stored if i["chapter_index"] == clip["spine"]), None)
        res.ok(e is not None and e["state"] == "Paired" and e["remoteId"] == rid and e["baseNote"] == 0,
               "spine %d clipping paired with the created id (base note empty)" % clip["spine"],
               "entry %s, created id %s" % (e and (e["state"], e["remoteId"], e["flagNames"]), rid))
    res.ok(bfhl.read_pending(base) == [], "pending.bin empty", str(bfhl.read_pending(base)))
    res.ok(len(clips(base)) == 3 and [r["key"] for r in clips(base)] == ["", "", ""],
           "the local clippings stay unbound (no key: the CrossPoint clipping sync still owns them)",
           str([r["key"] for r in clips(base)]))
    no_text_leak(res, base, log, [x["text"] for x in locals_])
    del created

    base2 = b.clone_sd(base, "h02b-exit-again", open_book=True)
    b.wait_pull_rate_limit(base2)
    items, next_id = carried(base)
    code, log, reqs, _ = b.run_sim(base2, routes(position, items, next_id=next_id), ["6000:BACK", "14000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base2, "B")
    hr = hreqs(base2)
    res.ok(not writes(hr), "reopen + exit: no POST/PATCH/DELETE", str(hsummary(writes(hr))))
    res.ok(len(bfhl.remote_items(base2)) == 3, "BookFusion still has 3 highlights", str(len(bfhl.remote_items(base2))))
    res_x.note("the same runs as h02 (%s, %s)" % (base, base2))
    return [res, res_x]


# ---- h03 -----------------------------------------------------------------------------------------------

def h03_adopt(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h03", "Adoption: local clippings whose text BookFusion already has (same anchors; same quote at "
                        "other offsets) -> no POST, pairs mapped")
    ch = bfhl.chapter_texts(b.fixture_epub())
    a = span(ch[3], "Para 3.7: ", 10, 7)
    c = span(ch[5], "Para 5.12: ", 20, 6)
    la = bfhl.native_clipping(3, ch[3].fw_text[a[0]:a[1]], TS + 10, a[0], a[1], "Chapter 3", 160)
    lc = bfhl.native_clipping(5, ch[5].fw_text[c[0]:c[1]], TS + 11, c[0], c[1], "Chapter 5", 280)
    ra = remote_item(6101, 3, ch[3], a)                       # same anchors (this device or KOReader)
    rc_quote = ch[5].fw_text[c[0]:c[1]].replace(" ", "  ", 1)  # a phone's copy: other offsets, spacing
    rc = remote_item(6102, 5, ch[5], c, shift=9, quote=rc_quote)
    rc["quote_prefix"], rc["quote_suffix"] = "", ""
    base = b.make_sd("h03-adopt", open_book=True)
    bfhl.write_clippings(base, b.BOOK_PATH, TITLE, AUTHOR, [la, lc])
    position = b.remote_position(ctx["early"], T_REMOTE)
    code, log, reqs, _ = b.run_sim(base, routes(position, [ra, rc]), ["6000:BACK", "14000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base, "run")
    hr = hreqs(base)
    res.ok(not creates(hr), "no POST (open and exit)", str(hsummary(creates(hr))))
    m = bfhl.read_map(base, 101)
    res.note("map: " + bfhl.map_summary(m))
    for clip, rid, kind in ((la, 6101, "same anchors"), (lc, 6102, "same quote, other offsets")):
        e = entry_for(m, fp=bfhl.local_fp(clip["timestamp"], clip["spine"], clip["text"]))
        res.ok(e is not None and e["state"] == "Paired" and e["remoteId"] == rid,
               "%s: local clipping paired with %d" % (kind, rid), str(e and (e["state"], e["remoteId"])))
    recs = clips(base)
    res.ok(len(recs) == 2, "no import copy of the adopted highlights (2 clippings)", str([r["key"] for r in recs]))
    res.ok(len(bfhl.remote_items(base)) == 2, "BookFusion still has 2 highlights")
    return res


# ---- h04 -----------------------------------------------------------------------------------------------

def h04_notes(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h04", "Notes: local edit -> PATCH; remote edit -> local note; both -> merged note on both sides")
    ch = bfhl.chapter_texts(b.fixture_epub())
    rng = span(ch[2], "Para 2.20: ", 5, 8)
    r1 = remote_item(7101, 2, ch[2], rng, note="first note")
    position = b.remote_position(ctx["early"], T_REMOTE)
    base_a = b.make_sd("h04a-import", open_book=True)
    code, log, reqs, _ = b.run_sim(base_a, routes(position, [r1]), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    m = bfhl.read_map(base_a, 101)
    e = entry_for(m, 7101)
    res.ok(e is not None and e["note"] == "first note", "setup: imported with its note", bfhl.map_summary(m))

    res.note("The local edits here are written the way the clipping list's note editor stores them (the pair's "
             "local note in b101.map, generation + 1); h12 drives the editor itself")

    def edit_local(base, text):
        mm = bfhl.read_map(base, 101)
        ent = entry_for(mm, 7101)
        ent["note"] = text
        mm["generation"] += 1
        bfhl.write_map(base, 101, mm)

    # B: local edit only -> PATCH (the open job pushes before it searches).
    base_b = b.clone_sd(base_a, "h04b-local-edit", open_book=True)
    edit_local(base_b, "first note + edited on the device")
    b.wait_pull_rate_limit(base_b)
    items, next_id = carried(base_a)
    code, log, reqs, _ = b.run_sim(base_b, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_b, "B")
    patches = [r for r in hreqs(base_b) if r["method"] == "PATCH"]
    res.ok(len(patches) == 1 and patches[0]["path"] == "/api/user/highlights/7101" and
           patches[0]["json"] == {"note": "first note + edited on the device"},
           "B: one PATCH /api/user/highlights/7101 {note: <local text>}", str(hsummary(patches)))
    remote = next((i for i in bfhl.remote_items(base_b) if i["id"] == 7101), {})
    m = bfhl.read_map(base_b, 101)
    e = entry_for(m, 7101)
    res.ok(remote.get("note") == "first note + edited on the device" and e and
           e["baseNote"] == bfhl.note_hash("first note + edited on the device"),
           "B: BookFusion has the edit; base = the sent note", "remote %r; %s" % (remote.get("note"),
                                                                                bfhl.map_summary(m)))

    # C: remote edit only -> local note follows, nothing sent.
    def remote_edit(text, stamp):
        def f(items_):
            for i in items_:
                if i["id"] == 7101:
                    i["note"], i["updated_at"] = text, stamp
            return items_
        return f

    base_c = b.clone_sd(base_b, "h04c-remote-edit", open_book=True)
    b.wait_pull_rate_limit(base_c)
    items, next_id = carried(base_b, remote_edit("changed on BookFusion", "2026-12-17T18:00:00.000Z"))
    code, log, reqs, _ = b.run_sim(base_c, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_c, "C")
    res.ok(not writes(hreqs(base_c)), "C: nothing sent", str(hsummary(writes(hreqs(base_c)))))
    e = entry_for(bfhl.read_map(base_c, 101), 7101)
    res.ok(e is not None and e["note"] == "changed on BookFusion" and e["baseNote"] == bfhl.note_hash(e["note"]),
           "C: local note := the BookFusion note, base updated", str(e and (e["note"], e["baseNote"])))
    res.ok(any(re.search(r"hl:pull .* n1 ", l) for l in hl_lines(base_c)), "C: sync.log counts one pulled note",
           "; ".join(hl_lines(base_c)))
    # Interop F2: the replaced note was this device's (PATCHed in B) and the new one does not contain it.
    rec = bfhl.read_recovery(base_c)
    res.ok(len(rec) == 1 and rec[0].get("kind") == "note_replaced" and rec[0].get("highlight_id") == 7101 and
           rec[0].get("note") == "first note + edited on the device",
           "C: the replaced device note is kept in the recovery file (kind note_replaced)",
           str([(r.get("kind"), r.get("highlight_id"), len(r.get("note", ""))) for r in rec]))

    # D: both sides changed -> merge, pushed back.
    base_d = b.clone_sd(base_c, "h04d-both-edited", open_book=True)
    edit_local(base_d, "local side D")
    b.wait_pull_rate_limit(base_d)
    items, next_id = carried(base_c, remote_edit("remote side D", "2026-12-17T19:00:00.000Z"))
    code, log, reqs, _ = b.run_sim(base_d, routes(position, items, next_id=next_id), ["6000:BACK", "14000:QUIT"],
                                   shots=[(1500, "toast")])
    common(res, log, reqs, code)
    note_reqs(res, base_d, "D")
    merged = "local side D\n[BookFusion] remote side D"
    patches = [r for r in hreqs(base_d) if r["method"] == "PATCH"]
    res.ok(bool(patches) and patches[-1]["json"] == {"note": merged} and
           all(p["json"] != {"note": "local side D"} or p["status"] != 200 for p in patches),
           "D: the PATCH that lands carries both texts (local + '\\n[BookFusion] ' + remote); the bare local text "
           "never overwrote the remote one", str(hsummary(patches)))
    remote = next((i for i in bfhl.remote_items(base_d) if i["id"] == 7101), {})
    e = entry_for(bfhl.read_map(base_d, 101), 7101)
    res.ok(remote.get("note") == merged and e is not None and e["note"] == merged,
           "D: merged note on both sides", "remote %r / local %r" % (remote.get("note"), e and e["note"]))
    res.ok(e is not None and e["baseNote"] == bfhl.note_hash(merged), "D: base = merged after the PATCH",
           str(e and e["baseNote"]))
    no_text_leak(res, base_d, log, ["local side D", "remote side D", "changed on BookFusion"])
    return res


# ---- h05 -----------------------------------------------------------------------------------------------

def h05_deletions(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h05", "Deletions: local delete -> DELETE; remote deletion -> clipping removed + recovery line "
                        "(after a 2nd complete list); 500 / truncated / empty list, or one without its exact count "
                        "header -> nothing removed")
    ch = bfhl.chapter_texts(b.fixture_epub())
    items0 = [remote_item(8101, 2, ch[2], span(ch[2], "Para 2.12: ", 3, 7)),
              remote_item(8102, 2, ch[2], span(ch[2], "Para 2.30: ", 3, 7), note="keep this note"),
              remote_item(8103, 3, ch[3], span(ch[3], "Para 3.10: ", 3, 7)),
              remote_item(8104, 3, ch[3], span(ch[3], "Para 3.20: ", 3, 7))]
    position = b.remote_position(ctx["early"], T_REMOTE)
    base_a = b.make_sd("h05a-import", open_book=True)
    code, log, reqs, _ = b.run_sim(base_a, routes(position, items0), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    recs = clips(base_a)
    res.ok(len(recs) == 4, "setup: 4 imports", str([r["key"][-4:] for r in recs]))
    first_id = int(recs[0]["key"][-4:]) if recs else 0

    # A2: delete the first clipping in the clipping list, exit -> DELETE.
    base_b = b.clone_sd(base_a, "h05b-local-delete", open_book=True)
    b.wait_pull_rate_limit(base_b)
    items, next_id = carried(base_a)
    code, log, reqs, _ = b.run_sim(base_b, routes(position, items, next_id=next_id),
                                   UI_DELETE_FIRST + ["15500:BACK", "17500:BACK", "19500:BACK", "28000:QUIT"],
                                   shots=[(9500, "list"), (12500, "delete-menu"), (15000, "after-delete"),
                                          (22000, "home")], timeout=60)
    common(res, log, reqs, code)
    note_reqs(res, base_b, "local delete")
    res.ok(bool(b.grep(log, r"Entering activity: Home")), "left the reader (exit delivery)")
    dels = [r for r in hreqs(base_b) if r["method"] == "DELETE"]
    res.ok(len(dels) == 1 and dels[0]["path"] == "/api/user/highlights/%d" % first_id and dels[0]["status"] == 204,
           "one DELETE /api/user/highlights/%d -> 204" % first_id, str(hsummary(dels)))
    res.ok(not any(i["id"] == first_id for i in bfhl.remote_items(base_b)) and len(bfhl.remote_items(base_b)) == 3,
           "BookFusion no longer has it", str([i["id"] for i in bfhl.remote_items(base_b)]))
    ev = bfhl.read_evidence(base_b, 101)
    res.ok(ev is None or all(x["zero"] for x in ev), "deletion evidence consumed", str(ev))
    e = entry_for(bfhl.read_map(base_b, 101), first_id)
    res.ok(e is None or e["state"] == "RemoteDeleted", "pair marked RemoteDeleted (or dropped)",
           str(e and (e["state"], e["flagNames"])))
    res.ok(len(clips(base_b)) == 3, "3 clippings left", str(len(clips(base_b))))

    # B1: 8102 deleted on BookFusion -> first complete list without it: nothing removed yet.
    gone = 8102

    def drop_gone(items_):
        return [i for i in items_ if i["id"] != gone]

    base_c = b.clone_sd(base_b, "h05c-remote-delete-1", open_book=True)
    b.wait_pull_rate_limit(base_c)
    items, next_id = carried(base_b, drop_gone)
    code, log, reqs, _ = b.run_sim(base_c, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_c, "remote delete, list 1")
    e = entry_for(bfhl.read_map(base_c, 101), gone)
    res.ok(len(clips(base_c)) == 3 and e is not None and e["missCount"] == 1,
           "list 1 without %d: clipping kept, missCount=1" % gone, "%d clippings; %s" % (
               len(clips(base_c)), e and (e["state"], e["missCount"])))

    # Failed, partial and suspicious lists from that state: nothing may be removed. A list that was cut off or
    # is over the size limit is logged with its own status (-14 incomplete, -13 oversize), not a bare -1.
    for name, faults, edit, logged in (("500", {"search_status": 500}, drop_gone, "http=500 "),
                                       ("truncated", {"total_count": 99}, drop_gone, None),
                                       ("short-count", {"total_count": 1}, drop_gone, None),
                                       ("no-count", {"no_total_count": True}, drop_gone, None),
                                       ("empty", None, lambda items_: [], None),
                                       ("cut", {"search_cut_after": 30}, drop_gone, "http=-14 "),
                                       ("oversize", {"search_pad_bytes": 6 * 1024 * 1024 + 4096}, drop_gone,
                                        "http=-13 ")):
        vb = b.clone_sd(base_c, "h05d-list-" + name, open_book=True)
        b.wait_pull_rate_limit(vb)
        items, next_id = carried(base_c, edit)
        # The oversize reply takes the simulator about 5 s to read up to the limit, and the check on open starts
        # a second after the page is shown ("reading comes first"): the book stays open long enough for it.
        script = ["10000:BACK", "16000:QUIT"] if name == "oversize" else ["6000:BACK", "12000:QUIT"]
        code, log, reqs, _ = b.run_sim(vb, routes(position, items, faults, next_id), script,
                                       shots=[(1500, "toast")])
        common(res, log, reqs, code)
        note_reqs(res, vb, name)
        e = entry_for(bfhl.read_map(vb, 101), gone)
        res.ok(len(clips(vb)) == 3 and not bfhl.read_recovery(vb) and not writes(hreqs(vb)),
               "%s list: nothing removed, nothing written to BookFusion, no recovery line" % name,
               "%d clippings, missCount %s, recovery %d, writes %s" % (
                   len(clips(vb)), e and e["missCount"], len(bfhl.read_recovery(vb)), hsummary(writes(hreqs(vb)))))
        if logged:
            res.ok(any(logged in line for line in hl_lines(vb)), "%s list: sync.log says %s" % (name, logged.strip()),
                   "; ".join(hl_lines(vb)))
        if name == "oversize":
            res.ok(any("http=-13 hl:list_too_large" in line for line in hl_lines(vb)),
                   "oversize list: sync.log names the outcome list_too_large", "; ".join(hl_lines(vb)))

    # B2: second complete list without it -> removed, recovery line written.
    base_e = b.clone_sd(base_c, "h05e-remote-delete-2", open_book=True)
    b.wait_pull_rate_limit(base_e)
    items, next_id = carried(base_c)
    code, log, reqs, _ = b.run_sim(base_e, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"],
                                   shots=[(1500, "toast")])
    common(res, log, reqs, code)
    note_reqs(res, base_e, "remote delete, list 2")
    recs = clips(base_e)
    gone_text = next(i["quote_text"] for i in items0 if i["id"] == gone)
    res.ok(len(recs) == 2 and all(not r["key"].endswith(str(gone)) for r in recs),
           "list 2 without %d: its clipping is removed" % gone, str([r["key"][-4:] for r in recs]))
    rec_lines = bfhl.read_recovery(base_e)
    line = next((x for x in rec_lines if x.get("highlight_id") == gone), None)
    res.ok(line is not None and line.get("text") == gone_text and line.get("note") == "keep this note" and
           line.get("book_id") == 101,
           "recovery file has the removed clipping (text, note, ids)", json.dumps(rec_lines, ensure_ascii=False))
    res.ok(not writes(hreqs(base_e)), "the local removal sends nothing to BookFusion",
           str(hsummary(writes(hreqs(base_e)))))
    no_text_leak(res, base_e, log, [gone_text, "keep this note"])
    return res


# ---- h06 -----------------------------------------------------------------------------------------------

def h06_lost_reply(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h06", "Lost POST reply (stored on BookFusion, connection dropped) -> next sync adopts it, no "
                        "second POST")
    ch = bfhl.chapter_texts(b.fixture_epub())
    rng = span(ch[4], "Para 4.8: ", 4, 7)
    clip = bfhl.native_clipping(4, ch[4].fw_text[rng[0]:rng[1]], TS + 20, rng[0], rng[1], "Chapter 4", 200)
    fp = bfhl.local_fp(clip["timestamp"], 4, clip["text"])
    position = b.remote_position(ctx["early"], T_REMOTE)
    base_a = b.make_sd("h06a-lost-reply", open_book=True)
    bfhl.write_clippings(base_a, b.BOOK_PATH, TITLE, AUTHOR, [clip])
    code, log, reqs, _ = b.run_sim(base_a, routes(position, faults={"drop_reply_after_commit": True}),
                                   ["6000:BACK", "16000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_a, "A")
    posts = creates(hreqs(base_a))
    res.ok(len(posts) == 1 and posts[0].get("dropped_after_commit"),
           "A: one POST, stored by BookFusion, reply dropped (no transparent resend)", str(hsummary(posts)))
    res.ok(len(bfhl.remote_items(base_a)) == 1, "A: BookFusion holds 1 highlight", str(bfhl.remote_items(base_a)))
    e = entry_for(bfhl.read_map(base_a, 101), fp=fp)
    res.ok(e is not None and e["state"] == "Creating" and ("Attempted" in e["flagNames"]),
           "A: the create stays journaled as 'may have landed' (Creating + Attempted)",
           str(e and (e["state"], e["flagNames"])))
    res.ok(101 in bfhl.read_pending(base_a), "A: book still pending", str(bfhl.read_pending(base_a)))

    base_b = b.clone_sd(base_a, "h06b-next-sync", open_book=True)
    b.wait_pull_rate_limit(base_b)
    items, next_id = carried(base_a)
    code, log, reqs, _ = b.run_sim(base_b, routes(position, items, next_id=next_id), ["6000:BACK", "14000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_b, "B")
    res.ok(not creates(hreqs(base_b)), "B: no second POST", str(hsummary(creates(hreqs(base_b)))))
    res.ok(len(bfhl.remote_items(base_b)) == 1, "B: BookFusion still holds exactly 1 highlight",
           str([i["id"] for i in bfhl.remote_items(base_b)]))
    landed = bfhl.remote_items(base_a)[0]["id"] if bfhl.remote_items(base_a) else None
    e = entry_for(bfhl.read_map(base_b, 101), fp=fp)
    res.ok(e is not None and e["state"] == "Paired" and e["remoteId"] == landed,
           "B: the clipping is paired with the landed highlight %s" % landed, str(e and (e["state"], e["remoteId"])))
    res.ok(len(clips(base_b)) == 1, "B: no import copy of it", str(len(clips(base_b))))
    return res


# ---- h07 -----------------------------------------------------------------------------------------------

def h07_edition(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h07", "Different edition (offsets/quotes of another copy) -> no highlight write either way, "
                        "'other copy' status")
    ch = bfhl.chapter_texts(b.fixture_epub())
    # Another edition: a longer front matter moves every offset; the quotes are found elsewhere.
    items = [remote_item(9101, 2, ch[2], span(ch[2], "Para 2.14: ", 3, 7), shift=311),
             remote_item(9102, 3, ch[3], span(ch[3], "Para 3.22: ", 3, 7), shift=311),
             remote_item(9103, 5, ch[5], span(ch[5], "Para 5.3: ", 3, 7), shift=311, note="other copy note")]
    rng = span(ch[4], "Para 4.30: ", 5, 6)
    clip = bfhl.native_clipping(4, ch[4].fw_text[rng[0]:rng[1]], TS + 30, rng[0], rng[1], "Chapter 4", 750)
    position = b.remote_position(ctx["early"], T_REMOTE)
    base = b.make_sd("h07-edition", open_book=True)
    bfhl.write_clippings(base, b.BOOK_PATH, TITLE, AUTHOR, [clip])
    code, log, reqs, _ = b.run_sim(base, routes(position, items), ["6000:BACK", "14000:QUIT"],
                                   shots=[(1200, "toast"), (2500, "toast-2")])
    common(res, log, reqs, code)
    note_reqs(res, base, "run")
    hr = hreqs(base)
    res.ok(not writes(hr), "no POST/PATCH/DELETE (open or exit)", str(hsummary(writes(hr))))
    res.ok(len(clips(base)) == 1, "no imports (1 clipping, the local one)", str([r["key"] for r in clips(base)]))
    m = bfhl.read_map(base, 101)
    res.note("map: " + bfhl.map_summary(m))
    res.ok(m is not None and m["flags"] & bfhl.MAP_EDITION_REFUSED, "map: editionRefused set", bfhl.map_summary(m))
    res.ok(any(re.search(r"hl:pull .* e1 ", l) for l in hl_lines(base)), "sync.log: e1 (edition refused)",
           "; ".join(hl_lines(base)))
    status = store_doc(base).get("lastStatus", "")
    res.ok("highlights" in status and "other copy" in status, "status line: highlights not synced, other copy",
           repr(status))
    if status != "BookFusion: position is from another copy":
        res.note("wording differs from the positions' 'BookFusion: position is from another copy' (design 4.10 "
                 "said reuse it): %r" % status)
    res.note("look at: %s/shots/toast.png" % base)

    # Same book, exit with highlight work queued: still nothing goes out.
    base2 = b.clone_sd(base, "h07b-edition-reopen", open_book=True)
    b.wait_pull_rate_limit(base2)
    code, log, reqs, _ = b.run_sim(base2, routes(position, items), ["6000:BACK", "14000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base2, "reopen")
    res.ok(not writes(hreqs(base2)), "reopen + exit: still no highlight write", str(hsummary(writes(hreqs(base2)))))
    res.ok(len(clips(base2)) == 1, "reopen: still no import")
    return res


# ---- h09 -----------------------------------------------------------------------------------------------

def h09_close_manual(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h09", "closeSync=Manual: nothing at exit; BOOKFUSION_SYNC in the reader sends the position and the "
                        "highlight; on Home it sends highlight-only work")
    ch = bfhl.chapter_texts(b.fixture_epub())
    rng = span(ch[3], "Para 3.15: ", 4, 7)
    clip = bfhl.native_clipping(3, ch[3].fw_text[rng[0]:rng[1]], TS + 40, rng[0], rng[1], "Chapter 3", 370)
    position = b.remote_position(ctx["early"], T_REMOTE)
    settings = {"shortPwrBtn": 41, "longPwrBtn": 0}
    base_a = b.make_sd("h09a-close-manual", open_book=True, store=b.store_json(close_sync=1), settings=settings)
    bfhl.write_clippings(base_a, b.BOOK_PATH, TITLE, AUTHOR, [clip])
    code, log, reqs, _ = b.run_sim(base_a, routes(position), ["3500:DOWN", "6000:BACK", "14000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_a, "A")
    hr = hreqs(base_a)
    res.ok(not writes(hr) and [r["method"] for r in reqs] == ["GET"],
           "A: exit sends nothing (open GET + open search only)", "%s | %s" % (
               [r["method"] for r in reqs], hsummary(hr)))
    res.ok(101 in bfhl.read_pending(base_a), "A: the create waits in pending.bin", str(bfhl.read_pending(base_a)))

    # B: reopen, BOOKFUSION_SYNC (short power press) in the reader.
    base_b = b.clone_sd(base_a, "h09b-reader-button", open_book=True)
    b.wait_pull_rate_limit(base_b)
    code, log, reqs, _ = b.run_sim(base_b, routes(position), ["4000:POWER", "12000:QUIT"],
                                   shots=[(4300, "syncing"), (5200, "synced"), (6500, "synced-2")])
    common(res, log, reqs, code)
    note_reqs(res, base_b, "B")
    hr = hreqs(base_b)
    posts = creates(hr)
    res.ok(len(posts) == 1 and (posts[0]["json"] or {}).get("quote_text") == clip["text"],
           "B: the button sends the highlight (one POST)", str(hsummary(posts)))
    res.ok([r["method"] for r in reqs] == ["GET", "GET", "POST"], "B: and the position (open GET, guard GET + POST)",
           str([(r["method"], r["path"]) for r in reqs]))
    pos_post = next((r for r in reqs if r["method"] == "POST"), None)
    res.ok(pos_post is not None and posts and pos_post["t"] <= posts[0]["t"], "B: position first, then highlights")
    status = store_doc(base_b).get("lastStatus", "")
    res.ok("highlight" in status, "B: status mentions highlights (R9)", repr(status))
    res.note("look at: %s/shots/synced.png" % base_b)

    # C: highlight-only work, BOOKFUSION_SYNC on Home.
    base_c = b.make_sd("h09c-home-button", open_book=True, store=b.store_json(close_sync=1), settings=settings)
    bfhl.write_clippings(base_c, b.BOOK_PATH, TITLE, AUTHOR, [clip])
    code, log, reqs, _ = b.run_sim(base_c, routes(position), ["6000:BACK", "14000:QUIT"])
    common(res, log, reqs, code)
    base_d = b.clone_sd(base_c, "h09d-home-button", open_book=False)
    code, log, reqs, _ = b.run_sim(base_d, routes(position), ["3000:POWER", "9000:QUIT"],
                                   shots=[(3400, "popup"), (5000, "popup-2")])
    common(res, log, reqs, code)
    note_reqs(res, base_d, "Home")
    posts = creates(hreqs(base_d))
    res.ok(len(posts) == 1, "Home button: the pending create is sent", str(hsummary(hreqs(base_d))))
    res.note("Home button: lastStatus %r (wording checked in h11)" % store_doc(base_d).get("lastStatus", ""))
    return res


# ---- h10 -----------------------------------------------------------------------------------------------

def h10_unplaced(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h10", "Unplaceable remote highlight -> skipped, counted, not retried on the next open; retried "
                        "when BookFusion changes it")
    ch = bfhl.chapter_texts(b.fixture_epub())
    good = remote_item(9501, 2, ch[2], span(ch[2], "Para 2.15: ", 3, 7))
    bad = remote_item(9502, 3, ch[3], span(ch[3], "Para 3.3: ", 3, 7),
                      quote="a sentence that this edition does not contain anywhere")
    bad["quote_prefix"] = bad["quote_suffix"] = ""
    position = b.remote_position(ctx["early"], T_REMOTE)
    base_a = b.make_sd("h10a-unplaced", open_book=True)
    code, log, reqs, _ = b.run_sim(base_a, routes(position, [good, bad]), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_a, "A")
    m = bfhl.read_map(base_a, 101)
    e = entry_for(m, 9502)
    res.ok(e is not None and e["state"] == "RemoteUnplaced" and e["reason"] == "NotFound",
           "A: 9502 remembered as RemoteUnplaced/NotFound", bfhl.map_summary(m))
    res.ok(len(clips(base_a)) == 1, "A: only the placeable one imported", str([r["key"][-4:] for r in clips(base_a)]))
    pulls = [l for l in hl_lines(base_a) if "hl:pull" in l]
    res.ok(bool(pulls) and " i1 " in pulls[-1] and " u1 " in pulls[-1], "A: sync.log counts i1 u1",
           "; ".join(pulls))

    base_b = b.clone_sd(base_a, "h10b-reopen", open_book=True)
    b.wait_pull_rate_limit(base_b)
    items, next_id = carried(base_a)
    code, log_b, reqs, _ = b.run_sim(base_b, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    common(res, log_b, reqs, code)
    note_reqs(res, base_b, "B")
    pulls = [l for l in hl_lines(base_b) if "hl:pull" in l]
    e_b = entry_for(bfhl.read_map(base_b, 101), 9502)
    after_list = log_b[log_b.rfind("hl:list"):]
    res.ok(bool(pulls) and " i0 " in pulls[-1] and "Stream OEBPS/ch3.xhtml" not in after_list,
           "B: not retried (no chapter pass over spine 3 after the list; hl:pull i0, the remembered one still "
           "counted in u)", "%s | ch3 passes after hl:list: %d" % (pulls[-1] if pulls else "-",
                                                                   after_list.count("Stream OEBPS/ch3.xhtml")))
    res.ok(e_b is not None and e_b["state"] == "RemoteUnplaced", "B: still remembered as unplaced",
           str(e_b and (e_b["state"], e_b["reason"])))
    status = store_doc(base_b).get("lastStatus", "")
    res.note("B: lastStatus %r (automatic opens do not set it)" % status)

    base_c = b.clone_sd(base_b, "h10c-changed", open_book=True)
    b.wait_pull_rate_limit(base_c)

    def bump(items_):
        for i in items_:
            if i["id"] == 9502:
                i["updated_at"] = "2026-12-17T20:00:00.000Z"
        return items_
    items, next_id = carried(base_b, bump)
    code, log, reqs, _ = b.run_sim(base_c, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_c, "C")
    pulls = [l for l in hl_lines(base_c) if "hl:pull" in l]
    after_list = log[log.rfind("hl:list"):]
    e_c = entry_for(bfhl.read_map(base_c, 101), 9502)
    res.ok(bool(pulls) and " u1 " in pulls[-1] and "Stream OEBPS/ch3.xhtml" in after_list,
           "C: updated_at changed -> tried again (a chapter pass over spine 3, still u1)",
           "%s | ch3 passes after hl:list: %d" % (pulls[-1] if pulls else "-",
                                                  after_list.count("Stream OEBPS/ch3.xhtml")))
    res.ok(e_c is not None and e_c["state"] == "RemoteUnplaced", "C: still unplaced (the quote is still absent)",
           str(e_c and (e_c["state"], e_c["reason"])))
    return res


# ---- h11 -----------------------------------------------------------------------------------------------

def h11_status_settings(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h11", "Settings > BookFusion shows 'Highlights & notes' and toggles it; a manual sync's status "
                        "names highlights")
    base = b.make_sd("h11a-settings-row")
    code, log, reqs, _ = b.run_sim(base, {"unmatched": "fail", "routes": []},
                                   ctx["SETTINGS_PATH"] + ["7500:" + TAP_BF_HIGHLIGHTS, "10500:QUIT"],
                                   shots=[(7200, "bookfusion-settings"), (9500, "after-toggle")])
    common(res, log, reqs, code)
    doc = store_doc(base)
    res.ok(doc.get("syncHighlights") is False, "tapping the row turns 'Highlights & notes' Off (store)",
           "syncHighlights=%s" % doc.get("syncHighlights"))
    res.ok(not reqs and not hreqs(base), "the settings screen sends no request")
    res.note("look at: %s/shots/bookfusion-settings.png ('Highlights & notes  On'), after-toggle.png ('Off')" % base)

    # Manual sync in the reader with highlight changes (an import): status and toast name highlights.
    ch = bfhl.chapter_texts(b.fixture_epub())
    item = remote_item(9801, 2, ch[2], span(ch[2], "Para 2.25: ", 3, 7))
    settings = {"shortPwrBtn": 41, "longPwrBtn": 0}
    position = b.remote_position(ctx["early"], T_REMOTE)
    base1 = b.make_sd("h11b-setup", open_book=True, store=b.store_json(close_sync=1), settings=settings)
    code, log, reqs, _ = b.run_sim(base1, routes(position), ["6000:BACK", "10000:QUIT"])
    common(res, log, reqs, code)
    base2 = b.clone_sd(base1, "h11c-manual-status", open_book=True)
    doc = store_doc(base2)
    doc["openSync"] = 2
    b.write_json(os.path.join(base2, "sd", ".crosspoint", "bookfusion.json"), doc)
    code, log, reqs, _ = b.run_sim(base2, routes(position, [item]), ["3000:POWER", "10000:QUIT"],
                                   shots=[(3300, "syncing"), (4200, "toast"), (5500, "toast-2")])
    common(res, log, reqs, code)
    note_reqs(res, base2, "manual")
    status = store_doc(base2).get("lastStatus", "")
    res.ok(status == "BookFusion: synced · highlights: 1", "manual sync status 'BookFusion: synced · "
           "highlights: 1'", repr(status))
    res.ok(len(clips(base2)) == 1, "the highlight was imported by the manual sync", str(len(clips(base2))))
    res.note("look at: %s/shots/toast.png" % base2)

    # BOOKFUSION_SYNC on Home with highlight-only work (a clipping made in the reader, closeSync=Manual).
    rng = span(ch[3], "Para 3.16: ", 4, 7)
    clip = bfhl.native_clipping(3, ch[3].fw_text[rng[0]:rng[1]], TS + 50, rng[0], rng[1], "Chapter 3", 380)
    base3 = b.make_sd("h11d-home-setup", open_book=True, store=b.store_json(close_sync=1), settings=settings)
    bfhl.write_clippings(base3, b.BOOK_PATH, TITLE, AUTHOR, [clip])
    code, log, reqs, _ = b.run_sim(base3, routes(position), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    base4 = b.clone_sd(base3, "h11e-home-button", open_book=False)
    code, log, reqs, _ = b.run_sim(base4, routes(position), ["3000:POWER", "9000:QUIT"],
                                   shots=[(3400, "popup"), (5000, "popup-2")])
    common(res, log, reqs, code)
    note_reqs(res, base4, "Home")
    status = store_doc(base4).get("lastStatus", "")
    res.ok(len(creates(hreqs(base4))) == 1, "Home button: the clipping is sent (one POST)",
           str(hsummary(hreqs(base4))))
    res.ok("highlight" in status, "Home button: status/popup names the highlights it sent (R9)", repr(status))
    res.note("look at: %s/shots/popup.png" % base4)
    return res


# ---- h12 -----------------------------------------------------------------------------------------------

def h12_note_editor(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h12", "Notes on the device: an imported note shows under its clipping; 'Note' in the clipping menu "
                        "edits it (one PATCH) or adds one to a new clipping (sent with its POST)")
    ch = bfhl.chapter_texts(b.fixture_epub())
    r1 = remote_item(7201, 2, ch[2], span(ch[2], "Para 2.12: ", 3, 7), note="tide table")
    position = b.remote_position(ctx["early"], T_REMOTE)
    base_a = b.make_sd("h12a-import", open_book=True)
    code, log, reqs, _ = b.run_sim(base_a, routes(position, [r1]), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    e = entry_for(bfhl.read_map(base_a, 101), 7201)
    res.ok(e is not None and e["note"] == "tide table", "setup: imported with its note", str(e and e["note"]))

    # B: open the clipping, read the note, edit it with the keyboard (append " ok"), leave the book -> PATCH.
    base_b = b.clone_sd(base_a, "h12b-edit-note", open_book=True)
    b.wait_pull_rate_limit(base_b)
    items, next_id = carried(base_a)
    script = UI_NOTE_EDITOR + ["18500:" + KEY_SPACE, "19500:" + KEY_O, "20500:" + KEY_K, "22000:" + KEY_OK,
                               "25000:BACK", "27000:BACK", "29000:BACK", "38000:QUIT"]
    code, log, reqs, _ = b.run_sim(base_b, routes(position, items, next_id=next_id), script,
                                   shots=[(10500, "detail"), (15300, "menu"), (18000, "keyboard"),
                                          (21500, "keyboard-typed"), (24000, "detail-edited"), (33000, "home")],
                                   timeout=70)
    common(res, log, reqs, code)
    note_reqs(res, base_b, "B")
    res.note("look at: %s/shots/detail.png (the note under the clipping), menu.png ('Note'), keyboard.png, "
             "detail-edited.png" % base_b)
    patches = [r for r in hreqs(base_b) if r["method"] == "PATCH"]
    res.ok(len(patches) == 1 and patches[0]["path"] == "/api/user/highlights/7201" and
           patches[0]["json"] == {"note": "tide table ok"} and patches[0]["status"] == 200,
           "B: the edit made in the clipping list goes out as one PATCH {note: 'tide table ok'}", str(hsummary(patches)))
    res.ok(not creates(hreqs(base_b)) and not [r for r in hreqs(base_b) if r["method"] == "DELETE"],
           "B: nothing else is written", str(hsummary(writes(hreqs(base_b)))))
    remote = next((i for i in bfhl.remote_items(base_b) if i["id"] == 7201), {})
    e = entry_for(bfhl.read_map(base_b, 101), 7201)
    res.ok(remote.get("note") == "tide table ok" and e is not None and e["note"] == "tide table ok" and
           e["baseNote"] == bfhl.note_hash("tide table ok"),
           "B: BookFusion and the device hold the edited note; base = the sent note",
           "remote %r; local %r" % (remote.get("note"), e and e["note"]))
    res.ok(len(clips(base_b)) == 1, "B: still one clipping", str(len(clips(base_b))))
    res.ok(not b.grep(log, r"hl:skip:map_changed"), "B: the edit did not race the open reconcile")
    no_text_leak(res, base_b, log, ["tide table"])

    # C: a clipping made on the device (closeSync=Manual, so it is not sent at once) gets a note in the list.
    rng = span(ch[3], "Para 3.18: ", 4, 7)
    clip = bfhl.native_clipping(3, ch[3].fw_text[rng[0]:rng[1]], TS + 60, rng[0], rng[1], "Chapter 3", 390)
    fp = bfhl.local_fp(clip["timestamp"], 3, clip["text"])
    settings = {"shortPwrBtn": 41, "longPwrBtn": 0}
    base_c = b.make_sd("h12c-new-clipping-note", open_book=True, store=b.store_json(close_sync=1), settings=settings)
    bfhl.write_clippings(base_c, b.BOOK_PATH, TITLE, AUTHOR, [clip])
    script = UI_NOTE_EDITOR + ["18500:" + KEY_H, "19500:" + KEY_I, "21000:" + KEY_OK,
                               "24000:BACK", "26000:BACK", "28000:BACK", "34000:QUIT"]
    code, log, reqs, _ = b.run_sim(base_c, routes(position), script,
                                   shots=[(10500, "detail"), (18000, "keyboard"), (23000, "detail-note")], timeout=60)
    common(res, log, reqs, code)
    note_reqs(res, base_c, "C")
    res.ok(not writes(hreqs(base_c)), "C: closeSync=Manual: nothing sent at exit", str(hsummary(writes(hreqs(base_c)))))
    e = entry_for(bfhl.read_map(base_c, 101), fp=fp)
    res.ok(e is not None and e["state"] == "Creating" and e["note"] == "hi",
           "C: the waiting create carries the note typed in the list", str(e and (e["state"], e["note"])))
    res.ok(101 in bfhl.read_pending(base_c), "C: the book waits in pending.bin", str(bfhl.read_pending(base_c)))
    res.note("look at: %s/shots/detail-note.png" % base_c)

    # D: BOOKFUSION_SYNC on Home sends the create with its note.
    base_d = b.clone_sd(base_c, "h12d-home-send", open_book=False)
    code, log, reqs, _ = b.run_sim(base_d, routes(position), ["3000:POWER", "9000:QUIT"],
                                   shots=[(3400, "popup"), (5000, "popup-2")])
    common(res, log, reqs, code)
    note_reqs(res, base_d, "D")
    posts = creates(hreqs(base_d))
    body = (posts[0]["json"] or {}) if posts else {}
    res.ok(len(posts) == 1 and body.get("note") == "hi" and body.get("quote_text") == clip["text"] and
           posts[0]["status"] == 201, "D: one POST with the clipping and its note", str(hsummary(posts)))
    e = entry_for(bfhl.read_map(base_d, 101), fp=fp)
    res.ok(e is not None and e["state"] == "Paired" and e["baseNote"] == bfhl.note_hash("hi"),
           "D: paired, base = the sent note", str(e and (e["state"], e["baseNote"])))
    status = store_doc(base_d).get("lastStatus", "")
    res.ok(status == "BookFusion: synced · highlights: 1", "D: Home status 'BookFusion: synced · highlights: 1'",
           repr(status))
    return res


# ---- h13 -----------------------------------------------------------------------------------------------

def h13_unreadable_map(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h13", "A highlight map that cannot be read is never replaced by an empty one: a damaged file is "
                        "kept aside as b<id>.map.bad; one from a later firmware, or one that cannot be opened (a "
                        "read error), stays untouched and its unsent note is sent once the map is readable again")
    ch = bfhl.chapter_texts(b.fixture_epub())
    items0 = [remote_item(8301, 2, ch[2], span(ch[2], "Para 2.12: ", 3, 7)),
              remote_item(8302, 3, ch[3], span(ch[3], "Para 3.10: ", 3, 7), note="note kept on BookFusion")]
    offline = "typed offline, not sent yet"
    position = b.remote_position(ctx["early"], T_REMOTE)
    base_a = b.make_sd("h13a-import", open_book=True)
    code, log, reqs, _ = b.run_sim(base_a, routes(position, items0), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    res.ok(len(clips(base_a)) == 2, "setup: 2 imports", str(len(clips(base_a))))

    def seed(base):
        """The map with a note typed on the device that no sync has sent; returns the map file path."""
        m = bfhl.read_map(base, 101)
        e = entry_for(m, 8301)
        e["note"] = offline
        m["generation"] += 1
        bfhl.write_map(base, 101, m)  # also removes .bak and .tmp
        return bfhl.map_path(base, 101)

    def siblings(path):
        folder = os.path.dirname(path)
        return sorted(n for n in os.listdir(folder) if n.startswith("b101.map"))

    # B: damaged (the checksum fails and there is no backup).
    base_b = b.clone_sd(base_a, "h13b-damaged", open_book=True)
    path = seed(base_b)
    with open(path, "rb") as f:
        damaged = bytearray(f.read())
    damaged[-1] ^= 0xFF
    with open(path, "wb") as f:
        f.write(bytes(damaged))
    b.wait_pull_rate_limit(base_b)
    items, next_id = carried(base_a)
    code, log, reqs, _ = b.run_sim(base_b, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_b, "damaged")
    aside = path + ".bad"
    kept = open(aside, "rb").read() if os.path.exists(aside) else None
    res.ok(kept == bytes(damaged), "damaged: the unreadable file is kept, byte for byte, as b101.map.bad",
           "files: %s" % siblings(path))
    res.ok(kept is not None and offline.encode() in kept, "damaged: the kept file still holds the unsent note")
    res.ok(any("hl:map_set_aside" in l for l in hl_lines(base_b)), "damaged: sync.log says hl:map_set_aside",
           "; ".join(hl_lines(base_b)))
    res.ok(not writes(hreqs(base_b)), "damaged: nothing written to BookFusion", str(hsummary(writes(hreqs(base_b)))))
    res.ok(len(clips(base_b)) == 2 and len(bfhl.remote_items(base_b)) == 2,
           "damaged: both clippings and both BookFusion highlights are still there",
           "%d clippings, %d remote" % (len(clips(base_b)), len(bfhl.remote_items(base_b))))
    m = bfhl.read_map(base_b, 101)
    res.ok(m is not None and all((entry_for(m, i) or {}).get("state") == "Paired" for i in (8301, 8302)),
           "damaged: sync goes on with a new map (the imports are paired again by their key)", bfhl.map_summary(m))

    # C: written by a later firmware (valid checksum, format version 2).
    base_c = b.clone_sd(base_a, "h13c-later-version", open_book=True)
    path = seed(base_c)
    with open(path, "rb") as f:
        payload = bytearray(f.read()[:-4])
    res.ok(payload[4:8] == b"BFH1" and payload[8] == 1, "setup: the map is format version 1", str(bytes(payload[4:9])))
    payload[8] = 2
    bfhl.write_syncfile(path, bytes(payload))
    with open(path, "rb") as f:
        later = f.read()
    b.wait_pull_rate_limit(base_c)
    items, next_id = carried(base_a)
    code, log, reqs, _ = b.run_sim(base_c, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_c, "later version")
    with open(path, "rb") as f:
        after = f.read()
    res.ok(after == later and siblings(path) == ["b101.map"],
           "later version: the map file is untouched (not rewritten, not renamed, no backup rotation)",
           "same bytes: %s; files: %s" % (after == later, siblings(path)))
    res.ok(any("hl:skip:map_unreadable" in l for l in hl_lines(base_c)),
           "later version: sync.log says hl:skip:map_unreadable", "; ".join(hl_lines(base_c)))
    res.ok(not writes(hreqs(base_c)), "later version: nothing written to BookFusion",
           str(hsummary(writes(hreqs(base_c)))))
    res.ok(len(clips(base_c)) == 2 and len(bfhl.remote_items(base_c)) == 2,
           "later version: both clippings and both BookFusion highlights are still there",
           "%d clippings, %d remote" % (len(clips(base_c)), len(bfhl.remote_items(base_c))))
    res.ok(not bfhl.read_recovery(base_c), "later version: no clipping was removed (no recovery line)")

    # D: the map is readable again (the firmware that knows it is back): the unsent note goes out.
    base_d = b.clone_sd(base_c, "h13d-readable-again", open_book=True)
    path = bfhl.map_path(base_d, 101)
    with open(path, "rb") as f:
        payload = bytearray(f.read()[:-4])
    payload[8] = 1
    bfhl.write_syncfile(path, bytes(payload))
    b.wait_pull_rate_limit(base_d)
    items, next_id = carried(base_c)
    code, log, reqs, _ = b.run_sim(base_d, routes(position, items, next_id=next_id), ["6000:BACK", "16000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_d, "readable again")
    patches = [r for r in hreqs(base_d) if r["method"] == "PATCH"]
    res.ok(len(patches) == 1 and patches[0]["path"] == "/api/user/highlights/8301" and
           (patches[0]["json"] or {}).get("note") == offline,
           "readable again: the note typed before is PATCHed to BookFusion (it was never lost)",
           str(hsummary(patches)))
    remote = next((i for i in bfhl.remote_items(base_d) if i["id"] == 8301), {})
    res.ok(remote.get("note") == offline, "readable again: BookFusion has the note", repr(remote.get("note")))
    no_text_leak(res, base_d, log, [offline, "note kept on BookFusion"])

    # E: the file cannot be opened (a read error, not damage): it stays where it is, under its own name. The
    # simulator runs as root of its own user namespace, so file modes do not stop it; a link to a file of the
    # real root does (it is there, and opening it fails). The map itself waits outside the folder meanwhile.
    base_e = b.clone_sd(base_a, "h13e-read-error", open_book=True)
    path = seed(base_e)
    with open(path, "rb") as f:
        intact = f.read()
    held = os.path.join(base_e, "held-b101.map")
    blocker = next((c for c in ("/sys/bus/platform/drivers_probe", "/etc/shadow")
                    if os.path.exists(c) and os.stat(c).st_uid == 0 and not os.access(c, os.R_OK)), None)
    res.ok(blocker is not None, "read error: setup, a file that exists and cannot be opened", str(blocker))
    os.rename(path, held)
    os.symlink(blocker or "/nonexistent", path)
    b.wait_pull_rate_limit(base_e)
    items, next_id = carried(base_a)
    try:
        code, log, reqs, _ = b.run_sim(base_e, routes(position, items, next_id=next_id), ["6000:BACK", "12000:QUIT"])
    finally:
        untouched = os.path.islink(path) and siblings(path) == ["b101.map"]
        found = siblings(path)
        for name in found:
            if os.path.islink(os.path.join(os.path.dirname(path), name)):
                os.remove(os.path.join(os.path.dirname(path), name))
        if untouched:
            os.rename(held, path)  # the card answers again
    common(res, log, reqs, code)
    note_reqs(res, base_e, "read error")
    res.ok(untouched and open(path, "rb").read() == intact,
           "read error: the map file is untouched (not renamed to .bad, no new map begun)", "files: %s" % found)
    res.ok(any("hl:skip:map_unreadable" in l for l in hl_lines(base_e)) and
           not any("hl:map_set_aside" in l for l in hl_lines(base_e)),
           "read error: sync.log says hl:skip:map_unreadable and not hl:map_set_aside", "; ".join(hl_lines(base_e)))
    res.ok(not writes(hreqs(base_e)), "read error: nothing written to BookFusion",
           str(hsummary(writes(hreqs(base_e)))))
    res.ok(len(clips(base_e)) == 2 and not bfhl.read_recovery(base_e),
           "read error: both clippings are still there, none was removed", str(len(clips(base_e))))

    # F: the card answers again: the note typed before the read error goes out.
    base_f = b.clone_sd(base_e, "h13f-read-again", open_book=True)
    b.wait_pull_rate_limit(base_f)
    items, next_id = carried(base_e)
    code, log, reqs, _ = b.run_sim(base_f, routes(position, items, next_id=next_id), ["6000:BACK", "16000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_f, "read again")
    patches = [r for r in hreqs(base_f) if r["method"] == "PATCH"]
    res.ok(len(patches) == 1 and patches[0]["path"] == "/api/user/highlights/8301" and
           (patches[0]["json"] or {}).get("note") == offline,
           "read again: the note typed before the read error is PATCHed to BookFusion", str(hsummary(patches)))
    no_text_leak(res, base_f, log, [offline, "note kept on BookFusion"])
    return res


# ---- h14 -----------------------------------------------------------------------------------------------

def h14_oversize(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h14", "One BookFusion highlight with a note larger than the list buffer (24 KiB) no longer "
                        "blocks the book: the others are imported, a new clipping is still created, the large one "
                        "is remembered as not shown here and left alone on BookFusion")
    ch = bfhl.chapter_texts(b.fixture_epub())
    small = remote_item(9701, 2, ch[2], span(ch[2], "Para 2.15: ", 3, 7))
    huge_note = " ".join("filler%04d" % i for i in range(3000))  # ~30 KB, invented
    huge = remote_item(9702, 3, ch[3], span(ch[3], "Para 3.10: ", 3, 7), note=huge_note)
    rng = span(ch[4], "Para 4.8: ", 4, 7)
    clip = bfhl.native_clipping(4, ch[4].fw_text[rng[0]:rng[1]], TS + 30, rng[0], rng[1], "Chapter 4", 200)
    fp = bfhl.local_fp(clip["timestamp"], 4, clip["text"])
    position = b.remote_position(ctx["early"], T_REMOTE)
    base = b.make_sd("h14-oversize", open_book=True)
    bfhl.write_clippings(base, b.BOOK_PATH, TITLE, AUTHOR, [clip])
    code, log, reqs, _ = b.run_sim(base, routes(position, [small, huge]), ["6000:BACK", "16000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base, "open + exit")
    res.ok(len(json.dumps(huge)) > 24 * 1024, "setup: the element is larger than the 24 KiB element buffer",
           str(len(json.dumps(huge))))
    m = bfhl.read_map(base, 101)
    e = entry_for(m, 9702)
    res.ok(e is not None and e["state"] == "RemoteUnplaced" and e["reason"] == "Oversize",
           "the large highlight is remembered as RemoteUnplaced/Oversize", bfhl.map_summary(m))
    keys = [r["key"][-4:] for r in clips(base)]
    res.ok("9701" in keys and "9702" not in keys and len(keys) == 2,
           "the other highlight is imported, the large one is not", str(keys))
    posts = creates(hreqs(base))
    res.ok(len(posts) == 1 and posts[0]["status"] == 201,
           "the new clipping is created on BookFusion (the list counts as complete)", str(hsummary(posts)))
    e = entry_for(m, fp=fp)
    res.ok(e is not None and e["state"] == "Paired", "its pair is in the map", str(e and e["state"]))
    remote = {i["id"]: i for i in bfhl.remote_items(base)}
    res.ok(9702 in remote and remote[9702].get("note") == huge_note and
           not [r for r in hreqs(base) if r["method"] in ("PATCH", "DELETE")],
           "the large highlight and its note are untouched on BookFusion (no PATCH, no DELETE)",
           str(hsummary(writes(hreqs(base)))))
    res.ok(not any(" partial" in l for l in hl_lines(base)), "no list is logged as partial",
           "; ".join(l for l in hl_lines(base) if "partial" in l))
    no_text_leak(res, base, log, [huge_note[:40], clip["text"]])
    return res


# ---- h15 -----------------------------------------------------------------------------------------------

def h15_list_too_large(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h15", "A list over the device's limits (more than 2000 highlights, or a reply over 6 MiB) is "
                        "logged as list_too_large; only the one search is sent (no paging), nothing is created "
                        "or deleted")
    ch = bfhl.chapter_texts(b.fixture_epub())
    rng = span(ch[4], "Para 4.8: ", 4, 7)
    clip = bfhl.native_clipping(4, ch[4].fw_text[rng[0]:rng[1]], TS + 40, rng[0], rng[1], "Chapter 4", 200)
    fp = bfhl.local_fp(clip["timestamp"], 4, clip["text"])
    position = b.remote_position(ctx["early"], T_REMOTE)

    def many(count, note=None):
        # Highlights without a chapter or offsets: nothing to place (and no say about the edition), so the
        # run stays short.
        items = []
        for i in range(count):
            item = {"id": 20000 + i, "book_id": 101, "quote_text": "invented quote %d" % i, "quote_prefix": "",
                    "quote_suffix": "", "color": "#ffff33", "added_at": ADDED, "updated_at": ADDED}
            if note:
                item["note"] = note
            items.append(item)
        return items

    for name, items in (("count", many(2001)), ("bytes", many(1800, "n" * 3600))):
        base = b.make_sd("h15-" + name, open_book=True)
        bfhl.write_clippings(base, b.BOOK_PATH, TITLE, AUTHOR, [clip])
        code, log, reqs, _ = b.run_sim(base, routes(position, items), ["9000:BACK", "20000:QUIT"], timeout=90)
        common(res, log, reqs, code)
        lines = hl_lines(base)
        for line in lines:
            res.note("%s sync.log: %s" % (name, line))
        res.ok(any("list_too_large" in l for l in lines), "%s: sync.log names the outcome list_too_large" % name,
               "; ".join(lines))
        searches = [r for r in hreqs(base) if r["path"].startswith("/api/user/highlights/search")]
        res.ok(bool(searches) and all((r["body"] or "") == '{"book_id":101}' for r in searches),
               "%s: every search is the plain full-list request (no page parameter)" % name,
               str(hsummary(searches)[:4]))
        res.ok(not writes(hreqs(base)), "%s: nothing created, changed or deleted on BookFusion" % name,
               str(hsummary(writes(hreqs(base)))))
        res.ok(len(bfhl.remote_items(base)) == len(items), "%s: BookFusion still holds every highlight" % name,
               str(len(bfhl.remote_items(base))))
        e = entry_for(bfhl.read_map(base, 101), fp=fp)
        res.ok(len(clips(base)) == 1 and e is not None and e["state"] == "Creating",
               "%s: the clipping made here is kept, its create waits in the map" % name,
               "%d clippings, entry %s" % (len(clips(base)), e and (e["state"], e["flagNames"])))
    return res


# ---- h16 -----------------------------------------------------------------------------------------------

def h16_only_highlight_deleted(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h16", "The book's only highlight is deleted on BookFusion: the empty lists remove nothing, the "
                        "third one asks ('deleted there, sync now to remove: 1'), a manual sync then removes the "
                        "clipping with a recovery line")
    ch = bfhl.chapter_texts(b.fixture_epub())
    item = remote_item(9901, 2, ch[2], span(ch[2], "Para 2.25: ", 3, 7), note="note of the only one")
    settings = {"shortPwrBtn": 41, "longPwrBtn": 0}  # short power press: BookFusion sync now
    position = b.remote_position(ctx["early"], T_REMOTE)
    base = b.make_sd("h16a-import", open_book=True, settings=settings)
    code, log, reqs, _ = b.run_sim(base, routes(position, [item]), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    res.ok(len(clips(base)) == 1, "setup: the highlight is imported", str(len(clips(base))))

    for n in (1, 2, 3, 4):
        nxt = b.clone_sd(base, "h16b-empty-list-%d" % n, open_book=True)
        b.wait_pull_rate_limit(nxt)
        code, log, reqs, _ = b.run_sim(nxt, routes(position, []), ["6000:BACK", "12000:QUIT"],
                                       shots=[(2500, "toast")])
        common(res, log, reqs, code)
        base = nxt
        pulls = [l for l in hl_lines(base) if "hl:pull" in l]
        res.note("list %d sync.log: %s" % (n, pulls[-1] if pulls else "-"))
        m = bfhl.read_map(base, 101)
        status = store_doc(base).get("lastStatus", "")
        res.ok(len(clips(base)) == 1 and not bfhl.read_recovery(base) and not writes(hreqs(base)),
               "empty list %d (automatic): nothing removed, nothing sent" % n,
               "%d clippings, streak %s" % (len(clips(base)), m and m.get("suspiciousStreak")))
        if n == 3:
            res.ok("sync now to remove: 1" in status and bool(pulls) and " d1 " in pulls[-1],
                   "the third identical list asks on the status line and counts d1", "%r; %s" % (
                       status, pulls[-1] if pulls else "-"))
            res.note("look at: %s/shots/toast.png" % base)
        elif n < 3:
            res.ok("sync now to remove" not in status, "list %d does not ask yet" % n, repr(status))

    last = b.clone_sd(base, "h16c-manual", open_book=True)
    code, log, reqs, _ = b.run_sim(last, routes(position, []), ["3000:POWER", "10000:QUIT"],
                                   shots=[(4200, "toast")])
    common(res, log, reqs, code)
    note_reqs(res, last, "manual")
    res.ok(len(clips(last)) == 0, "the manual sync removes the clipping", str(len(clips(last))))
    line = next((x for x in bfhl.read_recovery(last) if x.get("highlight_id") == 9901), None)
    res.ok(line is not None and line.get("text") == item["quote_text"] and
           line.get("note") == "note of the only one",
           "the recovery file has its text and note", json.dumps(bfhl.read_recovery(last), ensure_ascii=False))
    res.ok(not writes(hreqs(last)), "nothing is sent to BookFusion for it", str(hsummary(writes(hreqs(last)))))
    no_text_leak(res, last, log, [item["quote_text"], "note of the only one"])
    return res


# ---- h17 -----------------------------------------------------------------------------------------------

def h17_server_busy(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h17", "BookFusion answers 429 with Retry-After to a create: the delivery stops at once (one "
                        "request, not one per highlight), the next automatic sync inside the wait sends nothing, "
                        "a manual sync goes out and creates all, and its answer ends the wait")
    ch = bfhl.chapter_texts(b.fixture_epub())
    clipsin = []
    for n, (marker, chap) in enumerate((("Para 4.8: ", 4), ("Para 3.16: ", 3), ("Para 2.20: ", 2))):
        rng = span(ch[chap], marker, 4, 7)
        clipsin.append(bfhl.native_clipping(chap, ch[chap].fw_text[rng[0]:rng[1]], TS + 50 + n, rng[0], rng[1],
                                            "Chapter %d" % chap, 200))
    settings = {"shortPwrBtn": 41, "longPwrBtn": 0}  # short power press: BookFusion sync now
    position = b.remote_position(ctx["early"], T_REMOTE)
    busy = b.route("hl_busy", "POST", b.BASE + "/api/user/highlights", status=429, body={"error": "slow down"},
                   headers=POST_HEADERS)
    busy["headers"] = {"Retry-After": "600"}

    base_a = b.make_sd("h17a-busy", open_book=True, settings=settings)
    bfhl.write_clippings(base_a, b.BOOK_PATH, TITLE, AUTHOR, clipsin)
    r = routes(position)
    r["routes"].append(busy)
    code, log, reqs, _ = b.run_sim(base_a, r, ["6000:BACK", "16000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_a, "A")
    posts = [q for q in hreqs(base_a) if q["method"] == "POST" and q["path"] == "/api/user/highlights"]
    res.ok(len(posts) == 1 and posts[0]["status"] == 429,
           "A: the first 429 ends the delivery: one create request for three clippings", str(hsummary(posts)))
    res.ok(any("hl:server_busy wait=600s" in l for l in hl_lines(base_a)), "A: sync.log has hl:server_busy wait=600s",
           "; ".join(hl_lines(base_a)[-3:]))
    res.ok(os.path.exists(os.path.join(base_a, "sd", ".crosspoint", "bookfusion-hl", "busy.bin")),
           "A: the not-before time is on the SD card (busy.bin)")
    res.ok(101 in bfhl.read_pending(base_a) and len(clips(base_a)) == 3,
           "A: the three clippings are kept and the book stays queued", str(bfhl.read_pending(base_a)))
    after = [q for q in reqs if (q.get("t") or 0) > (posts[0].get("t") or 0)] if posts else []
    res.ok(not [q for q in after if b.is_highlight_request(q)], "A: no highlight request after the 429",
           str(hsummary([q for q in after if b.is_highlight_request(q)])))

    # B: a second automatic open and exit a few seconds later, BookFusion healthy again: still inside the wait.
    base_b = b.clone_sd(base_a, "h17b-automatic-waits", open_book=True)
    b.wait_pull_rate_limit(base_b)
    code, log, reqs, _ = b.run_sim(base_b, routes(position), ["6000:BACK", "14000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_b, "B")
    res.ok(not reqs, "B: the automatic open and exit send nothing at all", "%d requests" % len(reqs))
    res.ok("skip:server_busy" in synclog(base_b), "B: sync.log has skip:server_busy",
           "; ".join(synclog(base_b).splitlines()[-4:]))
    res.ok(101 in bfhl.read_pending(base_b) and len(clips(base_b)) == 3, "B: still queued, nothing lost",
           str(bfhl.read_pending(base_b)))

    # C: a manual sync does not wait.
    base_c = b.clone_sd(base_b, "h17c-manual", open_book=True)
    code, log, reqs, _ = b.run_sim(base_c, routes(position), ["3000:POWER", "12000:QUIT"], shots=[(4500, "toast")])
    common(res, log, reqs, code)
    note_reqs(res, base_c, "C")
    posts = creates(hreqs(base_c))
    res.ok(len(posts) == 3 and all(q["status"] == 201 for q in posts), "C: the manual sync creates all three",
           str(hsummary(posts)))
    res.ok(len(bfhl.remote_items(base_c)) == 3 and 101 not in bfhl.read_pending(base_c),
           "C: BookFusion holds three highlights, nothing is queued",
           "%d remote, pending %s" % (len(bfhl.remote_items(base_c)), bfhl.read_pending(base_c)))
    no_text_leak(res, base_c, log, [c["text"] for c in clipsin])
    # BookFusion answered that manual sync: the wait is over, although its 600 s are not.
    res.ok(not os.path.exists(os.path.join(base_c, "sd", ".crosspoint", "bookfusion-hl", "busy.bin")),
           "C: the answered manual sync ends the wait (busy.bin is gone)")
    res.ok(any("hl:server_busy_over" in l for l in hl_lines(base_c)), "C: sync.log has hl:server_busy_over",
           "; ".join(hl_lines(base_c)[-3:]))

    # D: the next automatic open syncs again.
    base_d = b.clone_sd(base_c, "h17d-automatic-again", open_book=True)
    b.wait_pull_rate_limit(base_d)
    before = synclog(base_d).count("skip:server_busy")
    items, next_id = carried(base_c)
    code, log, reqs, _ = b.run_sim(base_d, routes(position, items, next_id=next_id), ["6000:BACK", "14000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_d, "D")
    res.ok(bool(reqs) and synclog(base_d).count("skip:server_busy") == before,
           "D: the automatic open goes out again (requests sent, no new skip:server_busy)",
           "%d requests" % len(reqs))
    return res


# ---- h18 -----------------------------------------------------------------------------------------------

def h18_pending_index(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h18", "The list of books with highlight work (pending.bin) is derived data: a damaged list is "
                        "rebuilt from the highlight maps, and a list longer than 64 books is read whole; either "
                        "way the queued clipping is sent")
    ch = bfhl.chapter_texts(b.fixture_epub())
    rng = span(ch[3], "Para 3.16: ", 4, 7)
    clip = bfhl.native_clipping(3, ch[3].fw_text[rng[0]:rng[1]], TS + 60, rng[0], rng[1], "Chapter 3", 380)
    settings = {"shortPwrBtn": 41, "longPwrBtn": 0}  # short power press: BookFusion sync now
    position = b.remote_position(ctx["early"], T_REMOTE)
    # closeSync = Manual: the clipping is queued at exit and not delivered.
    base_a = b.make_sd("h18a-queued", open_book=True, store=b.store_json(close_sync=1), settings=settings)
    bfhl.write_clippings(base_a, b.BOOK_PATH, TITLE, AUTHOR, [clip])
    code, log, reqs, _ = b.run_sim(base_a, routes(position), ["6000:BACK", "12000:QUIT"])
    common(res, log, reqs, code)
    res.ok(bfhl.read_pending(base_a) == [101] and not creates(hreqs(base_a)),
           "setup: the clipping is queued (pending.bin lists the book), nothing sent yet",
           "%s; %s" % (bfhl.read_pending(base_a), hsummary(creates(hreqs(base_a)))))

    def pending_file(base):
        return os.path.join(base, "sd", ".crosspoint", "bookfusion-hl", "pending.bin")

    # B: the list is damaged (bad checksum, no backup). It used to read as "nothing to send".
    base_b = b.clone_sd(base_a, "h18b-damaged-list", open_book=False)
    for suffix in (".bak", ".tmp"):
        if os.path.exists(pending_file(base_b) + suffix):
            os.remove(pending_file(base_b) + suffix)
    with open(pending_file(base_b), "wb") as f:
        f.write(b"\x01\x00garbage-not-a-list\x00\x00\x00\x00")
    code, log, reqs, _ = b.run_sim(base_b, routes(position), ["3000:POWER", "10000:QUIT"])
    common(res, log, reqs, code)
    note_reqs(res, base_b, "damaged list")
    res.ok(len(creates(hreqs(base_b))) == 1 and creates(hreqs(base_b))[0]["status"] == 201,
           "damaged list: rebuilt from the map, the clipping is sent (one POST)", str(hsummary(hreqs(base_b))))
    res.ok(any("hl:pending_rebuilt:unreadable" in l for l in hl_lines(base_b)),
           "damaged list: sync.log has hl:pending_rebuilt:unreadable", "; ".join(hl_lines(base_b)[-4:]))
    res.ok(bfhl.read_pending(base_b) == [], "damaged list: nothing is queued afterwards",
           str(bfhl.read_pending(base_b)))

    # C: 70 books listed, this one last. The old list was limited to 64 and a longer file read as empty.
    base_c = b.clone_sd(base_a, "h18c-long-list", open_book=False)
    ids = list(range(5001, 5070)) + [101]
    bfhl.write_syncfile(pending_file(base_c), struct.pack("<H%dQ" % len(ids), len(ids), *ids))
    code, log, reqs, _ = b.run_sim(base_c, routes(position), ["3000:POWER", "14000:QUIT"], timeout=90)
    common(res, log, reqs, code)
    note_reqs(res, base_c, "70 books")
    res.ok(len(creates(hreqs(base_c))) == 1 and creates(hreqs(base_c))[0]["status"] == 201,
           "70 books listed: the last one's clipping is sent (one POST)", str(hsummary(hreqs(base_c))))
    res.ok(bfhl.read_pending(base_c) == [],
           "70 books listed: the books without work are dropped, none is left queued",
           str(bfhl.read_pending(base_c)))
    no_text_leak(res, base_c, log, [clip["text"]])
    return res


# ---- h19 -----------------------------------------------------------------------------------------------

def h19_reading_first(ctx):
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h19", "Page turns go before the highlight reconcile: while pages are turned every 0.7 s the "
                        "reconcile of a fresh list waits, and it finishes (all highlights imported) once the "
                        "reader pauses")
    ch = bfhl.chapter_texts(b.fixture_epub())
    items = [remote_item(9950 + n, chap, ch[chap], span(ch[chap], "Para %d.%d: " % (chap, para), 3, 7))
             for n, (chap, para) in enumerate(((2, 12), (2, 30), (3, 10), (3, 20), (4, 8)))]
    position = b.remote_position(ctx["early"], T_REMOTE)
    base = b.make_sd("h19-reading-first", open_book=True)
    # Page turns from 2.0 s to 13.2 s, then a pause; exit at 19 s.
    turns = ["%d:DOWN" % t for t in range(2000, 13500, 700)]
    code, log, reqs, _ = b.run_sim(base, routes(position, items), turns + ["19000:BACK", "25000:QUIT"], timeout=90)
    common(res, log, reqs, code)

    def stamp(pattern):
        for line in synclog(base).splitlines():
            if pattern in line and line.split(" ", 1)[0].isdigit():
                return int(line.split(" ", 1)[0]), line
        return None, None

    t_list, line_list = stamp(" hl:list")
    t_pull, line_pull = stamp(" hl:pull")
    res.note("list: %s" % line_list)
    res.note("pull: %s" % line_pull)
    res.ok(len(clips(base)) == 5 and line_pull is not None and " i5 " in line_pull,
           "all five highlights are imported once the reader pauses", "%d clippings; %s" % (
               len(clips(base)), line_pull))
    res.ok(t_list is not None and t_pull is not None and t_pull - t_list >= 5,
           "the reconcile waited for the page turns to stop (it ended 5 s or more after its list arrived; "
           "without the wait it ends within a second or two)",
           "list at %s, pull at %s" % (t_list, t_pull))
    return res


# ---- h20 -----------------------------------------------------------------------------------------------

def h20_home_resend_paused_book(ctx):
    """Home looks for unsent work at most once a minute, also when the only queued work cannot be sent: a
    book whose automatic highlight deliveries are paused after 3 failures stays in pending.bin."""
    Result, common = ctx["Result"], ctx["common_checks"]
    res = Result("h20", "Home with queued highlight work that an automatic delivery leaves out (3 failed "
                        "deliveries): looked at once, not on every return to Home")
    ch = bfhl.chapter_texts(b.fixture_epub())
    rng = span(ch[3], "Para 3.15: ", 4, 7)
    clip = bfhl.native_clipping(3, ch[3].fw_text[rng[0]:rng[1]], TS + 70, rng[0], rng[1], "Chapter 3", 370)
    position = b.remote_position(ctx["early"], T_REMOTE)
    # A: closeSync=Manual, so the new clipping is queued at exit and nothing is sent.
    base_a = b.make_sd("h20a-queue", open_book=True, store=b.store_json(close_sync=1))
    bfhl.write_clippings(base_a, b.BOOK_PATH, TITLE, AUTHOR, [clip])
    code, log, reqs, _ = b.run_sim(base_a, routes(position), ["6000:BACK", "14000:QUIT"])
    common(res, log, reqs, code)
    res.ok(101 in bfhl.read_pending(base_a) and not writes(hreqs(base_a)),
           "A: the create waits in pending.bin, nothing sent", str(bfhl.read_pending(base_a)))

    # B: closeSync=Automatic again and the book marked as failed 3 times. Boot on Home, then File Transfer
    # (short power press) and Back twice: Home comes to the front three times in about 10 s.
    base_b = b.clone_sd(base_a, "h20b-home", open_book=False)
    crosspoint = os.path.join(base_b, "sd", ".crosspoint")
    store_path = os.path.join(crosspoint, "bookfusion.json")
    with open(store_path) as f:
        store = json.load(f)
    automatic, manual = b.store_json(), b.store_json(close_sync=1)
    for key in automatic:
        if manual.get(key) != automatic[key]:
            store[key] = automatic[key]
    b.write_json(store_path, store)
    b.write_json(os.path.join(crosspoint, "crossink-settings.json"), {"shortPwrBtn": 13, "longPwrBtn": 0})
    m = bfhl.read_map(base_b, 101)
    res.ok(m is not None and m["pushFailures"] == 0, "B: the map exists with no failures yet", bfhl.map_summary(m))
    if m is None:
        return res
    m["pushFailures"] = 3
    bfhl.write_map(base_b, 101, m)
    code, log, reqs, _ = b.run_sim(base_b, routes(position),
                                   ["5000:POWER", "7000:BACK", "9000:POWER", "11000:BACK", "15000:QUIT"],
                                   timeout=60, extra_env={"CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_REBOOT": "12000:QUIT"})
    common(res, log, reqs, code)
    note_reqs(res, base_b, "B")
    homes = b.grep(log, r"Entering activity: Home")
    res.ok(len(homes) == 3, "B: Home came to the front 3 times in one boot", "%d: %s" % (len(homes), "; ".join(homes)))
    looked = b.grep(log, r"Home in front: unsent work is delivered")
    res.ok(len(looked) == 1, "B: the queued work was looked at once (not again inside a minute)",
           "%d: %s" % (len(looked), "; ".join(looked)))
    res.ok(not reqs and not hreqs(base_b), "B: no request: the paused book is not sent automatically",
           "%s | %s" % ([r["method"] for r in reqs], hsummary(hreqs(base_b))))
    after = bfhl.read_map(base_b, 101)
    res.ok(101 in bfhl.read_pending(base_b) and after is not None and after["pushFailures"] == 3,
           "B: the book still waits in pending.bin for its next open or a manual sync",
           "%s %s" % (bfhl.read_pending(base_b), bfhl.map_summary(after)))
    return res


HL_SCENARIOS = [h01_import, h02_create, h03_adopt, h04_notes, h05_deletions, h06_lost_reply, h07_edition,
                h09_close_manual, h10_unplaced, h11_status_settings, h12_note_editor,
                h13_unreadable_map, h14_oversize, h15_list_too_large, h16_only_highlight_deleted,
                h17_server_busy, h18_pending_index, h19_reading_first,
                h20_home_resend_paused_book]
