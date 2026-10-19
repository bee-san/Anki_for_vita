#!/usr/bin/env python3
"""The duplicate index: the C builder's file is the Python reference's, byte for byte.

    python3 tests/index/test_afv_index.py BUILD/afv-index

tools/afv_index.py is the reference (its request, normalisation, keys and file); BUILD/afv-index is the
C code on the host (src/index/afv_index.c, the app's builder; afv_index_lookup.c, a client's lookup).
Checked here: the request parser on valid and invalid files, the normalisation of the C test's cases
and of random fields, a client's keys of plain words, and the files of collections of schema 11 and
18 (made here with sqlite3 as Anki lays them out), in one pass and in several (little memory), each
read back by the other side, and the atomic publication. When the `anki` package (Anki 26.09.3) can
be imported, here or by AFV_ANKI_PYTHON, collections made by Anki itself too (AFV_REQUIRE_ANKI=1 makes
its absence a failure).
"""
import json
import os
import random
import sqlite3
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import afv_index as ref  # noqa: E402

BINARY = None
LAPIS = ["Expression", "ExpressionFurigana", "ExpressionReading", "ExpressionAudio", "SelectionText",
         "MainDefinition", "DefinitionPicture", "Sentence", "SentenceFurigana", "SentenceAudio", "Picture",
         "Glossary", "Hint", "IsWordAndSentenceCard", "IsClickCard", "IsSentenceCard", "IsAudioCard",
         "PitchPosition", "PitchCategories", "Frequency", "FreqSort", "MiscInfo"]
KANJI = "猫犬日本語学生先年食飲見行来話書読手目耳山川空海雨雪春夏秋冬朝夜時間人子女男"
HIRA = "あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめもやゆよらりるれろわをんがぎぐっゃー"
WORDS = [("猫", "ねこ"), ("日本語", "にほんご"), ("コーヒー", "コーヒー"), ("食べる", "たべる"), ("する", "する"),
         ("Ｔシャツ", "てぃーしゃつ"), ("R&B", "あーるあんどびー"), ("一緒に", "いっしょに"), ("ヴァイオリン", "ヴァイオリン")]
REQUEST = b'{"v": 1, "notetypes": [], "key": "Expression", "reading": "ExpressionReading"}'


def run(*args, **kw):
    return subprocess.run([BINARY, *map(str, args)], check=True, capture_output=True, **kw).stdout


