#!/usr/bin/env python3
"""The Vita app's sizes per component, from its linker map (after --gc-sections).

    vita_sizes.py [--build NAME=DIR ...] [--json PATH]

Each DIR is a vita/CMakeLists.txt build tree holding anki_for_vita (the linked ELF, before
vita-elf-create), anki_for_vita.map (-Wl,-Map), eboot.bin and anki_for_vita.vpk. The map's input
sections (what the linker kept) are summed by input file into components: SQLite (sqlite3.c),
BearSSL (third_party/bearssl), zstd, the TLS roots (src/core/tls_roots.c), the engine (the other
src/core files), the Vita platform (src/vita) and libc/other (newlib, libgcc, crt, the import
stubs, the linker's padding: whatever the named ones leave of each section's size). Kinds follow
`size`: text = allocated read-only (code + rodata, rodata also given alone), data = allocated
writable with contents, bss = allocated without contents. The ELF's section and program headers
are read here directly (what `arm-vita-eabi-readelf -S -l` prints).

The numbers go to PATH as JSON ({"O2": {...}, "Os": {...}}) and a markdown table to stdout.
"""
import argparse
import json
import os
import re
import struct
import sys

ELF_NAME = "anki_for_vita"
DEFAULT_JSON = "/local/home/skerraut/herd-vita-ocr/shared/artifacts/anki-sync-c/vita_sizes.json"
COMPONENTS = ("sqlite", "bearssl", "zstd", "tls_roots", "engine", "vita", "libc_other")
LABELS = {
    "sqlite": "SQLite (sqlite3.c)",
    "bearssl": "BearSSL (third_party/bearssl)",
    "zstd": "zstd (decompressor)",
    "tls_roots": "TLS roots (src/core/tls_roots.c)",
    "engine": "engine (src/core, other files)",
    "vita": "Vita platform (src/vita)",
    "libc_other": "libc/other (newlib, libgcc, crt, stubs, padding)",
}
SHT_NOBITS = 8
SHF_WRITE, SHF_ALLOC, SHF_EXECINSTR = 1, 2, 4
PT_NAMES = {0: "NULL", 1: "LOAD", 2: "DYNAMIC", 3: "INTERP", 4: "NOTE", 6: "PHDR", 7: "TLS",
            0x70000001: "ARM_EXIDX", 0x6474E551: "GNU_STACK", 0x60000000: "SCE_RELA"}


def component(path):
    p = path.replace("\\", "/")
    if "libafv_sqlite.a" in p or p.endswith("/sqlite3.c.obj"):
        return "sqlite"
    if "libafv_bearssl_tls.a" in p or "/third_party/bearssl/" in p:
        return "bearssl"
    if "libafv_zstd.a" in p or "/vjo_zstd-src/" in p or "/afv_zstd-src/" in p:
        return "zstd"
    if p.endswith("/src/core/tls_roots.c.obj"):
        return "tls_roots"
    if "/src/core/" in p:
        return "engine"
    if "/src/vita/" in p:
        return "vita"
    return "libc_other"


def read_elf(path):
    """Section headers {name: (type, flags, size)} and program headers of an ELF32 LE file."""
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise ValueError(f"{path}: not a 32-bit little-endian ELF")
    phoff, shoff = struct.unpack_from("<II", data, 0x1C)
    phentsize, phnum, shentsize, shnum, shstrndx = struct.unpack_from("<HHHHH", data, 0x2A)
    sh = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]
    stroff = sh[shstrndx][4]
    sections = {}
    for name, typ, flags, _addr, _off, size, *_ in sh:
        end = data.index(b"\0", stroff + name)
        sections[data[stroff + name:end].decode()] = (typ, flags, size)
    segments = []
    for i in range(phnum):
        typ, off, vaddr, _paddr, filesz, memsz, flags, align = struct.unpack_from("<IIIIIIII", data, phoff + i * phentsize)
        segments.append({
            "type": PT_NAMES.get(typ, hex(typ)), "offset": off, "vaddr": vaddr, "filesz": filesz, "memsz": memsz,
            "flags": ("R" if flags & 4 else "") + ("W" if flags & 2 else "") + ("E" if flags & 1 else ""),
            "align": align})
    return sections, segments


