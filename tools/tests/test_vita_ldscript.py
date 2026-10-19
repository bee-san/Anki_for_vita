"""tools/vita_ldscript.py: VitaSDK's default script with one more 64 KiB step before segment 1."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import vita_ldscript  # noqa: E402

SCRIPT = """SECTIONS
{
  .text : { *(.text) }
  . = DATA_SEGMENT_ALIGN (0x10000, 0x10000);
  /* Exception handling  */
  . = ALIGN(0x10000);
  .data : { *(.data) }
}
"""


class LdScript(unittest.TestCase):
    def test_the_room_follows_the_data_segment_s_alignment(self):
        out = vita_ldscript.with_room(SCRIPT).splitlines()
        i = out.index("  . = ALIGN(0x10000);")
        self.assertTrue(out[i + 1].startswith("  . += 0x10000;"))
        self.assertEqual(sum("+= 0x10000" in line for line in out), 1)

    def test_a_script_without_it_is_refused(self):
        with self.assertRaises(SystemExit):
            vita_ldscript.with_room("SECTIONS { .text : { *(.text) } }\n")


if __name__ == "__main__":
    unittest.main()
