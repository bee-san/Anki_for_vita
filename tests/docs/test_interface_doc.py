"""docs/interface.md, checked against itself.

- Every JSON example parses, is version 1 and follows the field rules.
- Every path is under ROOT, and none is private.
- The worked GUID example is what the derivation the prose describes gives.
- The rule sentences that other apps build against are pinned. Changing a rule means changing this
  test in the same pull request, which is what a contract is for.
"""
import hashlib
import json
import re
import unicodedata
import unittest
from pathlib import Path

DOC = Path(__file__).resolve().parents[2] / "docs" / "interface.md"
TEXT = DOC.read_text(encoding="utf-8")
FLAT = re.sub(r"\s+", " ", TEXT)  # the prose with its line breaks folded, for sentences that wrap
ROOT = "ux0:data/Anki_for_vita/"
BASE91 = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&()*+,-./:;<=>?@[]^_`{|}~"
CLIENT = re.compile(r"^[a-z0-9_-]{1,32}$")
ID = re.compile(r"^[a-z0-9_-]{1,64}$")  # lower case: the memory card may not tell case apart
MEDIA = re.compile(r"^[a-z0-9._-]{1,120}$")
DEVICE = re.compile(r"^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$)")
STATUSES = {"added", "exists", "duplicate", "rejected"}
RESULTS = {"none", "ok", "error", "cancelled", "full_sync_needed"}
CREATED = (1136073600, 4102444800)  # 2006-01-01 .. 2100-01-01


def base91(v):
    """Most significant digit first; 0 gives 'a'."""
    digits = ""
    while True:
        digits = BASE91[v % 91] + digits
        v //= 91
        if not v:
            return digits


def derived_guid(client, note_id):
    """The derivation the document describes: base91 of the first 64 bits, big-endian, of the
    SHA-256 of "<client>:<id>"."""
    return base91(int.from_bytes(hashlib.sha256(f"{client}:{note_id}".encode()).digest()[:8], "big"))


def examples():
    return [json.loads(block) for block in re.findall(r"```json\n(.*?)\n```", TEXT, re.S)]


def media_name_ok(name):
    """docs/interface.md's media-name rule."""
    return (bool(MEDIA.match(name)) and not name.startswith(".") and not name.endswith(".")
            and not DEVICE.match(name) and name != "thumbs.db")


def section(start, end):
    return TEXT.split(start, 1)[1].split(end, 1)[0]


class Examples(unittest.TestCase):
    def test_every_example_is_a_version_1_object(self):
        found = examples()
        self.assertGreaterEqual(len(found), 6)
        for e in found:
            with self.subTest(example=str(e)[:60]):
                self.assertIsInstance(e, dict)
                self.assertEqual(e.get("v"), 1)
                self.assertLessEqual(len(json.dumps(e, ensure_ascii=False).encode()), 65536)
                self.assertNotIn("\u0000", json.dumps(e, ensure_ascii=False))

    def notes(self):
        return [e for e in examples() if "fields" in e]

    def test_the_example_notes_follow_the_rules(self):
        notes = self.notes()
        self.assertEqual(len(notes), 2)
        for n in notes:
            with self.subTest(id=n["id"]):
                self.assertRegex(n["id"], ID)
                if "guid" in n:
                    self.assertTrue(1 <= len(n["guid"]) <= 32)
                    self.assertTrue(all(0x21 <= ord(c) <= 0x7E for c in n["guid"]), n["guid"])
                self.assertTrue(n["notetype"].get("name"))
                self.assertIsInstance(n["deck"], str)
                self.assertLessEqual(len(n["fields"]), 64)
                self.assertTrue(all(isinstance(k, str) and isinstance(v, str) for k, v in n["fields"].items()))
                self.assertIsInstance(n["created"], int)
                self.assertTrue(CREATED[0] <= n["created"] <= CREATED[1], n["created"])
                tags = n.get("tags", [])
                self.assertLessEqual(len(tags), 32)
                for tag in tags:
                    self.assertTrue(1 <= len(tag.encode()) <= 100)
                    self.assertFalse(set(tag) & {" ", "\u3000"} or any(unicodedata.category(c) == "Cc" for c in tag))
                media = n.get("media", [])
                self.assertLessEqual(len(media), 32)
                for name in media:
                    self.assertTrue(media_name_ok(name), name)
                    self.assertTrue(any(name in v for v in n["fields"].values()), f"{name} is used by no field")
                dup = n.get("duplicate_check", {}).get("fields", [])
                self.assertLessEqual(len(dup), 4)
                for f in dup:
                    self.assertIn(f, n["fields"])
                if "definition" in n["notetype"]:
                    d = n["notetype"]["definition"]
                    self.assertTrue(d.endswith(".json") and media_name_ok(d), d)

    def test_the_result_and_status_examples(self):
        results = [e for e in examples() if "status" in e and "note_id" in e]
        self.assertEqual(len(results), 1)
        r = results[0]
        self.assertIn(r["status"], STATUSES)
        self.assertRegex(r["id"], ID)
        for key, kind in (("synced", bool), ("note_id", int), ("time", int), ("message", str)):
            self.assertIsInstance(r[key], kind)
        table = TEXT.split("| `status` |", 1)[1].split("\n\n", 1)[0]
        self.assertEqual(set(re.findall(r"^\| `([a-z]+)` \|", table, re.M)), STATUSES)
        status = [e for e in examples() if "last_result" in e]
        self.assertEqual(len(status), 1)
        s = status[0]
        self.assertIn(s["last_result"], RESULTS)
        self.assertRegex(s["server"], r"^[A-Za-z0-9.-]+$")  # a host name only
        for key in ("pending", "unknown", "last_sync"):
            self.assertIsInstance(s[key], int)
        for value in RESULTS:
            self.assertIn(f"`{value}`", TEXT)

    def test_interface_and_index_request_examples(self):
        iface = [e for e in examples() if "interfaces" in e]
        self.assertEqual(len(iface), 1)
        self.assertIn(1, iface[0]["interfaces"])
        self.assertIsInstance(iface[0]["app"], str)
        self.assertIsInstance(iface[0]["app_version"], str)
        req = [e for e in examples() if "key" in e and "notetypes" in e]
        self.assertEqual(len(req), 1)
        self.assertIsInstance(req[0]["notetypes"], list)
        self.assertIsInstance(req[0]["key"], str)


class Paths(unittest.TestCase):
    def test_the_paths_are_under_root(self):
        self.assertIn(f"Everything is under `{ROOT.rstrip('/')}/`", TEXT)
        table = section("## Where", "## Names")
        paths = re.findall(r"^\| `([^`]+)` \|", table, re.M)
        self.assertGreaterEqual(len(paths), 8)
        for p in paths:
            self.assertTrue(p.startswith("ROOT/"), p)
            self.assertNotIn("private", p)  # the private files are not part of the interface

    def test_who_removes_what(self):
        table = section("## Where", "## Names")
        rows = {m.group(1): m.group(0) for m in re.finditer(r"^\| `([^`]+)` \|.*$", table, re.M)}
        self.assertIn("the app removes it once the note's result is final, never before",
                      rows["ROOT/inbox/<client>/<id>.json"])
        self.assertIn("the client, once every note that names it has a final result",
                      rows["ROOT/inbox/<client>/media/<name>"])
        self.assertIn("The app never writes into `inbox/` and never removes a client's media or note type files.",
                      FLAT)


class Names(unittest.TestCase):
    def test_the_media_name_rule(self):
        for bad in ("Shot.jpg", "a[1].jpg", "con.jpg", "com1", "x.", ".hidden", "a b.jpg", "thumbs.db",
                    "音声.mp3", "e\u0301.jpg", "a\u00a0b.jpg", "a/b.jpg", "", "x" * 121):
            self.assertFalse(media_name_ok(bad), bad)
        for good in ("vitajp_0123456789abcdef0123456789abcdef.jpg", "shot_9f0c2e41.jpg", "console.jpg",
                     "lapis-1.7.0.json", "x" * 120):
            self.assertTrue(media_name_ok(good), good)
        rule = re.sub(r"\s+", " ", section("- `<name>` of a media file", "- `<file>` of a note type"))
        for sentence in ("1-120 characters of `[a-z0-9._-]`", "it does not start or end with `.`",
                         "`con`, `prn`, `aux`, `nul`, `com1`-`com9`, `lpt1`-`lpt9`", "it is not `thumbs.db`",
                         "a file that is already there with the same bytes is left as it is"):
            self.assertIn(sentence, rule)

    def test_client_id_and_definition_names(self):
        for sentence in ("`<client>`: 1-32 characters of `[a-z0-9_-]`", "`<id>`: 1-64 characters of `[a-z0-9_-]`",
                         "`<file>` of a note type definition: a media name ending in `.json`"):
            self.assertIn(sentence, FLAT)


class Rules(unittest.TestCase):
    """The rule sentences, pinned (the audit's surviving mutants S1-S14, N2-N4)."""

    PINNED = (
        "at most 65,536 bytes (a note type definition at most 262,144 bytes)",
        "holds a NUL (U+0000) anywhere or a string that is not Unicode (an escaped lone surrogate",
        "holds a duplicate key in any object, or breaks its size or depth",
        "These rules hold for every version, so the app checks them before it reads `v`.",
        "except a note type definition, which is Anki's own schema-11 note type JSON as Anki writes it and holds no `v` of this interface",
        "A media file is 1 byte to 8 MiB.",
        "most significant digit first, of the first 64 bits (big-endian) of the SHA-256 of `<client>:<id>`; a value of 0 gives `a`",
        "1-32 characters from 0x21 to 0x7E",
        "The app never changes a note type the collection has.",
        "a standard note type (`\"type\": 0`); cloze note types are not taken",
        "1-64 fields with non-empty names, unique as Anki compares them (case-insensitively); 1-32 templates",
        "its `name`, and its `id` when the note gives one, equal the note's `notetype`",
        "except the id, the modification time and the sync state, which it sets",
        "A note gives at least one of `id` and `name`",
        "a deck name of at most 1,024 bytes",
        "A filtered deck's name rejects the note.",
        "A name the note type does not have rejects the note.",
        "At most 64 fields.",
        "the first listed field compared as an index key, the second (when there is one) as its reading",
        "A field over 4,096 bytes is not compared, so it finds no note, and neither does a first listed field that is empty once normalised.",
        "The app serves at most 64 requests (clients).",
        "Created when the collection does not have it, with its missing parents, as Anki does.",
        "compared exactly (case-sensitively)",
        "at most 32 Anki tags, each 1-100 bytes, with no space, no U+3000",
        "at most 32 names of files in `inbox/<client>/media/`",
        "`created`: seconds UTC, from 1136073600 (2006-01-01) to 4102444800 (2100-01-01)",
        "`duplicate_check` (optional): 1-4 of the note's field names",
        "The note gets the cards Anki makes for it, and at least one, as Anki does.",
        "a media file whose name the collection already has with other bytes rejects the note",
        "One bad note is only that note's rejection, and never stops a sync.",
        "A note this app added keeps the result `added`; it never becomes `exists`.",
        "an inbox file whose result is already final is removed, never taken again",
        "A client trusts an index only when the request hash in its header is that of the client's own request.",
        "A missing, older, foreign or damaged index means \"unknown\", never \"not there\".",
        "the app leaves an inbox file with a `v` it does not know where it is, unprocessed and unchanged",
        "It writes no index for a request with a `v` it does not know",
        "a client treats an outbox, status or index file with a `v` it does not know as absent",
        "The interface is not a privilege boundary between apps.",
        "flush it to the card (`sceIoSyncByFd`)",
        "writes `<name>.tmp`, flushes it (`sceIoSyncByFd`) and closes it",
        "a `.tmp` is removed; `<name>` there, a `.old` beside it is removed; `<name>` missing, `.old` is renamed back",
        "A client that removes a final result removes its `.old` too.",
        "ignore every `*.tmp` file",
        "A client writes a note's media files and note type file first and its `<id>.json` last",
        "Once it has written an inbox file, a client never rewrites or deletes it",
        "The client may remove a final result.",
        "their inbox files are still there, so the same sync adds them again",
        "removes the inbox files whose result is final",
        "always `false` for `duplicate` and `rejected`",
        "`time`: seconds UTC when the app wrote the result",
        "`last_sync`: seconds UTC of the last sync that completed",
        "The app writes each note's result as it takes the note in step 2",
        "the inbox's notes go into the Vita's collection before step 3's upload",
        "try again up to 3 times, 100 ms apart, before treating the file as absent",
        "it never removes the only copy",
    )

    def test_the_rules_are_there(self):
        for sentence in self.PINNED:
            with self.subTest(rule=sentence[:50]):
                self.assertIn(sentence, FLAT)

    def test_the_replace_steps_are_in_their_order(self):
        steps = re.sub(r"\s+", " ", section("A file that replaces one", "Readers:"))
        order = ["writes `<name>.tmp`", "removes a leftover `<name>.old`, then renames `<name>` to `<name>.old`",
                 "renames `<name>.tmp` to `<name>` and syncs the memory card", "removes `<name>.old`"]
        at = [steps.find(s) for s in order]
        self.assertTrue(all(i >= 0 for i in at), at)
        self.assertEqual(at, sorted(at), "the replace steps are out of order: a rename would hit an existing name")
        self.assertIn("read `<name>`; when there is none but there is a `<name>.old`, read `<name>.old`", FLAT)

    def test_the_new_file_steps(self):
        steps = re.sub(r"\s+", " ", section("A new file:", "A file that replaces one"))
        order = ["write `<name>.tmp`, then flush it to the card (`sceIoSyncByFd`) and close it",
                 "rename `<name>.tmp` to `<name>`", "sync the memory card (`sceIoSync`)"]
        at = [steps.find(s) for s in order]
        self.assertTrue(all(i >= 0 for i in at), at)
        self.assertEqual(at, sorted(at))

    def test_which_results_are_final(self):
        table = TEXT.split("| `status` |", 1)[1].split("\n\n", 1)[0]
        final = {m.group(1): m.group(2).strip() for m in re.finditer(r"^\| `([a-z]+)` \|[^|]*\| ([^|]*) \|$", table, re.M)}
        self.assertEqual(final, {"added": "once `synced`", "exists": "once `synced`", "duplicate": "yes", "rejected": "yes"})

    def test_the_inbox_steps_are_in_their_order(self):
        steps = re.sub(r"\s+", " ", section("## What a sync does with the inbox", "## A result"))
        order = ["brings its collection up to date with the server", "It takes the inbox's notes",
                 "It sends the new notes", "It marks the sent notes' results `synced`",
                 "It writes the duplicate indexes"]
        at = [steps.find(s) for s in order]
        self.assertTrue(all(i >= 0 for i in at), at)
        self.assertEqual(at, sorted(at))


# The whole document, pinned: its SHA-256 with runs of white space folded to one space. A change to
# the interface changes this number in the same pull request, and is listed in issue #1.
INTERFACE_SHA256 = "657ab438664a3762124a7b94cb817021b67be08b079fd466fa06278cf5956970"


class Pinned(unittest.TestCase):
    def test_the_document_is_the_pinned_one(self):
        digest = hashlib.sha256(FLAT.strip().encode()).hexdigest()
        self.assertEqual(digest, INTERFACE_SHA256,
                         "docs/interface.md changed: if that is intended, set INTERFACE_SHA256 to "
                         f"{digest} in tests/docs/test_interface_doc.py and list the change in issue #1")


class Guid(unittest.TestCase):
    def test_the_derivation_and_its_worked_example(self):
        self.assertEqual(len(BASE91), 91)
        self.assertEqual(len(set(BASE91)), 91)
        self.assertIn("``" + BASE91[62:] + "``", TEXT)  # the alphabet's marks, as the document gives them
        m = re.search(r"client\s+`([a-z0-9_-]+)`\s+and\s+id\s+`([a-z0-9_-]+)`\s+give\s+`` (\S+) ``", TEXT)
        self.assertIsNotNone(m, "the worked example is missing")
        client, note_id, guid = m.groups()
        self.assertRegex(client, CLIENT)
        self.assertEqual(derived_guid(client, note_id), guid)
        # the other byte order or digit order gives another GUID: the prose's words matter
        v = int.from_bytes(hashlib.sha256(f"{client}:{note_id}".encode()).digest()[:8], "little")
        self.assertNotEqual(base91(v), guid)
        self.assertNotEqual(derived_guid(client, note_id)[::-1], guid)
        self.assertEqual(base91(0), "a")
        self.assertLessEqual(len(derived_guid("x", "y")), 10)  # 64 bits: at most 10 base91 digits


if __name__ == "__main__":
    unittest.main()
