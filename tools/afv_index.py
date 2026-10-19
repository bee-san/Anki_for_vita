#!/usr/bin/env python3
"""The duplicate index's reference implementation (docs/duplicate-index.md, src/index/afv_index.h).

The same request, normalisation, keys and file as src/index/afv_index.c (the app's builder) and
src/index/afv_index_lookup.c (a client's lookup), in Python, byte for byte: tests/index/test_afv_index.py
checks the C builder's file against this one's, and the C normalisation and request parser
against these.

    afv_index.py build COLLECTION REQUEST OUT [--built-ms MS] [--max-keys N]
        the index of a collection.anki2 (schema 11, or 15-18 with the notetypes and fields tables)
        for a client's request.json
    afv_index.py notes COLLECTION REQUEST OUT
        its notes and the request as a stream for the C builder's host tool (afv-index build)
    afv_index.py find INDEX FORM [READING] [--request REQUEST]
        pair / form / none / missing / bad / nokey, as a client's lookup answers
    afv_index.py dump INDEX                       the header, as JSON
    afv_index.py check INDEX [--request REQUEST]  the whole-file check (exit 1 when it fails)
    afv_index.py request REQUEST                  the request as read, and its hash
    afv_index.py norm TEXT [--reading]            a field's HTML, normalised

Nothing here talks to a network or writes a collection: collections are opened read-only.
"""
import argparse
import hashlib
import json
import sqlite3
import struct
import sys
from pathlib import Path

MAGIC = b"AFVINDEX"
VERSION = 1
HEADER = 128
MAX_KEYS = 1 << 20
MAX_BITS = 16
LOAD = 16
MAX_BUCKET = 64
FIELD_MAX = 4096
NAME_MAX = 128
NOTETYPES_MAX = 16
REQUEST_MAX = 65536
JSON_DEPTH = 64
NAME_FIELD = 24
F_EXACT = 1
PAIR, FORM, NONE, MISSING, BAD, NOKEY = 2, 1, 0, -1, -2, -3
ASCII_LOWER = bytes.maketrans(b"ABCDEFGHIJKLMNOPQRSTUVWXYZ", b"abcdefghijklmnopqrstuvwxyz")


def lower(b):
    """ASCII A-Z folded (bytes)."""
    return b.translate(ASCII_LOWER)


# ---------------- the request ----------------

class Request:
    def __init__(self, key, reading=b"", notetypes=()):
        self.key = key.encode("utf-8") if isinstance(key, str) else key
        self.reading = (reading or b"").encode("utf-8") if isinstance(reading, str) else (reading or b"")
        self.notetypes = [n.encode("utf-8") if isinstance(n, str) else n for n in notetypes]

    def hash(self):
        """The header's request hash: afv_index_request_hash."""
        names = sorted(set(lower(n) for n in self.notetypes))
        data = b"\x03" + lower(self.key) + b"\x1f" + lower(self.reading) + b"".join(b"\x1e" + n for n in names)
        return int.from_bytes(hashlib.sha256(data).digest()[:8], "big")

    def json(self):
        return json.dumps({"v": 1, "notetypes": [n.decode("utf-8") for n in self.notetypes],
                           "key": self.key.decode("utf-8"), "reading": self.reading.decode("utf-8")},
                          ensure_ascii=False).encode("utf-8")


def _reject_constant(name):
    raise ValueError(f"not JSON: {name}")


def _depth(x):
    if isinstance(x, dict):
        return 1 + max((_depth(v) for v in x.values()), default=0)
    if isinstance(x, list):
        return 1 + max((_depth(v) for v in x), default=0)
    return 0


def _unicode(s):
    """The interface: no string holds a NUL (U+0000) or a lone surrogate (an escape that is not Unicode)."""
    return "\0" not in s and not any("\ud800" <= c <= "\udfff" for c in s)


def _strings_ok(x):
    """Every string of the list x and of the lists in it (the objects in it are _pairs's)."""
    return all(_unicode(v) if isinstance(v, str) else _strings_ok(v) if isinstance(v, list) else True for v in x)


def _pairs(pairs):
    """An object as json.loads makes it, refused (the interface's rules, in any object) for a key
    there twice or a string that is not Unicode."""
    obj = {}
    for k, v in pairs:
        if k in obj or not _unicode(k) or not _strings_ok([v]):
            raise ValueError("a key twice, or a string that is not Unicode")
        obj[k] = v
    return obj


