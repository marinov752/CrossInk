#!/usr/bin/env python3
"""Stage-2 (highlights) helpers for the BookFusion simulator scenarios.

Readers and writers for the firmware's own files, byte for byte:
  - the clipping store, /.crosspoint/clippings/epub_<crc32(book path)>.bin, version 7
    (src/ClippingStore.cpp: writeToFile / readIndex);
  - the highlight map, /.crosspoint/bookfusion-hl/b<id>.map: SyncFiles framing (u32 length, the blob of
    lib/BookFusionHighlights/BfhlMap.cpp Map::encode, then a CRC32 of every byte before it);
  - removal evidence b<id>.rm (16-byte records, BfhlMap.cpp encodeEvidence) and pending.bin;
  - the local fingerprint (BfhlText.cpp localFingerprint) and the note hash (noteHash).
The text model of the fixture EPUBs gives both coordinate systems of a spine item: fw (CrossInk source
codepoints, style/script excluded) and u16 (BookFusion UTF-16 units over all character data under <body>).
"""
import html
import json
import os
import re
import struct
import zipfile
import zlib

HL_DIR = "/.crosspoint/bookfusion-hl"
RECOVERY = "/.crosspoint/bookfusion-recovery/removed-clippings.jsonl"

STATES = ["Paired", "Creating", "LocalOnly", "RemoteUnplaced", "RemoteSkippedFull", "RemoteDeleted", "Alias"]
REASONS = ["None", "BadOffsets", "NotFound", "Ambiguous", "NoChapter", "Oversize", "Unplaceable",
           "TableSelection", "Rejected", "NoText", "ForeignImport"]
FLAGS = ["Imported", "NoteReadOnly", "QuoteTruncated", "NoteConflict", "LocalDeleted", "Attempted", "Fresh",
         "QuoteUnique", "RemovalDeferred", "ColourSet", "Sending",
         "AwaitList", "NoteSent", "NoteRejected"]
MAP_EDITION_REFUSED = 1
MAP_EDITION_CHECKED = 2
UNKNOWN = 0xFFFFFFFF
COLOUR_NONE = 0x01000000


# ---- hashes -----------------------------------------------------------------------------------------

def fnv64(data, h=0xCBF29CE484222325):
    for byte in data:
        h ^= byte
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def local_fp(timestamp, spine, text):
    raw = text.encode("utf-8") if isinstance(text, str) else text
    n = len(raw)
    head = struct.pack("<IH", timestamp, spine) + bytes([n & 0xFF, (n >> 8) & 0xFF])
    h = fnv64(raw, fnv64(head))
    return h or 1


def note_hash(note):
    raw = note.encode("utf-8") if isinstance(note, str) else note
    if not raw:
        return 0
    h = 0x811C9DC5
    for byte in raw:
        h ^= byte
        h = (h * 0x01000193) & 0xFFFFFFFF
    if h == 0:
        h = 1
    if h == UNKNOWN:
        h = UNKNOWN - 1
    return h


def iso(epoch):
    import time
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(epoch))


# ---- clipping store ---------------------------------------------------------------------------------

def clip_rel(book_path):
    return "/.crosspoint/clippings/epub_%d.bin" % zlib.crc32(book_path.encode("utf-8"))


class _In:
    def __init__(self, data):
        self.data, self.pos = data, 0

    def get(self, fmt):
        size = struct.calcsize(fmt)
        if self.pos + size > len(self.data):
            raise ValueError("truncated at %d" % self.pos)
        value = struct.unpack_from(fmt, self.data, self.pos)
        self.pos += size
        return value[0] if len(value) == 1 else value

    def raw(self, n):
        if self.pos + n > len(self.data):
            raise ValueError("truncated at %d" % self.pos)
        out = self.data[self.pos:self.pos + n]
        self.pos += n
        return out

    def s32(self):
        return self.raw(self.get("<I")).decode("utf-8", "replace")

    def s16(self):
        return self.raw(self.get("<H")).decode("utf-8", "replace")


