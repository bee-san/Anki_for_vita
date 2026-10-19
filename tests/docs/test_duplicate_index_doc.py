"""docs/duplicate-index.md against the reference implementation (tools/afv_index.py): the worked
example's bytes, the request hashes, the keys and the normalisation examples the document gives, and
the limits it states."""
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import afv_index as ref  # noqa: E402

DOC = (ROOT / "docs" / "duplicate-index.md").read_text(encoding="utf-8")
RUBI = b'{"v": 1, "notetypes": [], "key": "Expression", "reading": "ExpressionReading"}'


class DuplicateIndexDoc(unittest.TestCase):
    def test_the_request_example_and_its_hashes(self):
        block = re.search(r"```json\n(.*?)\n```", DOC, re.S).group(1)
        self.assertEqual(block.encode(), RUBI)
        req = ref.parse_request(RUBI)
        self.assertIn(f"For the request above it is `{req.hash():016x}`", DOC)
        lapis = ref.parse_request(b'{"v": 1, "notetypes": ["Lapis"], "key": "Expression", "reading": "ExpressionReading"}')
        self.assertIn(f'`"notetypes": ["Lapis"]`, `{lapis.hash():016x}`', DOC)

    def test_the_keys_given(self):
        form, pair = ref.word_keys("猫", "ねこ")
        self.assertIn(f"`K_F = {form:016x}`, the pair key `{pair:016x}`", DOC)

    def test_the_normalisation_examples(self):
        self.assertEqual(ref.normalize("日本[にほん] 語[ご]"), "日本語".encode())
        self.assertEqual(ref.normalize("日本[にほん] 語[ご]", True), "にほんご".encode())
        self.assertIn("`日本[にほん] 語[ご]` is `日本語` as a form, `にほんご` as a reading", DOC)
        self.assertEqual(ref.normalize("ＡＢＣ！"), b"ABC!")
        self.assertEqual(ref.normalize("コーヒー", True), "こーひー".encode())

    def test_the_worked_example(self):
        dump = re.search(r"The file is (\d+) bytes:\n\n```\n(.*?)\n```", DOC, re.S)
        size, text = int(dump.group(1)), dump.group(2)
        data = bytes.fromhex("".join(line[6:] for line in text.splitlines()))
        names = ["Expression", "ExpressionReading"]
        want, stats = ref.build([("Lapis", names, "<b>猫</b>\x1fネコ"), ("Lapis", names, "犬\x1f")],
                                ref.parse_request(RUBI), source_mod_ms=1792400000000, built_ms=1792400001000)
        self.assertEqual(data, want)
        self.assertEqual(size, len(want))
        self.assertIsNotNone(ref.check(want, ref.parse_request(RUBI).hash()))
        h = ref.parse_request(RUBI).hash()
        self.assertEqual(ref.find(want, "猫", "ねこ", h), ref.PAIR)
        self.assertEqual(ref.find(want, "犬", "いぬ", h), ref.FORM)
        self.assertEqual(ref.find(want, "猫", "びょう", h), ref.NONE)
        inu = ref.word_keys("犬")[0]
        self.assertIn(f"犬's form key `{inu:016x}`", DOC)
        self.assertIn("`dir = [0, 2]`", DOC)

    def test_the_limits_stated(self):
        largest = ref.HEADER + 4 * ((1 << ref.MAX_BITS) + 1) + 8 * ref.MAX_KEYS
        self.assertIn(f"The largest file is {largest:,} bytes", DOC)
        self.assertIn(f"at most {ref.HEADER + 8 + 8 * ref.MAX_BUCKET} bytes", DOC)
        self.assertIn(f"the file at most {ref.MAX_KEYS:,} keys", DOC)


if __name__ == "__main__":
    unittest.main()