def _name(v, empty_ok):
    if not isinstance(v, str):
        return None
    try:
        b = v.encode("utf-8")
    except UnicodeEncodeError:  # a lone surrogate, escaped
        return None
    if (not b and not empty_ok) or len(b) > NAME_MAX or any(c < 0x20 or c == 0x7F for c in b):
        return None
    return b


def _int(text):
    """A JSON integer, of any length (RFC 8259 puts no limit on it; Python's int() refuses more than
    4,300 digits): its value when it is short, else the text itself, which nothing compares with a
    number (the only number a request holds, "v", must be exactly 1)."""
    return int(text) if len(text) <= 4300 else text


def parse_request(data):
    """afv_index_request_parse: a Request, or None for a file that is not one."""
    if len(data) > REQUEST_MAX:
        return None
    try:
        obj = json.loads(data.decode("utf-8"), parse_constant=_reject_constant, object_pairs_hook=_pairs,
                         parse_int=_int)
    except (UnicodeDecodeError, ValueError, RecursionError):
        return None
    if not isinstance(obj, dict) or _depth(obj) > JSON_DEPTH:
        return None
    v = obj.get("v")
    if type(v) is not int or v != 1:
        return None
    key = _name(obj.get("key"), False)
    if key is None:
        return None
    reading = obj.get("reading")
    if reading is not None:
        reading = _name(reading, True)
        if reading is None:
            return None
    types = obj.get("notetypes", [])
    if not isinstance(types, list) or len(types) > NOTETYPES_MAX:
        return None
    names = [_name(t, False) for t in types]
    if any(n is None for n in names):
        return None
    return Request(key, reading or b"", names)


def client_ok(name):
    return 1 <= len(name) <= 32 and all(c in "abcdefghijklmnopqrstuvwxyz0123456789_-" for c in name)


# ---------------- normalisation (byte level, as afv_index.c) ----------------

NAMED = ((b"&nbsp;", 0xA0), (b"&amp;", 0x26), (b"&lt;", 0x3C), (b"&gt;", 0x3E), (b"&quot;", 0x22),
         (b"&apos;", 0x27))


def _space_cp(cp):
    return cp == 0x20 or 9 <= cp <= 13 or cp == 0xA0 or cp == 0x3000


def _entity(s, r):
    """(length, code point) of the entity at s[r] == '&', or (0, 0)."""
    for name, cp in NAMED:
        if s.startswith(name, r):
            return len(name), cp
    if len(s) - r < 4 or s[r + 1] != 0x23:  # '#'
        return 0, 0
    i = r + 2
    hexa = s[i] in (0x78, 0x58)  # x X
    if hexa:
        i += 1
    digits = v = 0
    while i < len(s) and digits < (6 if hexa else 7):
        c = s[i]
        if 0x30 <= c <= 0x39:
            d = c - 0x30
        elif hexa and 0x61 <= (c | 0x20) <= 0x66:
            d = (c | 0x20) - 0x61 + 10
        else:
            break
        v = v * (16 if hexa else 10) + d
        i += 1
        digits += 1
    if not digits or i >= len(s) or s[i] != 0x3B or not v or v > 0x10FFFF or 0xD800 <= v <= 0xDFFF:
        return 0, 0
    return i + 1 - r, v


def _pass_html(s):
    """Comments, <style>/<script> elements and tags removed as Anki's strip_html (rslib text.rs HTML:
    (?si)(<!--.*?-->)|(<style.*?>.*?</style>)|(<script.*?>.*?</script>)|(<.*?>)), entities decoded."""
    out, r, n = bytearray(), 0, len(s)
    low = lower(s)
    while r < n:
        ch = s[r]
        if ch == 0x3C:  # '<'
            if s.startswith(b"<!--", r):
                e = s.find(b"-->", r + 4)
                if e >= 0:
                    r = e + 3
                    continue
            skipped = False
            for name in (b"style", b"script"):
                if low.startswith(name, r + 1):
                    gt = s.find(b">", r + 1 + len(name))
                    close = low.find(b"</" + name + b">", gt + 1) if gt >= 0 else -1
                    if close >= 0:
                        r, skipped = close + len(name) + 3, True
                        break
            if skipped:
                continue
            e = s.find(b">", r + 1)
            if e >= 0:
                r = e + 1
                continue
            out.append(ch)
            r += 1
            continue
        if ch == 0x26:  # '&'
            ln, cp = _entity(s, r)
            if ln:
                r += ln
                out += b" " if _space_cp(cp) else chr(cp).encode("utf-8")
                continue
        if ch == 0xC2 and r + 1 < n and s[r + 1] == 0xA0:
            out.append(0x20)
            r += 2
            continue
        if ch == 0xE3 and r + 2 < n and s[r + 1] == 0x80 and s[r + 2] == 0x80:
            out.append(0x20)
            r += 3
            continue
        out.append(0x20 if ch == 0x20 or 9 <= ch <= 13 else ch)
        r += 1
    return bytes(out)


