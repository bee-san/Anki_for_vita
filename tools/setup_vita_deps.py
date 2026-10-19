#!/usr/bin/env python3
"""The Vita build's pinned VitaSDK packages, into a prefix of their own (never into the SDK).

    tools/setup_vita_deps.py --prefix DIR [--cache DIR]

Downloads each package of PACKAGES from VitaSDK's package releases (or takes it from --cache), checks
its SHA-256 against the pin, and unpacks its include/ and lib/ into DIR (DIR/include, DIR/lib), which
vita/CMakeLists.txt takes as AFV_VITA_DEPS. A package whose bytes changed stops the build: review it
and update the pin first. The pins are Rubi_for_vita's tools/setup_settings_deps.py's
(third_party/README.md), so the app draws with the libvita2d Rubi's app is built with.
"""
import argparse
import hashlib
from pathlib import Path
import shutil
import sys
import tarfile
import time
import urllib.request

PACKAGES = {
    "libvita2d": "f2688386ca15e030450223812c65beea4d1ce930a79b8a99d04f99b55ab1a455",
}
URL = "https://github.com/vitasdk/packages/releases/download/master/{}.tar.xz"


def fetch(name, digest, cache):
    archive = cache / (name + ".tar.xz")
    if not archive.exists() or hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
        tmp = archive.with_suffix(".part")
        for attempt in range(1, 5):  # a download that times out is tried again, later each time
            try:
                with urllib.request.urlopen(URL.format(name), timeout=120) as response, tmp.open("wb") as out:
                    shutil.copyfileobj(response, out)
                break
            except OSError as error:
                if attempt == 4:
                    raise SystemExit(f"setup_vita_deps: {name}: {error}")
                print(f"setup_vita_deps: {name}: {error}; again in {5 * attempt} s", file=sys.stderr)
                time.sleep(5 * attempt)
        tmp.replace(archive)
    got = hashlib.sha256(archive.read_bytes()).hexdigest()
    if got != digest:
        raise SystemExit(f"setup_vita_deps: {name}: SHA-256 {got}, the pin is {digest}: review the package "
                         "and update the pin before using it")
    return archive


def unpack(name, archive, prefix):
    root = prefix.resolve()
    with tarfile.open(archive) as package:
        members = [m for m in package.getmembers() if m.name.startswith(("include/", "lib/")) and m.isfile()]
        if not members:
            raise SystemExit(f"setup_vita_deps: {name}: no include/ or lib/ files in the package")
        for member in members:
            target = (prefix / member.name).resolve()
            if not target.is_relative_to(root):
                raise SystemExit(f"setup_vita_deps: {name}: a path outside the prefix: {member.name}")
            target.parent.mkdir(parents=True, exist_ok=True)
            with package.extractfile(member) as source, target.open("wb") as out:
                shutil.copyfileobj(source, out)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--prefix", type=Path, required=True)
    parser.add_argument("--cache", type=Path)
    args = parser.parse_args(argv)
    cache = args.cache or args.prefix / "cache"
    cache.mkdir(parents=True, exist_ok=True)
    for name, digest in PACKAGES.items():
        unpack(name, fetch(name, digest, cache), args.prefix)
        print(f"{name}: {digest} -> {args.prefix}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
