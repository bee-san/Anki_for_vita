"""tools/repro_vpk.py: one set of files gives one VPK, whatever the time it was packed."""

import os
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import repro_vpk  # noqa: E402

FILES = [("eboot.bin", b"\x7fSCE" + b"\0" * 300, zipfile.ZIP_DEFLATED),
         ("sce_sys/param.sfo", b"\0PSF" + b"x" * 100, zipfile.ZIP_DEFLATED),
         ("sce_sys/icon0.png", b"\x89PNG" + bytes(range(256)), zipfile.ZIP_STORED)]


def pack(path: Path, when):
    with zipfile.ZipFile(path, "w") as z:
        for name, data, method in FILES:
            info = zipfile.ZipInfo(name, date_time=when)
            info.compress_type = method
            info.external_attr = 0o100600 << 16
            z.writestr(info, data)


class ReproVpk(unittest.TestCase):
    def test_two_packings_give_one_vpk(self):
        with tempfile.TemporaryDirectory() as d:
            a, b = Path(d, "a.vpk"), Path(d, "b.vpk")
            pack(a, (2026, 10, 19, 12, 0, 0))
            pack(b, (2027, 1, 2, 3, 4, 6))
            self.assertNotEqual(a.read_bytes(), b.read_bytes())
            with mock.patch.dict(os.environ, {}, clear=False):
                os.environ.pop("SOURCE_DATE_EPOCH", None)
                repro_vpk.main([str(a), str(b)])
            self.assertEqual(a.read_bytes(), b.read_bytes())
            with zipfile.ZipFile(a) as z:
                self.assertEqual([(i.filename, z.read(i), i.compress_type) for i in z.infolist()], FILES)
                self.assertTrue(all(i.date_time == (1980, 1, 1, 0, 0, 0) for i in z.infolist()))
                self.assertTrue(all(i.external_attr >> 16 == 0o100644 for i in z.infolist()))
            self.assertFalse(Path(d, "a.vpk.tmp").exists())

    def test_source_date_epoch(self):
        with tempfile.TemporaryDirectory() as d:
            a = Path(d, "a.vpk")
            pack(a, (2026, 10, 19, 12, 0, 0))
            with mock.patch.dict(os.environ, {"SOURCE_DATE_EPOCH": "1792400001"}):
                repro_vpk.main([str(a)])
            with zipfile.ZipFile(a) as z:
                self.assertEqual(z.infolist()[0].date_time, (2026, 10, 19, 8, 53, 20))


if __name__ == "__main__":
    unittest.main()
