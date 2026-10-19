"""tools/check_app_imports.py on synthetic ELF32 files with the import stub sections vita-elf-create
packages: no network library without the engine; SceNet and SceNetCtl, and only they, with it."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import check_app_imports as check  # noqa: E402


def elf(libraries):
    """An ELF32 with a null section, one .vitalink.fstubs.<library> section per library, and .shstrtab."""
    names = [""] + [f".vitalink.fstubs.{lib}" for lib in libraries] + [".shstrtab"]
    strtab, offsets = b"", []
    for n in names:
        offsets.append(len(strtab))
        strtab += n.encode() + b"\0"
    shoff = 52 + len(strtab) + (-(52 + len(strtab)) % 4)
    out = bytearray(shoff + 40 * len(names))
    out[0:8] = b"\x7fELF\x01\x01\x01\0"
    struct.pack_into("<I", out, 0x20, shoff)
    struct.pack_into("<HHH", out, 0x2E, 40, len(names), len(names) - 1)
    out[52:52 + len(strtab)] = strtab
    for i, off in enumerate(offsets):
        kind = 3 if i == len(names) - 1 else 1
        struct.pack_into("<IIIIIIIIII", out, shoff + 40 * i, off, kind, 0, 0, 52 if kind == 3 else 0,
                         len(strtab) if kind == 3 else 0, 0, 0, 1, 0)
    return bytes(out)


class Imports(unittest.TestCase):
    def run_check(self, libs, engine):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "app.elf"
            path.write_bytes(elf(libs))
            return check.main(["--engine", engine, str(path)])

    def test_no_engine_no_network(self):
        base = ["SceLibKernel", "SceGxm", "SceShellSvc", "SceIme"]
        self.assertEqual(self.run_check(base, "none"), 0)
        for lib in ("SceNet", "SceNetCtl", "SceHttp", "SceSsl", "SceNetPs"):
            with self.subTest(lib):
                self.assertEqual(self.run_check(base + [lib], "none"), 1)

    def test_the_rslib_engine_needs_scenet_and_nothing_else(self):
        base = ["SceLibKernel", "SceGxm", "SceNet", "SceNetCtl", "SceLibRng"]
        self.assertEqual(self.run_check(base, "rslib"), 0)
        self.assertEqual(self.run_check(base + ["SceHttp"], "rslib"), 1)
        self.assertEqual(self.run_check(base + ["SceSsl"], "rslib"), 1)
        self.assertEqual(self.run_check(["SceLibKernel", "SceNet"], "rslib"), 1)  # no SceNetCtl: no network start

    def test_a_file_that_is_not_an_elf(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "x"
            path.write_bytes(b"SCE\0" + b"\0" * 100)
            self.assertEqual(check.main(["--engine", "none", str(path)]), 2)


if __name__ == "__main__":
    unittest.main()
