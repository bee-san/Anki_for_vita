#!/usr/bin/env python3
"""Write the Vita build's linker script: VitaSDK's own (arm-vita-eabi-ld's default), with the data
segment one 64 KiB step later.

vita-elf-create appends the module's SCE data (its module info, import stubs and tables) at the end of
segment 0, and the default script starts segment 1 at the next 64 KiB boundary after the text. When
the text ends within a few KiB of a boundary, there is no room and vita-elf-create stops: "Cannot
allocate 3272 bytes for SCE data at end of segment 0; segment 1 overlaps" (the app hit it at 9ca688d
when the text grew). One more 64 KiB step leaves at least 64 KiB, whatever the text's size. The gap is
only addresses: the Vita loads each segment into its own block and relocates it.

    tools/vita_ldscript.py CC OUT
"""

import subprocess
import sys
import tempfile
from pathlib import Path

MARK = "=" * 50
ALIGN = "  . = ALIGN(0x10000);"
ROOM = "  . += 0x10000; /* (tools/vita_ldscript.py: room for vita-elf-create's SCE data after segment 0) */"


def default_script(cc: str) -> str:
    with tempfile.TemporaryDirectory() as d:
        src = Path(d, "a.c")
        src.write_text("int main(void) { return 0; }\n")
        out = subprocess.run([cc, "-Wl,--verbose", str(src), "-o", str(Path(d, "a.elf"))], capture_output=True,
                             text=True, check=True).stdout
    parts = out.split(MARK)
    if len(parts) < 3:
        raise SystemExit("vita_ldscript: no default script in the linker's --verbose output")
    return parts[1].strip("\n") + "\n"


def with_room(script: str) -> str:
    lines = script.splitlines()
    for i, line in enumerate(lines):
        if "DATA_SEGMENT_ALIGN" in line:
            for k in range(i + 1, min(i + 4, len(lines))):
                if lines[k].rstrip() == ALIGN:
                    return "\n".join(lines[:k + 1] + [ROOM] + lines[k + 1:]) + "\n"
            break
    raise SystemExit("vita_ldscript: the default script's data segment line was not found")


def main(argv=None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) != 2:
        raise SystemExit(__doc__)
    Path(argv[1]).write_text(with_room(default_script(argv[0])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
