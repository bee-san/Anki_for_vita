#!/usr/bin/env python3
"""Anki for Vita's import libraries: no network library without the engine; with it (the rslib
engine), SceNet and SceNetCtl only, never SceHttp or SceSsl (the bridge's TLS is its own: rustls with
Mozilla's roots, whole chain and host name checked; AGENTS.md "Security").

    check_app_imports.py --engine none|rslib APP_ELF

Reads the linked ELF's import stub sections (.vitalink.fstubs.<library> and .vitalink.vstubs.<library>,
as vita-elf-create packages them). Exit status 0: the imports are the engine's; 1: they are not;
2: an unreadable ELF or a usage error. Adapted from bee-san/Rubi_for_vita's
tools/check_offline_imports.py (297530c; third_party/README.md).
"""
import argparse
import struct
import sys

STUBS = (".vitalink.fstubs.", ".vitalink.vstubs.")
NETWORK = ("SceNet", "SceHttp", "SceSsl")
ALLOWED = {"none": (), "rslib": ("SceNet", "SceNetCtl")}


def section_names(data):
    """The section names of an ELF32 little-endian file."""
    if len(data) < 52 or data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise ValueError("not a little-endian ELF32")
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2E)
    if shentsize < 40 or shstrndx >= shnum or shoff + shnum * shentsize > len(data):
        raise ValueError("bad section header table")
    headers = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]
    stroff, strsize = headers[shstrndx][4:6]
    if stroff + strsize > len(data):
        raise ValueError("bad section name table")
    names = []
    for h in headers:
        end = data.find(b"\0", stroff + h[0], stroff + strsize)
        names.append(data[stroff + h[0]:end if end >= 0 else stroff + strsize].decode("ascii", "replace"))
    return names


def imported_libraries(data):
    return sorted({n[len(p):] for n in section_names(data) for p in STUBS if n.startswith(p)})


def check(data, engine):
    libs = imported_libraries(data)
    network = [lib for lib in libs if lib.startswith(NETWORK)]
    refused = [lib for lib in network if lib not in ALLOWED[engine]]
    missing = [lib for lib in ALLOWED[engine] if lib not in libs]
    return libs, network, refused, missing


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--engine", choices=sorted(ALLOWED), required=True)
    parser.add_argument("elf")
    args = parser.parse_args(argv)
    try:
        libs, network, refused, missing = check(open(args.elf, "rb").read(), args.engine)
    except (OSError, ValueError, struct.error) as e:
        print(f"app imports: {args.elf}: {e}", file=sys.stderr)
        return 2
    if refused or missing:
        if refused:
            allowed = ", ".join(ALLOWED[args.engine]) or "none"
            print(f"app imports: {args.elf} imports {', '.join(refused)}: with the {args.engine} engine the app "
                  f"may import only {allowed}")
        if missing:
            print(f"app imports: {args.elf} does not import {', '.join(missing)}: the {args.engine} engine needs it")
        return 1
    print(f"app imports: {args.elf}: {len(libs)} import libraries, "
          + (f"network: {', '.join(network)} (the {args.engine} engine's)" if network else "no network library"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