def _pass_ruby(s, kana):
    out, r, n, base, after_space = bytearray(), 0, len(s), 0, 0
    while r < n:
        if s[r] == 0x5B:  # '['
            close = s.find(b"]", r + 1)
            if close >= 0 and s.startswith(b"[sound:", r):
                r = close + 1
                continue
            if close > r + 1 and len(out) > base:
                start = base - after_space
                if kana:
                    out[start:] = s[r + 1:close]
                else:
                    out[start:] = out[base:]
                base, after_space, r = len(out), 0, close + 1
                continue
        out.append(s[r])
        r += 1
        if out[-1] == 0x20:
            base, after_space = len(out), 1
    return bytes(out)


def _fold(s, kana, plain=False):
    """Pass 3 (and, with plain, a client's feed(): None at an ASCII '[')."""
    out, r, n, space = bytearray(), 0, len(s), False
    while r < n:
        cp, ln = s[r], 1
        if plain and cp == 0x5B:
            return None
        if cp == 0xC2 and r + 1 < n and s[r + 1] == 0xA0:
            cp, ln = 0x3000, 2
        elif (cp & 0xF0) == 0xE0 and r + 2 < n and (s[r + 1] & 0xC0) == 0x80 and (s[r + 2] & 0xC0) == 0x80:
            cp, ln = (cp & 0x0F) << 12 | (s[r + 1] & 0x3F) << 6 | (s[r + 2] & 0x3F), 3
        r += ln
        if cp == 0x20 or 9 <= cp <= 13 or cp == 0x3000:
            space = len(out) > 0
            continue
        if space:
            out.append(0x20)
            space = False
        if 0xFF01 <= cp <= 0xFF5E:
            cp, ln = cp - 0xFEE0, 1
        elif kana and (0x30A1 <= cp <= 0x30F6 or cp in (0x30FD, 0x30FE)):
            cp -= 0x60
        if ln == 3:
            out += bytes((0xE0 | cp >> 12, 0x80 | (cp >> 6 & 0x3F), 0x80 | (cp & 0x3F)))
        else:
            out.append(cp)
    return bytes(out)


def normalize(field, reading=False):
    """A field's HTML (bytes or str) normalised: afv_index_normalize."""
    s = field.encode("utf-8") if isinstance(field, str) else bytes(field)
    return _fold(_pass_ruby(_pass_html(s), reading), reading)


def plain(text, reading=False):
    """A client's normalisation of a plain word (feed()): None when it has an ASCII '['."""
    s = text.encode("utf-8") if isinstance(text, str) else bytes(text)
    s = s.split(b"\0", 1)[0]
    return _fold(s, reading, plain=True)


def html_escape(text):
    """A plain word as a field holds it (Anki's editor, Yomitan): & < > \" escaped."""
    s = text.encode("utf-8") if isinstance(text, str) else bytes(text)
    return s.replace(b"&", b"&amp;").replace(b"<", b"&lt;").replace(b">", b"&gt;").replace(b'"', b"&quot;")


# ---------------- keys ----------------

def _sha(kind, a, b=None):
    h = hashlib.sha256(bytes((kind,)) + a + (b"\x1f" + b if b is not None else b""))
    return int.from_bytes(h.digest()[:8], "big")


def key_of(form, reading):
    """The key of normalised form and reading (bytes; reading empty: the form key)."""
    k = _sha(1, form)
    if reading:
        k = (k & 0xFFFFFFFF00000000) | (_sha(2, form, reading) >> 32)
    return k


def word_keys(form, reading=None):
    """afv_index_keys: (form key, pair key or None), or None (NOKEY)."""
    f = plain(form) if form is not None else None
    if not f:
        return None
    r = plain(reading, True) if reading else None
    return _sha(1, f), (key_of(f, r) if r else None)


