#!/usr/bin/env python3
"""check_vita.py --elf ELF --lib LIB [--self SELF] [--forbid PATH ...]: the Vita build's checks
(AGENTS.md; CI's rslib-vita job), on the bridge's staticlib and the driver's linked Vita ELF:

1. imports: the only network libraries the ELF imports are SceNet and SceNetCtl (no SceHttp, no
   SceSsl, no other SceNet*: rustls does TLS and newlib's sockets map onto SceNet);
2. no insecure-http: neither the library nor the ELF holds the marker an insecure-http build has
   (its symbol AFV_RSLIB_INSECURE_HTTP_BUILD, its text, the version line's "+insecure-http");
3. no build path: none of the --forbid paths (the checkout, the work directory, CARGO_HOME,
   RUSTUP_HOME), nor a home directory, appears in the library or the ELF: every path is remapped
   (--remap-path-prefix, -ffile-prefix-map).

Prints one PASS line per check (and the imports, sizes and SHA-256s); exit 1 on any failure.
Uses arm-vita-eabi-readelf from PATH.
"""
import argparse
import hashlib
import subprocess
import sys

NETWORK_PREFIXES = ("SceNet", "SceHttp", "SceSsl", "SceNpWebApi", "SceNpUtility", "SceNpCommon", "SceNpManager")
NETWORK_ALLOWED = {"SceNet", "SceNetCtl"}
INSECURE_MARKERS = (b"AFV_RSLIB_INSECURE_HTTP_BUILD", b"insecure-http build", b"+insecure-http")


def imports(elf):
    out = subprocess.run(["arm-vita-eabi-readelf", "-SW", elf], capture_output=True, text=True, check=True).stdout
    libs = set()
    for line in out.splitlines():
        for prefix in (".vitalink.fstubs.", ".vitalink.vstubs."):
            i = line.find(prefix)
            if i >= 0:
                libs.add(line[i + len(prefix):].split()[0])
    return sorted(libs)


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--elf", required=True)
    ap.add_argument("--lib", required=True)
    ap.add_argument("--self", dest="self_", help="the SELF, for its size and hash")
    ap.add_argument("--forbid", action="append", default=[])
    a = ap.parse_args(argv)
    failed = 0

    def result(ok, msg):
        nonlocal failed
        print(("PASS: " if ok else "FAIL: ") + msg)
        failed += 0 if ok else 1

    libs = imports(a.elf)
    print("imports:", " ".join(libs))
    net = [l for l in libs if l.startswith(NETWORK_PREFIXES)]
    result(bool(libs) and set(net) <= NETWORK_ALLOWED,
           f"the network libraries imported are {', '.join(net) or 'none'} (allowed: SceNet, SceNetCtl)")

    blobs = {p: open(p, "rb").read() for p in (a.lib, a.elf)}
    found = [(p, m.decode()) for p, b in blobs.items() for m in INSECURE_MARKERS if m in b]
    result(not found, "no insecure-http marker in the library or the ELF" + (f": {found}" if found else ""))

    forbid = sorted({f.rstrip("/") for f in a.forbid if f and f.rstrip("/") not in ("", "/tmp")} | {"/home/", "/Users/"})
    hits = [(p, f) for p, b in blobs.items() for f in forbid if f.encode() in b]
    result(not hits, f"no build path in the library or the ELF ({len(forbid)} prefixes checked)" + (f": {hits}" if hits else ""))

    for p in [a.lib, a.elf] + ([a.self_] if a.self_ else []):
        print(f"  {p}: {len(open(p, 'rb').read()):,} B, sha256 {sha(p)}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
