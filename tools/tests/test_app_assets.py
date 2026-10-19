"""The LiveArea art (tools/make_placeholder_art.py), its check (tools/check_app_assets.py) and the pinned
packages' installer (tools/setup_vita_deps.py): the committed art passes and is what the script
draws; every rule the checker holds refuses a file that breaks it; a VPK's param.sfo names the app."""
import hashlib
import io
from pathlib import Path
import struct
import sys
import tarfile
import tempfile
import unittest
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import check_app_assets as check  # noqa: E402
import make_placeholder_art as art  # noqa: E402
import setup_vita_deps as deps  # noqa: E402

ASSETS = ROOT / "assets"
NAMES = {"sce_sys/icon0.png": "icon0.png", "sce_sys/pic0.png": "pic0.png",
         "sce_sys/livearea/contents/bg.png": "bg.png", "sce_sys/livearea/contents/startup.png": "startup.png"}


def chunks(data):
    at, out = 8, []
    while at < len(data):
        n, = struct.unpack_from(">I", data, at)
        out.append((data[at + 4:at + 8], data[at + 8:at + 8 + n]))
        at += 12 + n
    return out


def decoded(data):
    """The PNG's palette and its rows (filter 0 written by the script, checked)."""
    c = chunks(data)
    width, height = struct.unpack(">II", c[0][1][:8])
    raw = zlib.decompress(b"".join(p for k, p in c if k == b"IDAT"))
    rows = [raw[i * (width + 1):(i + 1) * (width + 1)] for i in range(height)]
    assert all(r[0] == 0 for r in rows)
    return [p for k, p in c if k == b"PLTE"][0], [r[1:] for r in rows]


def rebuilt(data, extra=None, drop=(), replace=None):
    """The PNG with a chunk added before IEND, chunks dropped, or one chunk's payload replaced."""
    out = b"\x89PNG\r\n\x1a\n"
    for kind, payload in chunks(data):
        if kind in drop:
            continue
        if replace and kind == replace[0]:
            payload = replace[1]
        if kind == b"IEND" and extra:
            out += art.chunk(*extra)
        out += art.chunk(kind, payload)
    return out


def psf(values):
    """A param.sfo: string values (key -> value) as vita-mksfoex writes them."""
    keys = sorted(values)
    key_table, data_table, index = b"", b"", b""
    for k in keys:
        v = values[k].encode() + b"\0"
        size = (len(v) + 3) // 4 * 4
        index += struct.pack("<HHIII", len(key_table), 0x0204, len(v), size, len(data_table))
        key_table += k.encode() + b"\0"
        data_table += v + b"\0" * (size - len(v))
    key_table += b"\0" * (-len(key_table) % 4)
    keys_at = 20 + len(index)
    return struct.pack("<4sIIII", b"\0PSF", 0x101, keys_at, keys_at + len(key_table), len(keys)) + index + key_table + data_table


def vpk(sfo, assets=None, licence=True):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        z.writestr("eboot.bin", b"SCE\0")
        z.writestr("sce_sys/param.sfo", sfo)
        if licence:
            z.writestr("LICENSE.txt", (Path(__file__).resolve().parents[2] / "LICENSE").read_bytes())
        for name, file in NAMES.items():
            z.writestr(name, (assets or {}).get(name, (ASSETS / file).read_bytes()))
    return buf.getvalue()


class Art(unittest.TestCase):
    def test_the_committed_art_passes_and_is_the_scripts(self):
        report = check.check(ASSETS)
        self.assertEqual(set(report), set(NAMES))
        with tempfile.TemporaryDirectory() as d:
            art.main(["--out", d])
            for name, file in NAMES.items():
                with self.subTest(file):
                    self.assertEqual(decoded((Path(d) / file).read_bytes()), decoded((ASSETS / file).read_bytes()))
                    self.assertEqual(decoded(art.png(*art.SIZES[file])), decoded((ASSETS / file).read_bytes()))
        self.assertLessEqual(len((ASSETS / "icon0.png").read_bytes()), 32 * 1024)
        self.assertLessEqual(len((ASSETS / "pic0.png").read_bytes()), 600 * 1024)

    def test_the_motif_is_drawn(self):
        palette, rows = decoded((ASSETS / "icon0.png").read_bytes())
        self.assertEqual(len(palette), 3 * len(art.PALETTE))
        used = {p for r in rows for p in r}
        self.assertEqual(used, set(range(len(art.PALETTE))))  # every colour, the card's lines included