def _field(flds, k):
    parts = flds.split(b"\x1f")
    return parts[k] if k < len(parts) else None


def find_field(names, want):
    if not want:
        return -1
    want = lower(want)
    for i, name in enumerate(names):
        if lower(name.encode("utf-8") if isinstance(name, str) else name) == want:
            return i
    return -1


def indexed(request, notetype):
    nt = lower(notetype.encode("utf-8") if isinstance(notetype, str) else notetype)
    return not request.notetypes or any(lower(n) == nt for n in request.notetypes)


def type_indexed(request, notetype, names):
    """A note type of the index (afv_index_notetype's 1): the request names it, or names no note type,
    and it has the key field."""
    return indexed(request, notetype) and find_field(names, request.key) >= 0


def note_key(request, notetype, names, flds):
    """(key or None, too_long) of one note: its note type's name and field names, notes.flds (bytes)."""
    flds = flds.encode("utf-8") if isinstance(flds, str) else flds
    kf = find_field(names, request.key) if indexed(request, notetype) else -1
    kr = find_field(names, request.reading) if kf >= 0 else -1
    f = _field(flds, kf) if kf >= 0 else None
    if f is None:
        return None, False
    if len(f) > FIELD_MAX:
        return None, True
    f = normalize(f)
    if not f:
        return None, False
    r = _field(flds, kr) if kr >= 0 else None
    if r is not None and len(r) > FIELD_MAX:
        return None, True
    return key_of(f, normalize(r, True) if r is not None else b""), False


# ---------------- the file ----------------

def bits_for(keyed):
    b = 0
    while b < MAX_BITS and keyed > (LOAD << b):
        b += 1
    return b


def bucket_of(key, bits):
    return ((key >> 32) >> 1) >> (31 - bits)


def _name_field(name):
    b = name or b""
    n = len(b)
    if n > NAME_FIELD - 1:
        n = NAME_FIELD - 1
        while n and (b[n] & 0xC0) == 0x80:
            n -= 1
    return b[:n].ljust(NAME_FIELD, b"\0")


def build(notes, request, source_mod_ms=0, built_ms=0, max_keys=0):
    """The index of notes ((notetype name, field names, flds) triples) as bytes, and its stats."""
    keys, n_notes, keyed, too_long = [], 0, 0, 0
    for notetype, names, flds in notes:
        if not type_indexed(request, notetype, names):
            continue  # not counted: the engine gives only the index's note types' notes
        n_notes += 1
        k, long_ = note_key(request, notetype, names, flds)
        too_long += long_
        if k is not None:
            keyed += 1
            keys.append(k)
    bits = bits_for(keyed)
    cap = max_keys if 0 < max_keys < MAX_KEYS else MAX_KEYS
    kept, over_cap, over_bucket, counts = [], 0, 0, {}
    for k in sorted(set(keys)):
        b = bucket_of(k, bits)
        if counts.get(b, 0) >= MAX_BUCKET:
            over_bucket += 1
        elif len(kept) >= cap:
            over_cap += 1
        else:
            kept.append(k)
            counts[b] = counts.get(b, 0) + 1
    buckets = 1 << bits
    per = [0] * buckets
    for k in kept:
        per[bucket_of(k, bits)] += 1
    dirs, at = [], 0
    for b in range(buckets):
        dirs.append(at)
        at += per[b]
    dirs.append(at)
    hdr = bytearray(HEADER)
    hdr[0:8] = MAGIC
    struct.pack_into("<IIIIII", hdr, 8, VERSION, HEADER, len(kept), bits, max(per) if kept else 0, F_EXACT)
    struct.pack_into("<QQIIIIQ", hdr, 32, source_mod_ms, built_ms, n_notes, keyed, over_cap, over_bucket,
                     request.hash())
    hdr[72:96] = _name_field(request.key)
    hdr[96:120] = _name_field(request.reading)
    struct.pack_into("<I", hdr, 120, 0)
    struct.pack_into("<I", hdr, 124, _sha(0, bytes(hdr[:124])) >> 32)
    data = bytes(hdr) + struct.pack(f"<{len(dirs)}I", *dirs) + struct.pack(f"<{len(kept)}Q", *kept)
    stats = {"notes": n_notes, "keyed": keyed, "too_long": too_long, "keys": len(kept), "bits": bits,
             "largest": max(per) if kept else 0, "over_cap": over_cap, "over_bucket": over_bucket, "bytes": len(data)}
    return data, stats


