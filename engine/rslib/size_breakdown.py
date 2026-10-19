#!/usr/bin/env python3
"""size_breakdown.py ELF [NM]: the linked ELF's code and read-only data by origin (approximate).
   size_breakdown.py --imports ELF [NM]: the Sce* import libraries of a linked Vita ELF.

Reads `NM -S --size-sort -C ELF` (default arm-vita-eabi-nm) and attributes each sized symbol to a
crate or C library by its demangled name: the first path segment of a Rust path (generic code
monomorphised for a type counts under the crate that defines the function), C prefixes for
SQLite (sqlite3*), zstd (ZSTD_*, HUF_*, FSE_*...), ring's C and assembly (ring_core_*), newlib
and the C driver. Anonymous read-only data (string literals, tables without a symbol) is
reported as one line. Sizes are bytes in the ELF's sections, not a measurement of RAM use.
"""
import collections
import re
import subprocess
import sys

C_PREFIXES = [
    (re.compile(r"^(sqlite3|sqlite|afv_sqlite|unix|pcache|btree|vdbe|fts|rtree|json)"), "sqlite (C)"),
    (re.compile(r"^(ZSTD|ZSTDv|HUF_|FSE_|HIST_|POOL_|ZDICT|COVER|ZSTDMT|divsufsort|XXH|ERR_getErrorString)"), "zstd (C)"),
    (re.compile(r"^ring_core_"), "ring (C/asm)"),
    (re.compile(r"^rsl_"), "afv_rslib"),
    (re.compile(r"^(run_driver|main|net_start|on_progress|mem_|die_ctx|load_hkey|save_hkey|read_file|afv_backend_probe)"), "driver / probe (C)"),
]


def origin(name, typ):
    n = name
    if n.startswith("_ZN") or n.startswith("_R"):
        return "rust (mangled)"
    for rx, label in C_PREFIXES:
        if rx.match(n):
            return label
    # demangled Rust: strip leading generics/qualifiers
    m = re.match(r"^[<&\s(*]*(?:dyn |impl |mut |const )*([A-Za-z_][A-Za-z0-9_]*)::", n)
    if m:
        crate = m.group(1)
        return {"core": "rust core", "alloc": "rust alloc", "std": "rust std"}.get(crate, crate)
    if "::" in n:
        return "rust (other)"
    return "C runtime / other"


def imports(elf, nm):
    """The Sce* libraries a linked Vita ELF imports: its .vitalink.fstubs.<lib> and
    .vitalink.vstubs.<lib> sections, as vita-elf-create packages them."""
    readelf = nm.replace("nm", "readelf")
    out = subprocess.run([readelf, "-SW", elf], capture_output=True, text=True, check=True).stdout
    libs = set()
    for line in out.splitlines():
        for prefix in (".vitalink.fstubs.", ".vitalink.vstubs."):
            i = line.find(prefix)
            if i >= 0:
                libs.add(line[i + len(prefix):].split()[0])
    return sorted(libs)


def main(argv):
    if not argv:
        print(__doc__, file=sys.stderr)
        return 2
    if argv[0] == "--imports":
        libs = imports(argv[1], argv[2] if len(argv) > 2 else "arm-vita-eabi-nm")
        net = [l for l in libs if l.startswith(("SceNet", "SceHttp", "SceSsl"))]
        print("imports:", " ".join(libs))
        print("network libraries:", " ".join(net) if net else "none")
        return 0
    elf = argv[0]
    nm = argv[1] if len(argv) > 1 else "arm-vita-eabi-nm"
    out = subprocess.run([nm, "-S", "--size-sort", "-C", elf], capture_output=True, text=True, check=True).stdout
    code = collections.Counter()
    ro = collections.Counter()
    for line in out.splitlines():
        parts = line.split(" ", 3)
        if len(parts) < 4:
            continue
        size = int(parts[1], 16)
        typ = parts[2]
        name = parts[3]
        o = origin(name, typ)
        if typ in "tTwW":
            code[o] += size
        elif typ in "rR":
            ro[o] += size
    sec = subprocess.run([nm.replace("nm", "size"), "-A", elf], capture_output=True, text=True, check=True).stdout
    secs = {l.split()[0]: int(l.split()[1]) for l in sec.splitlines()[2:] if len(l.split()) >= 2 and l.split()[1].isdigit()}
    total_text = secs.get(".text", 0)
    total_ro = secs.get(".rodata", 0)
    print(f"{elf}: .text {total_text:,} B, .rodata {total_ro:,} B, .ARM.exidx {secs.get('.ARM.exidx', 0):,} B")
    print(f"{'origin':28} {'code B':>12} {'named rodata B':>15}")
    keys = sorted(set(code) | set(ro), key=lambda k: -(code[k] + ro[k]))
    for k in keys:
        print(f"{k:28} {code[k]:>12,} {ro[k]:>15,}")
    print(f"{'(sum of sized symbols)':28} {sum(code.values()):>12,} {sum(ro.values()):>15,}")
    print(f"{'(rodata without a symbol)':28} {'':>12} {total_ro - sum(ro.values()):>15,}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
