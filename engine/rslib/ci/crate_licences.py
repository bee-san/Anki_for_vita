#!/usr/bin/env python3
"""crate_licences.py LOCK < TREE > TSV: the crates a build links, with their licences and what pins
them, for third_party/README.md (engine/rslib/build.sh licences writes engine/rslib/licences-vita.tsv).

TREE is `cargo tree -p afv_rslib --target armv7-sony-vita-newlibeabihf -e normal,no-proc-macro
--prefix none --format '{p}|{l}'`: every crate the Vita build compiles into the library (build
scripts and proc-macros, which only run at build time, are left out). LOCK is engine/rslib/Cargo.lock:
each crates.io crate's SHA-256, each git crate's commit.
"""
import re
import sys


def main(argv):
    lock = open(argv[0]).read()
    pins = {}
    for block in lock.split("[[package]]")[1:]:
        f = dict(re.findall(r'^(name|version|source|checksum) = "([^"]*)"', block, re.M))
        if "name" in f:
            pins[(f["name"], f["version"])] = (f.get("source", ""), f.get("checksum", ""))
    rows = {}
    for line in sys.stdin:
        line = re.sub(r"\x1b\[[0-9;]*m", "", line).replace(" (*)", "").strip()
        if not line or "|" not in line:
            continue
        p, lic = line.split("|", 1)
        p = p.replace(" (*)", "").strip()
        m = re.match(r"^(\S+) v(\S+)(?: \((.*)\))?$", p)
        if not m:
            continue
        name, ver, where = m.groups()
        source, checksum = pins.get((name, ver), ("", ""))
        if checksum:
            pin = f"crates.io, Cargo.lock sha256 {checksum}"
        elif source.startswith("git+"):
            pin = f"git {source[4:]}"
        elif name == "ring":
            pin = "the ring 0.17.14 crate (sha256 a4689e6c2294d81e88dc6261c768b63bc4fcdb852be6d1352498b114f61383b7, build.sh) with engine/rslib/patches/ring-0.17.14.patch"
        elif name == "afv_rslib":
            pin = "this repository: engine/rslib/bridge"
        elif where and "/anki/" in where:
            pin = "Anki 26.09.3 (commit 29bb700b951e3f0c0cb69b77c0180fc1fe33e6ba): " + where.split("/anki/", 1)[1]
        else:
            pin = where or "?"
        rows[(name, ver)] = (lic.strip() or "(none given)", pin)
    print("# The crates the bridge's Vita build links (engine/rslib/build.sh licences: cargo tree -p afv_rslib")
    print("# --target armv7-sony-vita-newlibeabihf -e normal,no-proc-macro). Columns: crate, version, licence")
    print("# (its Cargo.toml), what pins it.")
    for (n, v), (l, s) in sorted(rows.items()):
        print(f"{n}\t{v}\t{l}\t{s}")
    print(f"{len(rows)} crates", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