def read_clippings(base, book_path):
    """The book's clipping store as {"title", "author", "path", "tombstones", "records": [...]} (None when absent)."""
    path = os.path.join(base, "sd", clip_rel(book_path).lstrip("/"))
    if not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        r = _In(f.read())
    version = r.get("<B")
    if version != 7:
        raise ValueError("clipping store version %d" % version)
    count = r.get("<H")
    out = {"title": r.s32(), "author": r.s32(), "path": r.s32(), "tombstones": [], "records": []}
    for _ in range(r.get("<H")):
        out["tombstones"].append(r.s32())
    for _ in range(count):
        rec = {}
        for name in ("spine", "startPage", "endPage", "pageCount", "startWord", "endWord", "wordCount", "paragraph"):
            rec[name] = r.get("<H")
        rec["timestamp"] = r.get("<I")
        rec["layoutSignature"] = r.get("<I")
        rec["tableSelection"] = r.get("<H")
        rec["sourceStart"] = r.get("<I")
        rec["sourceEnd"] = r.get("<I")
        rec["key"] = r.s32()
        rec["flags"] = r.get("<B")
        rec["chapterTitle"] = r.raw(48).split(b"\0", 1)[0].decode("utf-8", "replace")
        rec["text"] = r.s16()
        rec["fp"] = local_fp(rec["timestamp"], rec["spine"], rec["text"])
        out["records"].append(rec)
    if r.pos != len(r.data):
        raise ValueError("trailing bytes in the clipping store")
    return out


def native_clipping(spine, text, timestamp, src_start=None, src_end=None, title="", permille=0):
    """A clipping as CrossInk saves one made on the device that no sync has bound yet (no key, flags 0)."""
    return {"spine": spine, "startPage": permille, "endPage": permille, "pageCount": 1001, "startWord": 0,
            "endWord": 0, "wordCount": 0, "paragraph": 0xFFFF, "timestamp": timestamp, "layoutSignature": 0,
            "tableSelection": 0xFFFF,
            "sourceStart": 0xFFFFFFFF if src_start is None else src_start,
            "sourceEnd": 0xFFFFFFFF if src_end is None else src_end,
            "key": "", "flags": 0, "chapterTitle": title, "text": text}


def write_clippings(base, book_path, title, author, records, tombstones=()):
    out = bytearray()
    out += struct.pack("<BH", 7, len(records))
    for s in (title, author, book_path):
        b = s.encode("utf-8")
        out += struct.pack("<I", len(b)) + b
    out += struct.pack("<H", len(tombstones))
    for t in tombstones:
        b = t.encode("utf-8")
        out += struct.pack("<I", len(b)) + b
    for rec in records:
        out += struct.pack("<8H", rec["spine"], rec["startPage"], rec["endPage"], rec["pageCount"], rec["startWord"],
                           rec["endWord"], rec["wordCount"], rec["paragraph"])
        out += struct.pack("<IIHII", rec["timestamp"], rec["layoutSignature"], rec["tableSelection"],
                           rec["sourceStart"], rec["sourceEnd"])
        key = rec["key"].encode("utf-8")
        out += struct.pack("<I", len(key)) + key + struct.pack("<B", rec["flags"])
        out += rec["chapterTitle"].encode("utf-8")[:47].ljust(48, b"\0")
        text = rec["text"].encode("utf-8")
        out += struct.pack("<H", len(text)) + text
    path = os.path.join(base, "sd", clip_rel(book_path).lstrip("/"))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(bytes(out))
    return path


# ---- SyncFiles + map --------------------------------------------------------------------------------

def read_syncfile(path):
    """Payload of a SyncFiles file (trailing CRC32 checked; the .bak is used when the main file is bad)."""
    for candidate in (path, path + ".bak"):
        if not os.path.exists(candidate):
            continue
        with open(candidate, "rb") as f:
            data = f.read()
        if len(data) >= 4 and zlib.crc32(data[:-4]) == struct.unpack("<I", data[-4:])[0]:
            return data[:-4], candidate
    return None, None


def write_syncfile(path, payload):
    data = payload + struct.pack("<I", zlib.crc32(payload))
    with open(path, "wb") as f:
        f.write(data)
    for suffix in (".bak", ".tmp"):
        if os.path.exists(path + suffix):
            os.remove(path + suffix)


def map_path(base, book_id):
    return os.path.join(base, "sd", HL_DIR.lstrip("/"), "b%d.map" % book_id)


