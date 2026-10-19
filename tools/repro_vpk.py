#!/usr/bin/env python3
"""Rewrite a VPK (a zip) in place so that the same files give the same bytes (audit-afv-deep N7).

vita-pack-vpk stamps each entry with the time it ran, so two builds of one commit gave different
VPKs from byte-identical eboots. This keeps every entry's name, order and contents, and fixes the rest:
- the time: SOURCE_DATE_EPOCH (seconds UTC) when it is set, else 1980-01-01 00:00:00 (zip's first day);
- the attributes: a regular file, mode 0644, made on Unix;
- the compression: deflate at level 9 for a deflated entry, a stored one stays stored; no extra fields,
  no comment.
The Vita's installer (VitaShell, the package installer) reads entries by name and does not use times."""

import argparse
import os
import sys
import time
import zipfile
from pathlib import Path


def fixed_time():
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if not epoch:
        return (1980, 1, 1, 0, 0, 0)
    t = time.gmtime(int(epoch))
    return (max(t.tm_year, 1980), t.tm_mon, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec - t.tm_sec % 2)


def rewrite(vpk: Path) -> None:
    when = fixed_time()
    tmp = vpk.with_name(vpk.name + ".tmp")
    with zipfile.ZipFile(vpk) as src, zipfile.ZipFile(tmp, "w") as out:
        for info in src.infolist():
            data = src.read(info)
            entry = zipfile.ZipInfo(info.filename, date_time=when)
            entry.create_system = 3
            entry.external_attr = ((0o040755 if info.is_dir() else 0o100644) << 16) | (0x10 if info.is_dir() else 0)
            entry.compress_type = zipfile.ZIP_STORED if info.compress_type == zipfile.ZIP_STORED else zipfile.ZIP_DEFLATED
            out.writestr(entry, data, compresslevel=9 if entry.compress_type == zipfile.ZIP_DEFLATED else None)
    os.replace(tmp, vpk)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("vpk", type=Path, nargs="+")
    args = parser.parse_args(argv)
    for vpk in args.vpk:
        rewrite(vpk)
        print(f"repro_vpk: {vpk}: {vpk.stat().st_size} B")
    return 0


if __name__ == "__main__":
    sys.exit(main())