def kind_of(typ, flags):
    if not flags & SHF_ALLOC:
        return None
    if typ == SHT_NOBITS:
        return "bss"
    if flags & SHF_WRITE:
        return "data"
    return "code" if flags & SHF_EXECINSTR else "rodata"


NUM = r"0x[0-9a-fA-F]+"
RE_OUT = re.compile(rf"^(\S+)(?:\s+({NUM})\s+({NUM}))?\s*$")
RE_IN = re.compile(rf"^ (\S+)(?:\s+({NUM})\s+({NUM})\s+(\S.*))?$")
RE_CONT = re.compile(rf"^\s+({NUM})\s+({NUM})\s+(\S.*)$")
RE_BEFORE = re.compile(rf"^\s+({NUM}) \(size before relaxing\)$")


def map_inputs(map_path):
    """(output section, input file, size) of every input section the linker kept.

    Merged sections (SHF_MERGE: the compilers' .rodata.*.str1.* strings) are listed with their
    size before merging under a "(size before relaxing)" line, and the map puts the whole merged
    blob on the first contributor (crt0.o) and 0 on the rest. Their merged size is shared out in
    proportion to each input's size before merging: exact in total, approximate per input (a
    string two files share is counted in both proportions)."""
    lines = open(map_path, encoding="utf-8", errors="replace").read().splitlines()
    try:
        start = lines.index("Linker script and memory map")
    except ValueError:
        raise ValueError(f"{map_path}: no 'Linker script and memory map' part")
    out, pending, kept = None, None, []
    for line in lines[start + 1:]:
        if not line.strip():
            pending = None
            continue
        if line[0] not in " \t":
            m = RE_OUT.match(line)
            out = m.group(1) if m else None
            pending = None
            continue
        m = RE_BEFORE.match(line)
        if m:
            if kept:
                kept[-1][3] = int(m.group(1), 16)
            continue
        if pending is not None:
            m = RE_CONT.match(line)
            if m:
                kept.append([out, m.group(3).strip(), int(m.group(2), 16), None])
            pending = None
            continue
        m = RE_IN.match(line)
        if not m or m.group(1).startswith("*") or m.group(1) in ("LOAD", "START", "END"):
            continue  # an input pattern, *fill*, or a script line
        if m.group(2) is None:
            pending = m.group(1)  # the name was too long: address, size and file on the next line
        else:
            kept.append([out, m.group(4).strip(), int(m.group(3), 16), None])
    merged = {}
    for e in kept:
        if e[3] is not None:
            t = merged.setdefault(e[0], [0, 0])
            t[0] += e[2]  # after merging (all on the first)
            t[1] += e[3]  # before
    result = []
    for out, path, size, before in kept:
        if before is not None and merged[out][1]:
            size = merged[out][0] * before / merged[out][1]
        result.append((out, path, size))
    return result