def read_map(base, book_id):
    payload, source = read_syncfile(map_path(base, book_id))
    if payload is None:
        return None
    r = _In(payload)
    length = r.get("<I")
    if length != len(payload) - 4:
        raise ValueError("map length %d vs %d" % (length, len(payload) - 4))
    if r.raw(4) != b"BFH1":
        raise ValueError("map magic")
    m = {"source": os.path.basename(source)}
    m["version"], m["placer"], m["pushFailures"], count = r.get("<BBHI")
    m["accountId"], m["bookId"] = r.get("<QQ")
    m["editionFp"], m["listGen"], m["generation"] = r.get("<III")
    m["flags"], m["suspiciousStreak"], m["suspiciousMissing"] = r.get("<BBH")
    m["entries"] = []
    for _ in range(count):
        e = {}
        e["localFp"], e["remoteId"], e["bfStart"], e["bfEnd"] = r.get("<QIII")
        e["baseNote"], e["baseColour"], e["localColour"], e["remoteUpdatedAt"], e["addedAt"] = r.get("<5I")
        e["chapter"], e["flags"] = r.get("<HH")
        state, reason, e["missCount"], e["placerVersion"], mask = r.get("<5B")
        e["state"] = STATES[state] if state < len(STATES) else state
        e["reason"] = REASONS[reason] if reason < len(REASONS) else reason
        e["flagNames"] = [n for i, n in enumerate(FLAGS) if e["flags"] & (1 << i)]
        e["note"] = r.s16() if mask & 1 else ""
        if mask & 2:
            e["quote"], e["prefix"], e["suffix"], e["title"] = r.s16(), r.s16(), r.s16(), r.s16()
        e["mask"] = mask
        m["entries"].append(e)
    if r.pos != len(payload):
        raise ValueError("trailing map bytes")
    return m


def write_map(base, book_id, m):
    blob = bytearray(b"BFH1")
    blob += struct.pack("<BBHI", m["version"], m["placer"], m["pushFailures"], len(m["entries"]))
    blob += struct.pack("<QQ", m["accountId"], m["bookId"])
    blob += struct.pack("<III", m["editionFp"], m["listGen"], m["generation"])
    blob += struct.pack("<BBH", m["flags"], m["suspiciousStreak"], m["suspiciousMissing"])
    for e in m["entries"]:
        blob += struct.pack("<QIII", e["localFp"], e["remoteId"], e["bfStart"], e["bfEnd"])
        blob += struct.pack("<5I", e["baseNote"], e["baseColour"], e["localColour"], e["remoteUpdatedAt"], e["addedAt"])
        blob += struct.pack("<HH", e["chapter"], e["flags"])
        mask = (1 if e.get("note") else 0) | (2 if e.get("quote") else 0)
        blob += struct.pack("<5B", STATES.index(e["state"]), REASONS.index(e["reason"]), e["missCount"],
                            e["placerVersion"], mask)
        for key in (["note"] if mask & 1 else []) + (["quote", "prefix", "suffix", "title"] if mask & 2 else []):
            b = e.get(key, "").encode("utf-8")
            blob += struct.pack("<H", len(b)) + b
    payload = struct.pack("<I", len(blob)) + bytes(blob)
    write_syncfile(map_path(base, book_id), payload)


def map_summary(m):
    if m is None:
        return "no map"
    head = "flags=%d listGen=%d gen=%d streak=%d failures=%d" % (m["flags"], m["listGen"], m["generation"],
                                                                 m["suspiciousStreak"], m["pushFailures"])
    rows = ["id=%d state=%s reason=%s ch=%d u16=%d..%d miss=%d flags=%s note=%dB base=%08x fp=%016x" % (
        e["remoteId"], e["state"], e["reason"], e["chapter"], e["bfStart"], e["bfEnd"], e["missCount"],
        "|".join(e["flagNames"]) or "-", len(e["note"].encode("utf-8")), e["baseNote"], e["localFp"])
        for e in m["entries"]]
    return head + "; " + " / ".join(rows)


def read_evidence(base, book_id):
    path = os.path.join(base, "sd", HL_DIR.lstrip("/"), "b%d.rm" % book_id)
    if not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        data = f.read()
    out = []
    for i in range(0, len(data) - 15, 16):
        fp, epoch, check = struct.unpack_from("<QII", data, i)
        out.append({"fp": fp, "epoch": epoch, "zero": fp == 0 and epoch == 0 and check == 0})
    return out


def read_pending(base):
    payload, _ = read_syncfile(os.path.join(base, "sd", HL_DIR.lstrip("/"), "pending.bin"))
    if payload is None:
        return []
    n = struct.unpack_from("<H", payload)[0]
    return list(struct.unpack_from("<%dQ" % n, payload, 2))


