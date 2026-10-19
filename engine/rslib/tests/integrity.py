#!/usr/bin/env python3
"""integrity.py COLLECTION: PRAGMA integrity_check of a collection, through the pinned anki
package (its connection has Anki's unicase collation, which plain sqlite3 lacks). Run it on a
copy: opening a collection with Anki may change it. Prints "ok" or SQLite's report."""
import sys

from anki.collection import Collection

col = Collection(sys.argv[1])
try:
    print(col.db.scalar("pragma integrity_check"))
finally:
    col.close()