def word(i):
    """The i-th word (form, reading), as tests/index/test_afv_index.c makes them."""
    form, reading, v = "", "", i
    while True:
        form += KANJI[v % 38]
        reading += HIRA[(v + i) % 52] + HIRA[(v // 7 + i) % 46]
        v //= 38
        if not v:
            break
    if i % 3 == 0:
        form += HIRA[i % 46]
        reading += HIRA[i % 46]
    return form, reading


def katakana(s):
    return "".join(chr(ord(c) + 0x60) if 0x3041 <= ord(c) <= 0x3096 else c for c in s)


def lapis_flds(expression, reading, sentence="猫が<b>好き</b>"):
    f = [""] * 22
    f[0], f[2] = expression, reading
    f[5] = '<div class="yomitan-glossary"><ol><li>a meaning</li></ol></div>'
    f[7] = sentence
    return "\x1f".join(f)


def notes_of(n, seed=1):
    """n notes as a collection has them: Lapis notes (HTML, furigana, katakana, sound tags, no reading,
    duplicates), Basic notes, a note type whose field is lowercase."""
    rnd = random.Random(seed)
    out = []
    for i in range(n):
        f, r = word(i)
        k = i % 10
        if k == 0:
            out.append(("lapis", lapis_flds(f, r)))
        elif k == 1:
            out.append(("lapis", lapis_flds(f"<b>{f}</b>&nbsp;", r)))
        elif k == 2:
            out.append(("lapis", lapis_flds(f, katakana(r))))
        elif k == 3:
            out.append(("lapis", lapis_flds(f" {f}[{r}] ", f"<span>{r}</span>")))
        elif k == 4:
            out.append(("lapis", lapis_flds(f, "")))
        elif k == 5:
            out.append(("vocab", f"{f}\x1fa meaning"))
        elif k == 6:
            out.append(("basic", f"{f}\x1f{r}"))
        elif k == 7:
            out.append(("lapis", lapis_flds(f, r + "[sound:x.mp3]")))
        elif k == 8:  # a duplicate of an earlier note, as mining twice makes one
            j = rnd.randrange(max(1, i))
            fj, rj = word(j - j % 10)
            out.append(("lapis", lapis_flds(fj, rj)))
        else:
            out.append(("lapis", lapis_flds('<img src="pic.jpg">' if i % 20 == 9 else f"&#x{ord(f[0]):X};{f[1:]}", r)))
    return out


TYPES = {"lapis": (1667218449922, "Lapis", LAPIS), "vocab": (1700000000001, "Vocab", ["expression", "Meaning"]),
         "basic": (1700000000002, "Basic", ["Front", "Back"])}


def make_collection(path, notes, schema, mod=1791158400123):
    """A collection.anki2 of the notes, laid out as Anki's schema 11 (col.models) or 18 (the notetypes
    and fields tables): only what the index reads."""
    con = sqlite3.connect(path)
    con.create_collation("unicase", ref._unicase)
    models = {}
    if schema == 11:
        for ntid, name, fields in TYPES.values():
            models[str(ntid)] = {"id": ntid, "name": name, "flds": [{"name": f, "ord": i} for i, f in enumerate(fields)]}
    con.executescript("""
        CREATE TABLE col (id integer primary key, crt integer not null, mod integer not null, scm integer not null,
          ver integer not null, dty integer not null, usn integer not null, ls integer not null, conf text not null,
          models text not null, decks text not null, dconf text not null, tags text not null);
        CREATE TABLE notes (id integer primary key, guid text not null, mid integer not null, mod integer not null,
          usn integer not null, tags text not null, flds text not null, sfld integer not null, csum integer not null,
          flags integer not null, data text not null);
    """)
    con.execute("INSERT INTO col VALUES (1, 0, ?, 0, ?, 0, 0, 0, '{}', ?, '{}', '{}', '{}')",
                (mod, schema, json.dumps(models) if schema == 11 else ""))
    if schema >= 15:
        con.executescript("""
            CREATE TABLE notetypes (id integer NOT NULL PRIMARY KEY, name text NOT NULL COLLATE unicase,
              mtime_secs integer NOT NULL, usn integer NOT NULL, config blob NOT NULL);
            CREATE TABLE fields (ntid integer NOT NULL, ord integer NOT NULL, name text NOT NULL COLLATE unicase,
              config blob NOT NULL, PRIMARY KEY (ntid, ord)) without rowid;
        """)
        for ntid, name, fields in TYPES.values():
            con.execute("INSERT INTO notetypes VALUES (?, ?, 0, 0, x'')", (ntid, name))
            con.executemany("INSERT INTO fields VALUES (?, ?, ?, x'')", [(ntid, i, f) for i, f in enumerate(fields)])
    con.executemany("INSERT INTO notes VALUES (?, ?, ?, 0, 0, '', ?, 0, 0, 0, '')",
                    [(1000 + i, f"g{i}", TYPES[t][0], flds) for i, (t, flds) in enumerate(notes)])
    con.commit()
    con.close()


class Pairs(list):
    """An object's members in order, a key there twice allowed (which json.dumps cannot write)."""


def dumps(v, ascii_only):
    """JSON text of v, Pairs included; ascii_only: escapes for everything outside ASCII."""
    if isinstance(v, Pairs):
        return "{" + ", ".join(json.dumps(k, ensure_ascii=ascii_only) + ": " + dumps(x, ascii_only) for k, x in v) + "}"
    if isinstance(v, list):
        return "[" + ", ".join(dumps(x, ascii_only) for x in v) + "]"
    return json.dumps(v, ensure_ascii=ascii_only)


class Requests(unittest.TestCase):
    VALID = [b'{"v": 1, "notetypes": ["Lapis"], "key": "Expression", "reading": "ExpressionReading"}',
             b' \r\n\t{"key":"Expression","v":1}\n', b'{"v": 1, "key": "Expression", "reading": null}',
             b'{"v": 1, "key": "Expression", "x": {"a": [1, 2.5e-3, true, false, null, "\\ud83d\\ude00"]}}',
             b'{"v": 1, "key": "\\u0045xpression"}',
             '{"v": 1, "key": "\\ud83d\\ude00", "notetypes": ["日本語", "Kiku"]}'.encode(),
             b'{"v": 1, "key": "x", "a": {"key": 1}, "b": [{"key": 2}, {"key": 3}]}',
             '{"v": 1, "key": "x", "Key": "y", "k\\u00e9y": 1, "kèy": 2}'.encode()]
    INVALID = [b"", b"[]", b"{}", b'{"v": 1}', b'{"v": 2, "key": "x"}', b'{"v": 1.0, "key": "x"}',
               b'{"v": true, "key": "x"}', b'{"v": 1, "key": ""}', b'{"v": 1, "key": "a\\u0000b"}',
               b'{"v": 1, "key": "\\ud800"}', b'{"v": 1, "key": "x", "notetypes": null}',
               b'{"v": 1, "key": "x", "y": NaN}', b'\xef\xbb\xbf{"v": 1, "key": "x"}', b'{"v": 1, "key": "\xc3\x28"}',
               b'{"v": 1, "key": "x",}', b'{"v": 1, "key": "x", "reading": 3}',
               # the interface's rules for any of its JSON files: no key twice in any object, no NUL and no
               # lone surrogate in any string
               b'{"v": 1, "key": 5, "key": "Expression"}', b'{"v": 1, "key": "x", "\\u006bey": "x"}',
               b'{"v": 1, "key": "x", "a": {"y": 1, "z": [{}], "y": 2}}',
               '{"v": 1, "key": "x", "a": [{"\\u00e9": 1, "é": 2}]}'.encode(),
               b'{"k\\u0000ey": 3, "v": 1, "key": "x"}', b'{"v": 1, "key": "x", "a": "\\u0000"}',
               b'{"v": 1, "key": "x", "a": [["\\ud800"]]}', b'{"v": 1, "key": "x", "a": {"b": "\\udc00"}}',
               b'{"v": 1, "key": "x", "a": "\\ud83d\\u0041"}', b'{"\\udfff": 1, "v": 1, "key": "x"}']

    def c_request(self, data):
        with tempfile.NamedTemporaryFile(suffix=".json") as f:
            f.write(data)
            f.flush()
            out = subprocess.run([BINARY, "request", f.name], capture_output=True, text=True).stdout.strip()
        return None if out in ("invalid", "missing") else json.loads(out)

    @staticmethod
    def random_value(rnd, depth=0):
        k = rnd.randrange(8 if depth < 3 else 5)
        if k == 0:
            return None
        if k == 1:
            return rnd.choice([True, False])
        if k == 2:
            return rnd.choice([0, 1, -7, 2.5, 1e-3, 10 ** 20])
        if k in (3, 4):
            return "".join(rnd.choice(["a", "日", "\\", '"', "\n", "😀", "\u00e9", " "] * 30 + ["\0", "\ud800", "\udc00"])
                           for _ in range(rnd.randrange(4)))
        if k in (5, 6):
            return [Requests.random_value(rnd, depth + 1) for _ in range(rnd.randrange(3))]
        return Pairs((rnd.choice(["a", "b", "v", "key", "x y", "\u00e9", "😀", "z"]), Requests.random_value(rnd, depth + 1))
                     for _ in range(rnd.randrange(3)))  # (a key there twice now and then)

    @staticmethod
    def random_request(rnd):
        """A request as a client might write one: valid, or one change away from it."""
        name = lambda: "".join(rnd.choice(["E", "x", "p", "日本", "語", "_", " ", "-", "ア", "\u00e9", "\t"])
                               for _ in range(rnd.randrange(0, 6)))
        members = [("v", rnd.choice([1, 1, 1, 1, 2, 1.0, "1", True]))]
        members.append(("key", rnd.choice([name(), name(), "Expression", 5, None])))
        if rnd.random() < 0.7:
            members.append(("reading", rnd.choice([name(), "", None, "ExpressionReading", 3])))
        if rnd.random() < 0.7:
            members.append(("notetypes", [name() for _ in range(rnd.randrange(0, 4))] if rnd.random() < 0.9 else None))
        for _ in range(rnd.randrange(3)):
            members.append((rnd.choice(["extra", "keys", "Key", "v2"]), Requests.random_value(rnd)))
        if rnd.random() < 0.2:
            members.append(rnd.choice(members))  # a key twice
        rnd.shuffle(members)
        sep = rnd.choice([", ", ",", ",\n  "])
        text = "{" + sep.join(json.dumps(k) + rnd.choice([": ", ":"]) + dumps(v, rnd.random() < 0.5)
                              for k, v in members) + "}"
        data = (rnd.choice(["", " ", "\n"]) + text + rnd.choice(["", "\n", " \r\n"])).encode("utf-8", "surrogatepass")
        if rnd.random() < 0.15:  # one byte changed
            b = bytearray(data)
            b[rnd.randrange(len(b))] = rnd.randrange(256)
            data = bytes(b)
        return data

    def test_the_c_parser_reads_requests_as_the_reference(self):
        rnd = random.Random(9)
        cases = list(self.VALID) + list(self.INVALID) + [self.random_request(rnd) for _ in range(4000)]
        agree = valid = 0
        for data in cases:
            want = ref.parse_request(data)
            got = self.c_request(data)
            if want is None:
                self.assertIsNone(got, data)
            else:
                valid += 1
                self.assertIsNotNone(got, data)
                self.assertEqual(got["key"].encode(), want.key, data)
                self.assertEqual(got["reading"].encode(), want.reading, data)
                self.assertEqual([n.encode() for n in got["notetypes"]], want.notetypes, data)
                self.assertEqual(int(got["hash"], 16), want.hash(), data)
            agree += 1
        self.assertGreater(valid, 200)
        self.assertGreater(len(cases) - valid, 500)
        for v in self.VALID:
            self.assertIsNotNone(ref.parse_request(v), v)
        for v in self.INVALID:
            self.assertIsNone(ref.parse_request(v), v)

    def test_the_hash_ignores_order_case_and_repeats(self):
        a = ref.parse_request(b'{"v":1,"notetypes":["Lapis","Kiku"],"key":"Expression","reading":"ExpressionReading"}')
        b = ref.parse_request(b'{"v":1,"notetypes":["kiku","LAPIS","lapis"],"key":"EXPRESSION","reading":"expressionreading"}')
        c = ref.parse_request(b'{"v":1,"notetypes":["Lapis"],"key":"Expression","reading":"ExpressionReading"}')
        self.assertEqual(a.hash(), b.hash())
        self.assertNotEqual(a.hash(), c.hash())


class Normalisation(unittest.TestCase):
    CASES = ["猫", "<b>猫</b>", "<!-- c -->猫", "a < b", "&lt;猫&gt;", "&amp;lt;", "&nbsp;猫&nbsp;", "猫&#12288;犬",
             "&#x732B;&#29483;", "&#0;&#xD800;&#x110000;&#12345678;&#x;", "漢字[かんじ]", "日本[にほん] 語[ご]",
             "これは 日本[にほん]", "食[た]べる", "[かんじ]", "a [x]", "漢字[]", "猫[sound:a.mp3]", "猫 [sound:a.mp3]",
             "ＡＢＣ１２３！～", "漢字［かんじ］", "  猫\t\n犬  ", "\u3000猫\u3000", "\u00a0猫", "コーヒー", "ヴァイオリン",
             "ヽヾヷヺ", "<img src=\"neko.jpg\">", "à la carte", "ムム", "\U00020020", "a]b[c]", "x[sound:]y",
             "<style>b{}</style>猫", "<STYLE a>x</Style>猫<script>y</script>", "<style>猫", "<styles>猫</styles>",
             "<script>猫"]

    def c_norm(self, texts, reading):
        out = run("norm", *(["--reading"] if reading else []), *texts)
        return out.split(b"\n")[:-1]

    def test_cases_and_random_fields_are_the_c_builders(self):
        rnd = random.Random(7)
        pieces = ["a", "Z", "&", "<", ">", "<b>", "</b>", "<!--", "-->", "[", "]", "[sound:", " ", "\t", "\u00a0",
                  "\u3000", "à", "ム", "ア", "ヴ", "ー", "猫", "語", "か", "Ａ", "！", "😀", "&nbsp;", "&amp;", "&#12288;",
                  "&#x41;", "&#", ";", "#", "x", "<style>", "</style>", "<script ", "</SCRIPT>"]
        texts = list(self.CASES)
        for _ in range(3000):
            texts.append("".join(rnd.choice(pieces) for _ in range(rnd.randrange(12))))
        for reading in (False, True):
            for start in range(0, len(texts), 500):
                batch = [t for t in texts[start:start + 500] if t]
                got = self.c_norm(batch, reading)
                self.assertEqual(len(got), len(batch))
                for t, g in zip(batch, got):
                    self.assertEqual(g, ref.normalize(t, reading), f"{t!r} (reading={reading})")

    def test_plain_words_are_their_escaped_fields(self):
        rnd = random.Random(8)
        pieces = ["a", "&", "<", ">", '"', "'", " ", "\t", "\u00a0", "\u3000", "à", "ム", "ア", "猫", "Ａ", "～", "😀",
                  "&nbsp;", "]"]
        for _ in range(3000):
            x = "".join(rnd.choice(pieces) for _ in range(rnd.randrange(8)))
            for reading in (False, True):
                self.assertEqual(ref.plain(x, reading), ref.normalize(ref.html_escape(x), reading), repr(x))
        self.assertIsNone(ref.plain("漢字[かんじ]"))

    def test_a_clients_keys_are_the_c_lookups(self):
        words = WORDS + [word(i) for i in range(200)] + [("漢字[x]", "かんじ"), ("", "x"), ("猫", ""), ("猫", "x[y]")]
        for form, reading in words:
            got = run("keys", form, reading).decode().split()
            k = ref.word_keys(form, reading)
            if k is None:
                self.assertEqual(got, ["nokey"], form)
            else:
                self.assertEqual(got, [f"{k[0]:016x}", f"{k[1]:016x}" if k[1] is not None else "-"], (form, reading))
        self.assertEqual(ref.word_keys("猫", "ねこ"), (0xc26efe5d3e6897ee, 0xc26efe5dbf385828))


class Collections:
    """A temporary directory, and the two builders' files of a collection."""

    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.tmp = Path(cls.dir.name)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def build_both(self, col, *args, request=REQUEST, built=1791158460456):
        req = ref.parse_request(request)
        mod, notes = ref.collection_notes(col)
        want, stats = ref.build([n[1:] for n in notes], req, mod, built)
        stream, out = self.tmp / "notes.bin", self.tmp / "c.idx"
        ref.write_notes_stream(stream, notes, mod, request)
        cstats = json.loads(run("build", stream, out, "--built-ms", built, *args))
        return want, out.read_bytes(), stats, cstats


class Files(Collections, unittest.TestCase):
    def test_collections_of_both_schemas(self):
        notes = notes_of(4000)
        files = {}
        (self.tmp / "request.json").write_bytes(REQUEST)
        for schema in (11, 18):
            col = self.tmp / f"s{schema}.anki2"
            make_collection(col, notes, schema)
            want, got, stats, cstats = self.build_both(col)
            self.assertEqual(got, want, f"schema {schema}: the C builder's file is not the reference's")
            self.assertTrue(cstats["exact"] and cstats["passes"] == 1)
            self.assertEqual((cstats["keys"], cstats["keyed"], cstats["notes"]), (stats["keys"], stats["keyed"], 3600))
            self.assertEqual(stats["notes"], 4000 - 400)        # the Basic notes' type has no Expression field
            self.assertEqual(stats["keyed"], 4000 - 400 - 200)  # nor a picture-only note a key
            self.assertLess(stats["keys"], stats["keyed"])      # the duplicates are one key
            files[schema] = want
            self.assertIsNotNone(ref.check(want, ref.parse_request(REQUEST).hash()))
            (self.tmp / "py.idx").write_bytes(want)
            self.assertEqual(json.loads(run("check", self.tmp / "py.idx"))["keys"], stats["keys"])
            for i in range(0, 4000, 7):
                f, r = word(i)
                expect = {0: "pair", 1: "pair", 2: "pair", 3: "pair", 4: "form", 5: "form", 6: "none", 7: "pair",
                          9: "none" if i % 20 == 9 else "pair"}.get(i % 10)
                if expect is None:
                    continue
                got_c = run("find", self.tmp / "py.idx", f, r, "--request", self.tmp / "request.json").decode().strip()
                self.assertEqual(got_c, expect, (i, f, r))
                self.assertEqual(ref.find(want, f, r, ref.parse_request(REQUEST).hash()),
                                 {"pair": 2, "form": 1, "none": 0}[expect])
        self.assertEqual(files[11], files[18])  # the same notes: the same file

    def test_note_types_the_request_names(self):
        col = self.tmp / "types.anki2"
        make_collection(col, notes_of(3000, seed=5), 18)
        for request in (b'{"v": 1, "notetypes": ["lapis"], "key": "Expression", "reading": "ExpressionReading"}',
                        b'{"v": 1, "notetypes": ["Vocab", "Basic"], "key": "expression"}',
                        b'{"v": 1, "notetypes": ["Basic"], "key": "Front", "reading": "Back"}',
                        b'{"v": 1, "notetypes": ["Kiku"], "key": "Expression"}'):
            want, got, stats, _ = self.build_both(col, request=request)
            self.assertEqual(got, want, request)
            self.assertEqual(int(ref.header(want)["request_hash"], 16), ref.parse_request(request).hash())
        self.assertEqual(stats["keyed"], 0)  # no Kiku notes

    def test_several_passes_and_without_rewind(self):
        col = self.tmp / "big.anki2"
        make_collection(col, notes_of(30000, seed=2), 18)
        want, got, stats, cstats = self.build_both(col, "--mem", 64 * 1024)
        self.assertEqual(got, want)
        self.assertTrue(cstats["exact"] and cstats["passes"] > 2 and cstats["mem_peak"] <= 64 * 1024, cstats)
        _, got, _, cstats = self.build_both(col, "--mem", 64 * 1024, "--no-rewind")
        self.assertFalse(cstats["exact"])
        self.assertGreater(cstats["lost"], 0)
        h = ref.check(got)
        self.assertIsNotNone(h)
        self.assertEqual((h["flags"], h["lost"]), (0, cstats["lost"]))

    def test_caps_and_publication(self):
        col = self.tmp / "cap.anki2"
        make_collection(col, notes_of(3000, seed=3), 11)
        mod, notes = ref.collection_notes(col)
        req = ref.parse_request(REQUEST)
        want, stats = ref.build([n[1:] for n in notes], req, max_keys=100, source_mod_ms=mod)
        stream = self.tmp / "notes.bin"
        ref.write_notes_stream(stream, notes, mod, REQUEST)
        run("build", stream, self.tmp / "cap.idx", "--max-keys", 100)
        self.assertEqual((self.tmp / "cap.idx").read_bytes(), want)
        self.assertEqual(stats["keys"], 100)
        # published: index/<client>.idx, no .tmp left, the same bytes as a build (built time 0 in both)
        out = self.tmp / "index"
        out.mkdir()
        run("publish", stream, out, "rubi")
        self.assertEqual((out / "rubi.idx").read_bytes(), ref.build([n[1:] for n in notes], req, mod)[0])
        self.assertEqual(sorted(p.name for p in out.iterdir()), ["rubi.idx"])
        run("publish", stream, out, "rubi")  # over an existing one
        self.assertEqual(sorted(p.name for p in out.iterdir()), ["rubi.idx"])
        self.assertNotEqual(subprocess.run([BINARY, "publish", stream, out, "Rubi"], capture_output=True).returncode, 0)

    def test_a_damaged_file_is_unknown(self):
        col = self.tmp / "d.anki2"
        make_collection(col, notes_of(500, seed=4), 18)
        want, _, _, _ = self.build_both(col)
        rnd = random.Random(5)
        path = self.tmp / "damaged.idx"
        words = [word(i) for i in range(0, 500, 5)] + [word(100000 + i) for i in range(20)]
        truth = {w: ref.find(want, *w) for w in words}
        for t in range(150):
            data = bytearray(want)
            for _ in range(rnd.randrange(1, 6)):
                data[rnd.randrange(len(data))] ^= rnd.randrange(1, 256)
            if t % 5 == 0:
                data = data[:rnd.randrange(len(data))]
            path.write_bytes(bytes(data))
            for w in words[::9]:
                got = run("find", path, *w).decode().strip()
                self.assertIn(got, ("bad", "none", {2: "pair", 1: "form", 0: "none"}[truth[w]]), (t, w))
                self.assertEqual({"bad": -2, "none": 0, "form": 1, "pair": 2}[got], ref.find(bytes(data), *w), (t, w))


ANKI_MAKE = r"""
import json, sys
from anki.collection import Collection
path, schema = sys.argv[1], int(sys.argv[2])
col = Collection(path)
mm = col.models
m = mm.new("Lapis")
for name in json.loads(sys.argv[3]):
    mm.add_field(m, mm.new_field(name))
t = mm.new_template("Mining")
t["qfmt"] = "{{Expression}}"
t["afmt"] = "{{ExpressionReading}}"
mm.add_template(m, t)
mm.add(m)
lapis = mm.by_name("Lapis")
basic = mm.by_name("Basic")
words = json.loads(sys.argv[4])
for i, (form, reading) in enumerate(words):
    n = col.new_note(lapis if i % 4 else basic)
    if i % 4 == 0:
        n["Front"], n["Back"] = form, reading
    elif i % 4 == 1:
        n["Expression"], n["ExpressionReading"] = "<b>" + form + "</b>", reading
    elif i % 4 == 2:
        n["Expression"], n["ExpressionReading"], n["ExpressionFurigana"] = form, "", form + "[" + reading + "]"
    else:
        n["Expression"], n["ExpressionReading"] = form, reading
    col.add_note(n, col.decks.id("Default"))
col.close(downgrade=schema == 11)
print(json.dumps({"notes": len(words)}))
"""


def anki_python():
    try:
        import anki  # noqa: F401
        return sys.executable
    except ImportError:
        return os.environ.get("AFV_ANKI_PYTHON")


@unittest.skipUnless(anki_python() or os.environ.get("AFV_REQUIRE_ANKI") == "1",
                     "the anki package is not installed (AFV_ANKI_PYTHON names a Python that has it)")
class AnkisOwnCollections(Collections, unittest.TestCase):
    def test_anki_26_collections_of_both_schemas(self):
        python = anki_python()
        if not python:
            raise AssertionError("AFV_REQUIRE_ANKI=1, but the anki package cannot be imported")
        words = [word(i) for i in range(400)]
        keys = {}
        (self.tmp / "request.json").write_bytes(REQUEST)
        for schema in (18, 11):
            col = self.tmp / f"anki{schema}" / "collection.anki2"
            col.parent.mkdir()
            subprocess.run([python, "-c", ANKI_MAKE, col, str(schema), json.dumps(LAPIS), json.dumps(words)],
                           check=True, capture_output=True, timeout=300)
            with sqlite3.connect(col) as con:
                self.assertEqual(con.execute("SELECT ver FROM col").fetchone()[0], schema)
            want, got, stats, cstats = self.build_both(col)
            self.assertEqual(got, want, f"Anki's schema {schema}")
            self.assertEqual(stats["keyed"], 300)  # the Basic notes have no Expression
            keys[schema] = want[128:]
            (self.tmp / "a.idx").write_bytes(want)
            for i, (f, r) in enumerate(words):
                expect = ("none", "pair", "form", "pair")[i % 4]
                got_c = run("find", self.tmp / "a.idx", f, r, "--request", self.tmp / "request.json").decode().strip()
                self.assertEqual(got_c, expect, (schema, i, f, r))
            print(f"anki: schema {schema}: {stats['notes']} notes, {stats['keys']} keys, {stats['bytes']} B")
        self.assertEqual(keys[11], keys[18])


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    BINARY = sys.argv.pop(1)
    unittest.main(verbosity=2)