def read_recovery(base):
    path = os.path.join(base, "sd", RECOVERY.lstrip("/"))
    if not os.path.exists(path):
        return []
    with open(path, encoding="utf-8") as f:
        return [json.loads(line) for line in f if line.strip()]


# ---- mock highlight store -----------------------------------------------------------------------------

def mock_dump(base, name="highlights.json"):
    path = os.path.join(base, name)
    if not os.path.exists(path):
        return None
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def remote_items(base, book_id=101):
    dump = mock_dump(base) or {}
    return list((dump.get("highlights") or {}).get(str(book_id), []))


# ---- fixture text model -------------------------------------------------------------------------------

def spine_xhtml_names(epub):
    """OPF spine order -> zip member names."""
    z = zipfile.ZipFile(epub)
    container = z.read("META-INF/container.xml").decode()
    opf_name = re.search(r'full-path="([^"]+)"', container).group(1)
    opf = z.read(opf_name).decode()
    folder = opf_name.rsplit("/", 1)[0] + "/" if "/" in opf_name else ""
    items = dict(re.findall(r'<item id="([^"]+)" href="([^"]+)"', opf))
    return [folder + items[idref] for idref in re.findall(r'<itemref idref="([^"]+)"', opf)]


class ChapterText:
    """fw and u16 views of one spine item (no comments, no CDATA in the fixtures)."""

    def __init__(self, xhtml):
        body = xhtml[xhtml.index("<body") :]
        body = body[body.index(">") + 1 : body.rindex("</body>")]
        # Tokens: (text, hidden) in document order.
        self.tokens = []
        pos = 0
        hidden_stack = []
        for m in re.finditer(r"<(/?)([a-zA-Z0-9]+)[^>]*?(/?)>", body):
            if m.start() > pos:
                self.tokens.append((html.unescape(body[pos:m.start()]), bool(hidden_stack)))
            closing, name, selfclose = m.group(1), m.group(2).lower(), m.group(3)
            if name in ("style", "script") and not selfclose:
                if closing:
                    hidden_stack.pop()
                else:
                    hidden_stack.append(name)
            pos = m.end()
        if pos < len(body):
            self.tokens.append((html.unescape(body[pos:]), bool(hidden_stack)))
        self.u16_text = "".join(t for t, _ in self.tokens)
        self.fw_text = "".join(t for t, hidden in self.tokens if not hidden)
        # fw codepoint index -> u16 unit offset (before the codepoint), and back.
        self.fw_to_u16 = []
        u = 0
        for t, hidden in self.tokens:
            for ch in t:
                if not hidden:
                    self.fw_to_u16.append(u)
                u += 2 if ord(ch) >= 0x10000 else 1
        self.fw_to_u16.append(u)
        self.u16_total = u

    def u16_range(self, fw_start, fw_end):
        """BookFusion offsets of fw [start, end): start before the first codepoint, end after the last."""
        last = self.fw_text[fw_end - 1]
        return self.fw_to_u16[fw_start], self.fw_to_u16[fw_end - 1] + (2 if ord(last) >= 0x10000 else 1)

    def find_fw(self, needle, after=0):
        i = self.fw_text.index(needle, after)
        return i, i + len(needle)

    def prefix(self, fw_start, units=32):
        """Visible text before fw_start, at most `units` UTF-16 units, cut on codepoints."""
        out, n = "", 0
        for ch in reversed(self.fw_text[:fw_start]):
            w = 2 if ord(ch) >= 0x10000 else 1
            if n + w > units:
                break
            out, n = ch + out, n + w
        return out

    def suffix(self, fw_end, units=32):
        out, n = "", 0
        for ch in self.fw_text[fw_end:]:
            w = 2 if ord(ch) >= 0x10000 else 1
            if n + w > units:
                break
            out, n = out + ch, n + w
        return out


def chapter_texts(epub):
    z = zipfile.ZipFile(epub)
    return [ChapterText(z.read(name).decode("utf-8")) for name in spine_xhtml_names(epub)]


def norm(text):
    """BfhlText norm() for the fixture alphabet: NFC, drop JavaScript whitespace and U+00AD, straight quotes."""
    import unicodedata
    text = unicodedata.normalize("NFC", text)
    drop = set("\t\n\x0b\x0c\r       　﻿­") | {
        chr(c) for c in range(0x2000, 0x200B)}
    text = "".join(ch for ch in text if ch not in drop)
    return text.translate({0x2018: "'", 0x2019: "'", 0x201C: '"', 0x201D: '"'})
