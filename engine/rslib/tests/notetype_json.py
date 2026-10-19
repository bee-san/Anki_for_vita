#!/usr/bin/env python3
"""notetype_json.py OUT.json [--name N] [--id ID] [--fields A,B,...] [--qfmt Q] [--pad BYTES]:
a note type definition in Anki's schema-11 JSON (NotetypeSchema11: the form an .apkg's col.models
and the file interface's inbox/<client>/notetypes/*.json hold), made by the pinned anki package
(run it with ANKI_PYTHON) from its stock Basic note type in a scratch collection, as a client that
exports one would. engine/rslib/tests/host_correctness.sh hands it to rsl_notetype_add_schema11.

--fields   the field names, in order (default Word,Reading,Meaning); "" gives none (rslib refuses it)
--qfmt     the card's front template (default {{FIRST FIELD}}); one naming no field is refused
--pad      append that many spaces after the JSON (for the size limit's test)
"""
import argparse
import json
import os
import tempfile

from anki.collection import Collection


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--name", default="AFV Vocab")
    ap.add_argument("--id", type=int, default=0)
    ap.add_argument("--fields", default="Word,Reading,Meaning")
    ap.add_argument("--qfmt")
    ap.add_argument("--pad", type=int, default=0)
    a = ap.parse_args()
    names = [f for f in a.fields.split(",") if f]
    with tempfile.TemporaryDirectory() as tmp:
        col = Collection(os.path.join(tmp, "collection.anki2"))
        try:
            nt = json.loads(json.dumps(col.models.by_name("Basic")))
        finally:
            col.close()
    field = nt["flds"][0]
    tmpl = nt["tmpls"][0]
    nt["flds"] = []
    for i, n in enumerate(names):
        f = dict(field, name=n, ord=i)
        f.pop("id", None)  # rslib gives the fields their own ids
        f.pop("tag", None)
        nt["flds"].append(f)
    t = dict(tmpl, name="Card 1", ord=0)
    t.pop("id", None)
    t["qfmt"] = a.qfmt if a.qfmt is not None else ("{{%s}}" % names[0] if names else "")
    t["afmt"] = "{{FrontSide}}<hr id=answer>" + "<br>".join("{{%s}}" % n for n in names[1:])
    nt["tmpls"] = [t]
    nt["name"] = a.name
    nt["id"] = a.id
    nt["sortf"] = 0
    nt["usn"] = 0
    nt["req"] = [[0, "any", [0]]]
    with open(a.out, "w", encoding="utf-8") as f:
        f.write(json.dumps(nt, ensure_ascii=False))
        f.write(" " * a.pad)
    print(os.path.getsize(a.out))


if __name__ == "__main__":
    main()