def measure(build_dir):
    elf = os.path.join(build_dir, ELF_NAME)
    sections, segments = read_elf(elf)
    kinds = {}
    totals = {"code": 0, "rodata": 0, "data": 0, "bss": 0}
    for name, (typ, flags, size) in sections.items():
        k = kind_of(typ, flags)
        if k:
            kinds[name] = k
            totals[k] += size
    comp = {c: {"code": 0, "rodata": 0, "data": 0, "bss": 0} for c in COMPONENTS}
    engine_files = {}
    for out, path, size in map_inputs(os.path.join(build_dir, ELF_NAME + ".map")):
        k = kinds.get(out)
        if not k or not size:
            continue
        c = component(path)
        if c == "libc_other":
            continue  # computed below as the rest
        comp[c][k] += size
        if c in ("engine", "vita", "tls_roots"):
            f = os.path.basename(path).replace(".obj", "")
            engine_files.setdefault(f, {"text": 0, "data": 0, "bss": 0})
            engine_files[f]["text" if k in ("code", "rodata") else k] += size
    for k in totals:
        named = sum(comp[c][k] for c in COMPONENTS if c != "libc_other")
        if named > totals[k] + 1:
            raise ValueError(f"{build_dir}: {k}: the map's inputs ({named}) exceed the ELF's sections ({totals[k]})")
        comp["libc_other"][k] = totals[k] - named
    for c in COMPONENTS:
        for k in comp[c]:
            comp[c][k] = int(round(comp[c][k]))
    for f in engine_files.values():
        for k in f:
            f[k] = int(round(f[k]))
    result = {"components": {}, "totals": {}, "files": {}, "segments": segments, "sections": {}}
    for c in COMPONENTS:
        v = comp[c]
        result["components"][c] = {"text": v["code"] + v["rodata"], "rodata": v["rodata"], "data": v["data"], "bss": v["bss"]}
    result["totals"] = {"text": totals["code"] + totals["rodata"], "rodata": totals["rodata"], "data": totals["data"],
                        "bss": totals["bss"]}
    result["files"] = dict(sorted(engine_files.items()))
    result["sections"] = {n: {"kind": kinds[n], "size": sections[n][2]} for n in sorted(kinds) if sections[n][2]}
    for f in ("eboot.bin", ELF_NAME + ".vpk", ELF_NAME + ".velf", ELF_NAME):
        p = os.path.join(build_dir, f)
        result[f.replace(ELF_NAME, "elf").replace(".", "_") + "_bytes"] = os.path.getsize(p) if os.path.exists(p) else None
    return result


def table(results):
    names = list(results)
    out = ["| | " + " | ".join(f"{n} text | {n} data | {n} bss" for n in names) + " |",
           "| --- | " + " | ".join("---: | ---: | ---:" for _ in names) + " |"]
    for c in COMPONENTS + ("total",):
        row = [LABELS.get(c, "**total**")]
        for n in names:
            v = results[n]["totals"] if c == "total" else results[n]["components"][c]
            row += [f"{v['text']:,}", f"{v['data']:,}", f"{v['bss']:,}"]
        out.append("| " + " | ".join(row) + " |")
    out.append("")
    out.append("| file | " + " | ".join(names) + " |")
    out.append("| --- | " + " | ".join("---:" for _ in names) + " |")
    for key, label in (("eboot_bin_bytes", "eboot.bin"), ("elf_vpk_bytes", "anki_for_vita.vpk"),
                       ("elf_velf_bytes", "anki_for_vita.velf"), ("elf_bytes", "linked ELF")):
        out.append(f"| {label} | " + " | ".join(f"{results[n][key]:,}" if results[n][key] is not None else "-"
                                              for n in names) + " |")
    out.append("")
    for n in names:
        out.append(f"Segments ({n}):")
        out.append("")
        out.append("| type | offset | vaddr | filesz | memsz | flags | align |")
        out.append("| --- | ---: | ---: | ---: | ---: | --- | ---: |")
        for s in results[n]["segments"]:
            out.append(f"| {s['type']} | 0x{s['offset']:x} | 0x{s['vaddr']:08x} | {s['filesz']:,} | {s['memsz']:,} | "
                       f"{s['flags']} | 0x{s['align']:x} |")
        out.append("")
    return "\n".join(out)


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--build", action="append", metavar="NAME=DIR",
                    help="a build tree (default: O2= and Os= under .../anki-sync-c/afv-vita)")
    ap.add_argument("--json", default=DEFAULT_JSON)
    args = ap.parse_args(argv)
    builds = args.build or [f"{o}={os.path.join(os.path.dirname(DEFAULT_JSON), 'afv-vita', o)}" for o in ("O2", "Os")]
    results = {}
    for b in builds:
        name, _, d = b.partition("=")
        if not d:
            ap.error(f"--build {b}: NAME=DIR")
        try:
            results[name] = measure(d)
        except (OSError, ValueError, struct.error) as e:
            print(f"vita_sizes: {e}", file=sys.stderr)
            return 2
    with open(args.json, "w") as f:
        json.dump(results, f, indent=1)
        f.write("\n")
    print(table(results))
    print(f"\n(JSON: {args.json})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
