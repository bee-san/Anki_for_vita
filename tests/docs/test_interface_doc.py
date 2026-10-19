"""docs/interface.md's examples against the document's own rules: every JSON example parses and is
version 1, the paths are under ROOT, the example note, result and status follow the field rules, and
the worked GUID example is what the derivation it describes gives."""
import hashlib
import json
import re
import unittest
from pathlib import Path

DOC = Path(__file__).resolve().parents[2] / "docs" / "interface.md"
TEXT = DOC.read_text(encoding="utf-8")
ROOT = "ux0:data/Anki_for_vita/"
BASE91 = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&()*+,-./:;<=>?@[]^_`{|}~"
CLIENT = re.compile(r"^[a-z0-9_-]{1,32}$")
ID = re.compile(r"^[a-z0-9_-]{1,64}$")  # lower case: the memory card may not tell case apart
STATUSES = {"added", "exists", "duplicate", "rejected"}
RESULTS = {"ok", "error", "cancelled", "full_sync_needed"}


def derived_guid(client, note_id):
    """The derivation docs/interface.md describes: base91 (Anki's alphabet), most significant digit
    first, of the first 64 bits (big-endian) of SHA-256 of "<client>:<id>"."""
    v = int.from_bytes(hashlib.sha256(f"{client}:{note_id}".encode()).digest()[:8], "big")
    digits = ""
    while True:
        digits = BASE91[v % 91] + digits
        v //= 91
        if not v:
            return digits


def examples():
    return [json.loads(block) for block in re.findall(r"```json\n(.*?)\n```", TEXT, re.S)]


DISALLOWED = set('[]<>:"/?*^\\|')  # rslib media/files.rs disallowed_char
DEVICE = re.compile(r"^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$)")


def media_name_ok(name):
    """A media name Anki 26.09.3 stores unchanged, in lower case (docs/interface.md's rules)."""
    import unicodedata
    return (0 < len(name.encode()) <= 120 and unicodedata.normalize("NFC", name) == name
            and name == name.lower() and not (set(name) & DISALLOWED)
            and all(ord(c) >= 0x20 and ord(c) != 0x7F and c != "\u00a0" for c in name)
            and all(unicodedata.category(c) != "Cn" for c in name)
            and not DEVICE.match(name) and not name.endswith((" ", "."))
            and name not in ("thumbs.db", ".ds_store"))


class InterfaceDoc(unittest.TestCase):
    def test_every_example_is_a_version_1_object(self):
        found = examples()
        self.assertGreaterEqual(len(found), 6)
        for e in found:
            with self.subTest(example=str(e)[:60]):
                self.assertIsInstance(e, dict)
                self.assertEqual(e.get("v"), 1)
                self.assertLess(len(json.dumps(e, ensure_ascii=False).encode()), 64 * 1024)

    def test_replacing_a_file_does_not_need_rename_over_a_file(self):
        # the Vita's sceIoRename refuses an existing destination: the rule renames the old one away
        section = TEXT.split("## Writing a file", 1)[1].split("\n## ", 1)[0]
        for step in ("`<name>.tmp`", "`<name>` to `<name>.old`", "`<name>.tmp` to `<name>`", "reads\n`<name>.old`"):
            self.assertIn(step, section)

    def test_the_media_name_rule_is_ankis(self):
        section = TEXT.split("- `<name>` of a media file", 1)[1].split("- `<file>` of a note type", 1)[0]
        self.assertIn("`[ ] < > : \" / ? * ^ \\ |`", section)  # every disallowed character, as rslib lists them
        self.assertIn("lower case", section)
        for bad in ("Shot.jpg", "a[1].jpg", "con.jpg", "x.", "a b ", "thumbs.db", "e\u0301.jpg", "a\u00a0b.jpg"):
            self.assertFalse(media_name_ok(bad), bad)
        for good in ("vitajp_0123456789abcdef0123456789abcdef.jpg", "shot_9f0c2e41.jpg", "音声.mp3", "console.jpg"):
            self.assertTrue(media_name_ok(good), good)

    def test_the_paths_are_under_root(self):
        self.assertIn(f"Everything is under `{ROOT.rstrip('/')}/`", TEXT)
        self.assertIn("`<id>`: 1-64 characters of `[a-z0-9_-]`", TEXT)  # the rule ID checks
        table = TEXT.split("## Where", 1)[1].split("Names:", 1)[0]
        paths = re.findall(r"^\| `([^`]+)` \|", table, re.M)
        self.assertGreaterEqual(len(paths), 8)
        for p in paths:
            self.assertTrue(p.startswith("ROOT/"), p)
            self.assertNotIn("private", p)  # the private files are not part of the interface

    def notes(self):
        return [e for e in examples() if "fields" in e]

    def test_the_example_notes_follow_the_rules(self):
        notes = self.notes()
        self.assertEqual(len(notes), 2)
        for n in notes:
            with self.subTest(id=n["id"]):
                self.assertRegex(n["id"], ID)
                if "guid" in n:
                    self.assertLessEqual(len(n["guid"]), 32)
                    self.assertTrue(all(0x21 <= ord(c) <= 0x7E for c in n["guid"]), n["guid"])
                self.assertTrue(n["notetype"].get("name"))
                self.assertIsInstance(n["deck"], str)
                self.assertTrue(all(isinstance(k, str) and isinstance(v, str) for k, v in n["fields"].items()))
                self.assertIsInstance(n["created"], int)
                for tag in n.get("tags", []):
                    self.assertNotIn(" ", tag)
                for name in n.get("media", []):
                    self.assertTrue(media_name_ok(name), name)
                    self.assertTrue(any(name in v for v in n["fields"].values()), f"{name} is used by no field")
                for f in n.get("duplicate_check", {}).get("fields", []):
                    self.assertIn(f, n["fields"])
                if "definition" in n["notetype"]:
                    d = n["notetype"]["definition"]
                    self.assertTrue(d.endswith(".json") and media_name_ok(d), d)

    def test_the_result_and_status_examples(self):
        results = [e for e in examples() if "status" in e and "note_id" in e]
        self.assertEqual(len(results), 1)
        self.assertIn(results[0]["status"], STATUSES)
        self.assertRegex(results[0]["id"], ID)
        table = TEXT.split("| `status` |", 1)[1].split("\n\n", 1)[0]
        self.assertEqual(set(re.findall(r"^\| `([a-z]+)` \|", table, re.M)), STATUSES)
        status = [e for e in examples() if "last_result" in e]
        self.assertEqual(len(status), 1)
        self.assertIn(status[0]["last_result"], RESULTS)
        self.assertRegex(status[0]["server"], r"^[A-Za-z0-9.-]+$")  # a host name only
        for r in RESULTS:
            self.assertIn(f"`{r}`", TEXT)

    def test_interface_and_index_request_examples(self):
        iface = [e for e in examples() if "interfaces" in e]
        self.assertEqual(len(iface), 1)
        self.assertIn(1, iface[0]["interfaces"])
        req = [e for e in examples() if "key" in e and "notetypes" in e]
        self.assertEqual(len(req), 1)
        self.assertIsInstance(req[0]["notetypes"], list)
        self.assertIsInstance(req[0]["key"], str)

    def test_the_guid_derivation_and_its_worked_example(self):
        self.assertEqual(len(BASE91), 91)
        self.assertEqual(len(set(BASE91)), 91)
        self.assertIn("``" + BASE91[62:] + "``", TEXT)  # the alphabet's marks, as the document gives them
        m = re.search(r"client\s+`([a-z0-9_-]+)`\s+and\s+id\s+`([a-z0-9_-]+)`\s+give\s+`` (\S+) ``", TEXT)
        self.assertIsNotNone(m, "the worked example is missing")
        client, note_id, guid = m.groups()
        self.assertRegex(client, CLIENT)
        self.assertEqual(derived_guid(client, note_id), guid)
        # the GUID is the same 64 bits Anki's own GUIDs hold: at most 10 base91 digits
        self.assertLessEqual(len(derived_guid("x", "y")), 10)
        self.assertEqual(derived_guid("rubi", "0"), derived_guid("rubi", "0"))
        self.assertNotEqual(derived_guid("rubi", "a"), derived_guid("rubi", "b"))


if __name__ == "__main__":
    unittest.main()