def header(data):
    """The header's fields (no check)."""
    (version, size, keys, bits, largest, flags) = struct.unpack_from("<IIIIII", data, 8)
    (source, built, notes, keyed, over_cap, over_bucket, request) = struct.unpack_from("<QQIIIIQ", data, 32)
    lost, check = struct.unpack_from("<II", data, 120)
    name = lambda b: b.split(b"\0", 1)[0].decode("utf-8", "replace")
    return {"magic": data[:8].decode("latin-1"), "version": version, "header": size, "keys": keys, "bits": bits,
            "largest": largest, "flags": flags, "source_mod_ms": source, "built_ms": built, "notes": notes,
            "keyed": keyed, "over_cap": over_cap, "over_bucket": over_bucket, "request_hash": f"{request:016x}",
            "key_name": name(data[72:96]), "reading_name": name(data[96:120]), "lost": lost, "check": check}


def _header_ok(data, request_hash=0):
    if len(data) < HEADER or data[:8] != MAGIC:
        return None
    h = header(data)
    if (h["version"] != VERSION or h["header"] != HEADER or h["bits"] > MAX_BITS or h["keys"] > MAX_KEYS
            or h["largest"] > MAX_BUCKET or h["check"] != _sha(0, data[:124]) >> 32
            or (request_hash and int(h["request_hash"], 16) != request_hash)):
        return None
    if len(data) != HEADER + 4 * ((1 << h["bits"]) + 1) + 8 * h["keys"]:
        return None
    return h


def lookup(data, keys, request_hash=0):
    """afv_index_lookup on the file's bytes (None: no file)."""
    if data is None:
        return MISSING
    h = _header_ok(data, request_hash)
    if not h:
        return BAD
    bits, n = h["bits"], h["keys"]
    form, pair = keys
    b = bucket_of(form, bits)
    d0, d1 = struct.unpack_from("<II", data, HEADER + 4 * b)
    if d0 > d1 or d1 > n or d1 - d0 > h["largest"]:
        return BAD
    at = HEADER + 4 * ((1 << bits) + 1) + 8 * d0
    found, prev = 0, None
    for (key,) in struct.iter_unpack("<Q", data[at:at + 8 * (d1 - d0)]):
        if bucket_of(key, bits) != b or (prev is not None and key <= prev):
            return BAD
        prev = key
        if pair is not None and key == pair:
            found |= 2
        elif key == form:
            found |= 1
    return PAIR if found & 2 else found


def find(data, form, reading=None, request_hash=0):
    k = word_keys(form, reading)
    return NOKEY if k is None else lookup(data, k, request_hash)


def check(data, request_hash=0):
    """afv_index_check: the header, or None."""
    h = _header_ok(data, request_hash)
    if not h:
        return None
    bits, n, largest = h["bits"], h["keys"], h["largest"]
    buckets = 1 << bits
    dirs = struct.unpack_from(f"<{buckets + 1}I", data, HEADER)
    keys = struct.unpack_from(f"<{n}Q", data, HEADER + 4 * (buckets + 1))
    if dirs[0] != 0 or dirs[-1] != n:
        return None
    for b in range(buckets):
        if dirs[b + 1] < dirs[b] or dirs[b + 1] - dirs[b] > largest:
            return None
        for i in range(dirs[b], dirs[b + 1]):
            if bucket_of(keys[i], bits) != b or (i and keys[i] <= keys[i - 1]):
                return None
    return h


# ---------------- collections ----------------

def _unicase(a, b):
    a, b = a.casefold(), b.casefold()
    return (a > b) - (a < b)


def open_collection(path):
    """(col.mod, {notetype id: (name, [field names])}, connection) of a collection.anki2, read-only."""
    con = sqlite3.connect(f"file:{Path(path).resolve()}?mode=ro", uri=True)
    con.create_collation("unicase", _unicase)
    mod, ver, models = con.execute("SELECT mod, ver, models FROM col").fetchone()
    types = {}
    if ver >= 15:
        for ntid, name in con.execute("SELECT id, name FROM notetypes"):
            types[ntid] = (name, [])
        for ntid, _ordinal, name in con.execute("SELECT ntid, ord, name FROM fields ORDER BY ntid, ord"):
            types.setdefault(ntid, ("", []))[1].append(name)
    else:
        for ntid, m in json.loads(models or "{}").items():
            types[int(ntid)] = (m.get("name", ""), [f["name"] for f in sorted(m["flds"], key=lambda f: f["ord"])])
    return mod, types, con