class Check(unittest.TestCase):
    def icon(self):
        return (ASSETS / "icon0.png").read_bytes()

    def fails(self, data, pattern, name="sce_sys/icon0.png", size=(128, 128)):
        with self.assertRaisesRegex(ValueError, pattern):
            check.check_png(data, name, size, check.MAX_BYTES.get(name))

    def test_every_rule(self):
        data = self.icon()
        self.fails(b"GIF89a" + data[6:], "invalid PNG signature")
        self.fails(data, "expected 64x64", size=(64, 64))
        self.fails(rebuilt(data, extra=(b"tEXt", b"Software\0paint")), "tEXt chunk")
        self.fails(rebuilt(data, extra=(b"iTXt", b"x\0\0\0\0\0y")), "iTXt chunk")
        self.fails(rebuilt(data, extra=(b"tRNS", b"\xff\x80")), "opaque")
        ihdr = chunks(data)[0][1]
        self.fails(rebuilt(data, replace=(b"IHDR", ihdr[:9] + b"\x02" + ihdr[10:])), "8-bit indexed")
        self.fails(rebuilt(data, replace=(b"IHDR", ihdr[:12] + b"\x01")), "8-bit indexed")
        self.fails(rebuilt(data, drop=(b"PLTE",)), "palette")
        self.fails(rebuilt(data, drop=(b"IDAT",)), "incomplete")
        self.fails(data[:-5], "truncated")
        broken = bytearray(data)
        broken[-9] ^= 1  # IEND's CRC? the last chunk before it: change a byte of the IDAT
        broken[40] ^= 0xFF
        self.fails(bytes(broken), "checksum")
        # icon0 over 32 KiB: a noisy one
        noisy = bytes((i * 7919) % 6 for i in range(128 * 129))
        raw = b"".join(b"\0" + noisy[i * 128:(i + 1) * 128] for i in range(128))
        big = rebuilt(data, replace=(b"IDAT", zlib.compress(raw, 0) * 3))
        self.fails(big, "at most 32768")

    def test_a_vpk_names_the_app(self):
        good = {"TITLE_ID": "ANKV00001", "TITLE": "Anki for Vita", "STITLE": "Anki for Vita", "APP_VER": "00.10"}
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "Anki_for_vita.vpk"
            path.write_bytes(vpk(psf(good)))
            self.assertEqual(set(check.check(path)), set(NAMES))
            for key, value in (("TITLE_ID", "VJOSET001"), ("TITLE", "Rubi"), ("STITLE", "Anki")):
                with self.subTest(key):
                    path.write_bytes(vpk(psf({**good, key: value})))
                    with self.assertRaisesRegex(ValueError, f"{key} is"):
                        check.check(path)
            path.write_bytes(vpk(psf(good), licence=False))
            with self.assertRaisesRegex(ValueError, "LICENSE.txt"):
                check.check(path)
            path.write_bytes(vpk(psf(good), {"sce_sys/pic0.png": (ASSETS / "bg.png").read_bytes()}))
            with self.assertRaisesRegex(ValueError, "expected 960x544"):
                check.check(path)


class Deps(unittest.TestCase):
    def package(self, members):
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w:xz") as t:
            for name, data in members.items():
                info = tarfile.TarInfo(name)
                info.size = len(data)
                t.addfile(info, io.BytesIO(data))
        return buf.getvalue()

    def test_a_pinned_package_unpacks_into_the_prefix_only(self):
        with tempfile.TemporaryDirectory() as d:
            cache, prefix = Path(d) / "cache", Path(d) / "prefix"
            cache.mkdir()
            data = self.package({"include/vita2d.h": b"/* */", "lib/libvita2d.a": b"!<arch>\n", "share/x": b"no"})
            (cache / "libvita2d.tar.xz").write_bytes(data)
            pins = dict(deps.PACKAGES)
            deps.PACKAGES["libvita2d"] = hashlib.sha256(data).hexdigest()
            try:
                self.assertEqual(deps.main(["--prefix", str(prefix), "--cache", str(cache)]), 0)
                self.assertTrue((prefix / "include/vita2d.h").is_file() and (prefix / "lib/libvita2d.a").is_file())
                self.assertFalse((prefix / "share").exists())
                # a path out of the prefix is refused
                evil = self.package({"include/../../evil.h": b"x"})
                (cache / "libvita2d.tar.xz").write_bytes(evil)
                deps.PACKAGES["libvita2d"] = hashlib.sha256(evil).hexdigest()
                with self.assertRaisesRegex(SystemExit, "outside the prefix"):
                    deps.unpack("libvita2d", cache / "libvita2d.tar.xz", prefix)
            finally:
                deps.PACKAGES.clear()
                deps.PACKAGES.update(pins)
            self.assertFalse((Path(d) / "evil.h").exists())

    def test_the_pin_is_rubis(self):
        self.assertEqual(deps.PACKAGES, {"libvita2d": "f2688386ca15e030450223812c65beea4d1ce930a79b8a99d04f99b55ab1a455"})


if __name__ == "__main__":
    unittest.main()
