#!/usr/bin/env python3
"""The Vita app's import libraries, and which of them are network libraries.

    check_imports.py ELF [ELF ...]

Reads each linked ELF's import stub sections (.vitalink.fstubs.<library> for functions,
.vitalink.vstubs.<library> for variables, as vita-elf-create packages them: the method of Rubi's
tools/check_offline_imports.py) and prints the libraries. Anki for Vita is the one app that goes
online, and only through SceNet and SceNetCtl: its TLS is BearSSL's in the eboot and its HTTP is
src/core/http.c. Exit status 0 = the network libraries are exactly SceNet and SceNetCtl, 1 = a
forbidden one (SceHttp*, SceSsl*, or any other SceNet* such as SceNetPs or SceNetAdhoc) or a
missing one, 2 = an unreadable ELF.
"""
import struct
import sys

STUBS = (".vitalink.fstubs.", ".vitalink.vstubs.")
NETWORK = ("SceNet", "SceHttp", "SceSsl")
EXPECTED_NETWORK = {"SceNet", "SceNetCtl"}


def section_names(data):
    """The section names of an ELF32 little-endian file."""
    if len(data) < 52:  # the ELF32 header
        raise ValueError(f"{len(data)} B: too short for an ELF32 header")
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise ValueError("not a 32-bit little-endian ELF")
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2E)
    if shentsize < 40 or shstrndx >= shnum or shoff + shnum * shentsize > len(data):
        raise ValueError("bad section header table")

    def header(i):
        return struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize)

    stroff, strsize = header(shstrndx)[4:6]
    if stroff + strsize > len(data):
        raise ValueError("bad section name table")
    strtab = data[stroff:stroff + strsize]
    names = []
    for i in range(shnum):
        name = header(i)[0]
        end = strtab.find(b"\0", name)
        names.append(strtab[name:end if end >= 0 else len(strtab)].decode("ascii", "replace"))
    return names


def imported_libraries(data):
    """{library: set of 'functions'/'variables'}."""
    libs = {}
    for n in section_names(data):
        for p, kind in zip(STUBS, ("functions", "variables")):
            if n.startswith(p):
                libs.setdefault(n[len(p):], set()).add(kind)
    return libs


def main(argv):
    if not argv:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    status = 0
    for path in argv:
        try:
            libs = imported_libraries(open(path, "rb").read())
        except (OSError, ValueError, struct.error) as e:  # struct.error: a header cut short
            print(f"imports: {path}: {e}", file=sys.stderr)
            return 2
        print(f"imports: {path}: {len(libs)} libraries")
        for lib in sorted(libs):
            print(f"  {lib} ({', '.join(sorted(libs[lib]))})")
        network = {lib for lib in libs if lib.startswith(NETWORK)}
        forbidden = sorted(network - EXPECTED_NETWORK)
        missing = sorted(EXPECTED_NETWORK - network)
        print(f"  network libraries: {', '.join(sorted(network)) or 'none'}")
        if forbidden:
            print(f"  FORBIDDEN: {', '.join(forbidden)} (the app's network is SceNet + SceNetCtl only)")
            status = 1
        if missing:
            print(f"  MISSING: {', '.join(missing)} (the sync's transport is not linked)")
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
