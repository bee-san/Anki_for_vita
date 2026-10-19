#!/usr/bin/env python3
"""compare_dumps.py A.json B.json [--ignore KEY ...]: are two refclient.py dumps the same?

A dump (testinfra/refclient.py `dump`) has the collection's note types, decks, notes (fields by
name, GUID, tags, usn, mod), cards, revlog and graves counts, tags, media (name, SHA-1, size) and
col mod/scm/usn. Prints one line per difference (at most 40) and exits 1 if there is any.
--ignore drops a top-level key or a dotted one (col.mod) from both before comparing.
"""
import json
import sys


def drop(d, key):
    parts = key.split(".")
    for p in parts[:-1]:
        d = d.get(p, {})
    d.pop(parts[-1], None)


def normalized(x):
    """Lists of objects with an id (or a name) in that order: refclient's deck and note type lists
    come in the collection's storage order, which differs between two copies of one collection."""
    if isinstance(x, dict):
        return {k: normalized(v) for k, v in x.items()}
    if isinstance(x, list):
        x = [normalized(v) for v in x]
        for key in ("id", "name"):
            if x and all(isinstance(v, dict) and key in v for v in x):
                return sorted(x, key=lambda v: v[key])
    return x


def diff(a, b, path, out):
    if type(a) is not type(b):
        out.append(f"{path}: {a!r} != {b!r}")
    elif isinstance(a, dict):
        for k in sorted(set(a) | set(b)):
            if k not in a or k not in b:
                out.append(f"{path}.{k}: only in {'B' if k not in a else 'A'}")
            else:
                diff(a[k], b[k], f"{path}.{k}", out)
    elif isinstance(a, list):
        if len(a) != len(b):
            out.append(f"{path}: {len(a)} items != {len(b)} items")
        for i, (x, y) in enumerate(zip(a, b)):
            diff(x, y, f"{path}[{i}]", out)
    elif a != b:
        out.append(f"{path}: {a!r} != {b!r}")


def main(argv):
    ignore = []
    files = []
    it = iter(argv)
    for x in it:
        if x == "--ignore":
            ignore.append(next(it))
        else:
            files.append(x)
    if len(files) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    a, b = (json.load(open(f)) for f in files)
    for k in ignore:
        drop(a, k)
        drop(b, k)
    a, b = normalized(a), normalized(b)
    out = []
    diff(a, b, "dump", out)
    for line in out[:40]:
        print(line)
    if len(out) > 40:
        print(f"... {len(out) - 40} more")
    summary = (f"{len(a.get('notes', []))} notes, {len(a.get('cards', []))} cards, revlog {a.get('revlog')}, "
               f"{len(a.get('media', []))} media files")
    print(("EQUAL: " if not out else f"DIFFERENT ({len(out)}): ") + summary)
    return 1 if out else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