def collection_notes(path):
    """(col.mod, the notes as (notetype id, notetype name, field names, flds bytes), in note ID order)."""
    mod, types, con = open_collection(path)
    con.text_factory = bytes
    notes = [(mid, *types.get(mid, ("", [])), flds) for mid, flds in con.execute("SELECT mid, flds FROM notes ORDER BY id")]
    con.close()
    return mod, notes


def write_notes_stream(path, notes, mod, request_json):
    """The notes for the C builder's host tool (host/afv_index_tool.c): "AFVNOTES1", u64 col.mod, the
    request file (u32 length + bytes), then records: 'T' i64 notetype id, the name (u32 + bytes), u32
    fields, each field name (u32 + bytes); 'N' i64 notetype id, u32 length, flds; 'E' the end."""
    seen = set()
    with open(path, "wb") as out:
        out.write(b"AFVNOTES1" + struct.pack("<QI", mod, len(request_json)) + request_json)
        for mid, name, names, flds in notes:
            if mid not in seen:
                seen.add(mid)
                b = name.encode("utf-8")
                out.write(b"T" + struct.pack("<qI", mid, len(b)) + b + struct.pack("<I", len(names)))
                for f in names:
                    b = f.encode("utf-8")
                    out.write(struct.pack("<I", len(b)) + b)
            flds = flds.encode("utf-8") if isinstance(flds, str) else flds
            out.write(b"N" + struct.pack("<qI", mid, len(flds)) + flds)
        out.write(b"E")


def _request_arg(path):
    if not path:
        return 0
    r = parse_request(Path(path).read_bytes())
    if r is None:
        sys.exit(f"{path}: not a request")
    return r.hash()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("build", "notes"):
        s = sub.add_parser(name)
        s.add_argument("collection")
        s.add_argument("request")
        s.add_argument("out")
        if name == "build":
            s.add_argument("--built-ms", type=int, default=0)
            s.add_argument("--max-keys", type=int, default=0)
    s = sub.add_parser("find")
    s.add_argument("index")
    s.add_argument("form")
    s.add_argument("reading", nargs="?")
    s.add_argument("--request")
    s = sub.add_parser("check")
    s.add_argument("index")
    s.add_argument("--request")
    sub.add_parser("dump").add_argument("index")
    sub.add_parser("request").add_argument("request")
    s = sub.add_parser("norm")
    s.add_argument("text")
    s.add_argument("--reading", action="store_true")
    args = ap.parse_args(argv)
    if args.cmd in ("build", "notes"):
        raw = Path(args.request).read_bytes()
        request = parse_request(raw)
        if request is None:
            sys.exit(f"{args.request}: not a request")
        mod, notes = collection_notes(args.collection)
        if args.cmd == "build":
            data, stats = build([n[1:] for n in notes], request, mod, args.built_ms, args.max_keys)
            Path(args.out).write_bytes(data)
            print(json.dumps(stats))
        else:
            write_notes_stream(args.out, notes, mod, raw)
            print(json.dumps({"notes": len(notes), "source_mod_ms": mod}))
    elif args.cmd == "find":
        p = Path(args.index)
        rc = find(p.read_bytes() if p.exists() else None, args.form, args.reading, _request_arg(args.request))
        print({PAIR: "pair", FORM: "form", NONE: "none", MISSING: "missing", BAD: "bad", NOKEY: "nokey"}[rc])
    elif args.cmd == "dump":
        print(json.dumps(header(Path(args.index).read_bytes()), ensure_ascii=False, indent=1))
    elif args.cmd == "check":
        h = check(Path(args.index).read_bytes(), _request_arg(args.request))
        print(json.dumps(h, ensure_ascii=False) if h else "bad")
        return 0 if h else 1
    elif args.cmd == "request":
        r = parse_request(Path(args.request).read_bytes())
        if r is None:
            print("invalid")
            return 1
        print(json.dumps({"key": r.key.decode(), "reading": r.reading.decode(),
                          "notetypes": [n.decode() for n in r.notetypes], "hash": f"{r.hash():016x}"},
                         ensure_ascii=False))
    elif args.cmd == "norm":
        print(normalize(args.text, args.reading).decode("utf-8", "replace"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
