#!/usr/bin/env python3
"""A reference Anki client (the pinned anki package's own backend, rslib) for Anki for Vita's
tests: it plays "the desktop" against a local, disposable sync server (tests/infra/server.sh).

    refclient.py --col DIR/collection.anki2 [--server URL --user U --password P] COMMAND ...

Commands (one per call; the collection is opened and closed each time):
  new                                   create an empty collection
  import-apkg PATH                      import a package (Rubi's .apkg: the Lapis note type)
  add-basic FRONT BACK [--deck D]       add a Basic note; prints its note id
  add-note NOTETYPE FIELD=VALUE... [--deck D] [--tags T]
                                        add a note of any note type; prints its id
  edit NID FIELD=VALUE...               change fields of a note
  delete NID...                         remove notes
  add-media FILE...                     copy files into the media folder
  rm-media NAME...                      trash media files
  review [--count N] [--ease E]         answer N due/new cards (creates revlog rows)
  force-full                            change the schema (and the collection): the next sync needs a full sync
  sync [--no-media] [--full upload|download]
                                        normal sync (login once; the hkey is cached beside the
                                        collection); exit 3 if a full sync is required and no --full
  full-upload | full-download           one-way full sync (then media)
  media-sync                            media only
  dump                                  JSON: notetypes, decks, notes (fields by name), cards,
                                        revlog/graves counts, media files with SHA-1, col mod/scm/usn
  integrity                             PRAGMA integrity_check of a copy, through Anki's backend

Never pointed at AnkiWeb: --server is required for every network command and must be
http://127.0.0.1 / localhost or an https URL whose host is localhost.
"""
import argparse
import hashlib
import json
import os
import sqlite3
import sys
import time
from urllib.parse import urlparse

from anki.collection import Collection
from anki.sync import SyncAuth  # noqa: F401  (type only)


def die(msg, code=2):
    print(f"refclient: {msg}", file=sys.stderr)
    sys.exit(code)


def check_local(url):
    host = (urlparse(url).hostname or "").lower()
    if host not in ("127.0.0.1", "localhost", "::1") and not host.endswith(".localhost"):
        die(f"refusing non-local server {url!r}: tests never talk to AnkiWeb or any remote server")


def open_col(path):
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    return Collection(path)


def auth_path(col_path):
    return os.path.abspath(col_path) + ".refclient-auth.json"


def get_auth(col, args):
    if not args.server:
        die("--server is required")
    check_local(args.server)
    p = auth_path(args.col)
    if os.path.exists(p):
        a = json.load(open(p))
        if a.get("server") == args.server:
            from anki.sync_pb2 import SyncAuth as PbAuth

            return PbAuth(hkey=a["hkey"], endpoint=a.get("endpoint") or args.server)
    if not (args.user and args.password):
        die("--user and --password are required for the first login")
    auth = col.sync_login(args.user, args.password, args.server)
    auth.endpoint = auth.endpoint or args.server
    with open(p, "w") as f:
        json.dump({"server": args.server, "hkey": auth.hkey, "endpoint": auth.endpoint}, f)
    return auth


def save_endpoint(args, new_endpoint):
    if not new_endpoint:
        return
    p = auth_path(args.col)
    a = json.load(open(p))
    a["endpoint"] = new_endpoint
    json.dump(a, open(p, "w"))


def wait_media(col, timeout=300):
    end = time.time() + timeout
    while time.time() < end:
        st = col.media_sync_status()  # raises if the media sync failed
        if not st.active:
            return
        time.sleep(0.1)
    die("media sync did not finish", 4)


def full_sync(col, args, auth, upload, server_media_usn=None, media=True):
    col.close_for_full_sync()
    try:
        col.full_upload_or_download(auth=auth, server_usn=server_media_usn, upload=upload)
    finally:
        col.reopen(after_full_sync=True)
    if media:
        col.sync_media(auth)
        wait_media(col)


def fields_dict(col, note):
    return {name: note[name] for name in note.keys()}


def cmd_dump(col, args):
    db = col.db
    out = {
        "col": dict(zip(("mod", "scm", "usn"), db.first("select mod, scm, usn from col"))),
        "notetypes": [
            {"id": m["id"], "name": m["name"], "fields": [f["name"] for f in m["flds"]]}
            for m in col.models.all()
        ],
        "decks": [{"id": d["id"], "name": d["name"]} for d in col.decks.all()],
        "notes": [],
        "cards": [],
        "revlog": db.scalar("select count() from revlog"),
        "graves": db.scalar("select count() from graves"),
        "tags": sorted(col.tags.all()),
    }
    for nid in db.list("select id from notes order by id"):
        n = col.get_note(nid)
        out["notes"].append(
            {"id": n.id, "guid": n.guid, "mid": n.mid, "notetype": n.note_type()["name"],
             "fields": fields_dict(col, n), "tags": n.tags, "usn": n.usn, "mod": n.mod}
        )
    for row in db.all("select id, nid, did, ord, type, queue, due, ivl, reps, usn from cards order by id"):
        out["cards"].append(dict(zip(("id", "nid", "did", "ord", "type", "queue", "due", "ivl", "reps", "usn"), row)))
    mdir = col.media.dir()
    media = []
    for name in sorted(os.listdir(mdir)):
        p = os.path.join(mdir, name)
        if os.path.isfile(p):
            media.append({"name": name, "sha1": hashlib.sha1(open(p, "rb").read()).hexdigest(),
                          "size": os.path.getsize(p)})
    out["media"] = media
    json.dump(out, sys.stdout, ensure_ascii=False, indent=1, sort_keys=True)
    print()


def parse_fields(pairs):
    out = {}
    for p in pairs:
        if "=" not in p:
            die(f"field {p!r}: want NAME=VALUE")
        k, v = p.split("=", 1)
        out[k] = v
    return out


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--col", required=True)
    ap.add_argument("--server", default=os.environ.get("ANKI_SYNC_URL"))
    ap.add_argument("--user", default=os.environ.get("ANKI_SYNC_USER"))
    ap.add_argument("--password", default=os.environ.get("ANKI_SYNC_PASS"))
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("new")
    s = sub.add_parser("import-apkg"); s.add_argument("path")
    s = sub.add_parser("add-basic"); s.add_argument("front"); s.add_argument("back"); s.add_argument("--deck")
    s = sub.add_parser("add-note"); s.add_argument("notetype"); s.add_argument("fields", nargs="+")
    s.add_argument("--deck"); s.add_argument("--tags", default="")
    s = sub.add_parser("edit"); s.add_argument("nid", type=int); s.add_argument("fields", nargs="+")
    s = sub.add_parser("delete"); s.add_argument("nids", type=int, nargs="+")
    s = sub.add_parser("add-media"); s.add_argument("files", nargs="+")
    s = sub.add_parser("rm-media"); s.add_argument("names", nargs="+")
    s = sub.add_parser("review"); s.add_argument("--count", type=int, default=1); s.add_argument("--ease", type=int, default=3)
    sub.add_parser("force-full")
    s = sub.add_parser("sync"); s.add_argument("--no-media", action="store_true")
    s.add_argument("--full", choices=("upload", "download"))
    sub.add_parser("full-upload"); sub.add_parser("full-download"); sub.add_parser("media-sync")
    sub.add_parser("dump"); sub.add_parser("integrity")
    args = ap.parse_args(argv)
    if args.server:
        check_local(args.server)  # before anything is opened or written

    if args.cmd == "integrity":
        # Through Anki's own backend, whose SQLite has its "unicase" collation (plain sqlite3 has not),
        # on a copy, so that opening it changes nothing in the collection under test.
        import shutil
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            copy = os.path.join(tmp, "collection.anki2")
            shutil.copyfile(args.col, copy)
            col = Collection(copy)
            try:
                print(col.db.scalar("pragma integrity_check"))
            finally:
                col.close()
        return 0
    if args.cmd == "new" and os.path.exists(args.col):
        die(f"{args.col} exists")
    col = open_col(args.col)
    try:
        if args.cmd == "new":
            print(args.col)
        elif args.cmd == "import-apkg":
            from anki.import_export_pb2 import ImportAnkiPackageOptions, ImportAnkiPackageRequest

            req = ImportAnkiPackageRequest(package_path=os.path.abspath(args.path), options=ImportAnkiPackageOptions())
            out = col.import_anki_package(req)
            print(json.dumps({"new": len(out.log.new), "updated": len(out.log.updated),
                              "duplicate": len(out.log.duplicate)}))
        elif args.cmd in ("add-basic", "add-note"):
            name = "Basic" if args.cmd == "add-basic" else args.notetype
            m = col.models.by_name(name)
            if not m:
                die(f"no note type {name!r}")
            note = col.new_note(m)
            values = {"Front": args.front, "Back": args.back} if args.cmd == "add-basic" else parse_fields(args.fields)
            for k, v in values.items():
                note[k] = v
            if getattr(args, "tags", ""):
                note.tags = args.tags.split()
            did = col.decks.id(args.deck) if args.deck else col.decks.id("Default")
            col.add_note(note, did)
            print(note.id)
        elif args.cmd == "edit":
            note = col.get_note(args.nid)
            for k, v in parse_fields(args.fields).items():
                note[k] = v
            col.update_note(note)
        elif args.cmd == "delete":
            col.remove_notes(args.nids)
        elif args.cmd == "add-media":
            for f in args.files:
                print(col.media.add_file(f))
        elif args.cmd == "rm-media":
            col.media.trash_files(args.names)
        elif args.cmd == "review":
            from anki.scheduler.v3 import CardAnswer

            done = 0
            for _ in range(args.count):
                q = col.sched.get_queued_cards(fetch_limit=1)
                if not q.cards:
                    break
                qc = q.cards[0]
                card = col.get_card(qc.card.id)
                card.start_timer()
                rating = {1: CardAnswer.AGAIN, 2: CardAnswer.HARD, 3: CardAnswer.GOOD, 4: CardAnswer.EASY}[args.ease]
                ans = col.sched.build_answer(card=card, states=qc.states, rating=rating)
                col.sched.answer_card(ans)
                done += 1
            print(done)
        elif args.cmd == "force-full":
            col.mod_schema(check=False)
            # rslib's meta compares the collection's modification time before its schema time
            # (sync/collection/meta.rs), and mod_schema changes only the schema time: change the
            # collection as well, as any real schema change does, so the next sync is a full one
            col.set_config("refclientForceFull", int(time.time() * 1000))
        elif args.cmd == "sync":
            auth = get_auth(col, args)
            out = col.sync_collection(auth, not args.no_media)
            save_endpoint(args, out.new_endpoint)
            req = out.required
            if req in (out.NO_CHANGES, out.NORMAL_SYNC):
                if not args.no_media:
                    wait_media(col)
                print(json.dumps({"required": int(req), "server_message": out.server_message}))
            else:
                if not args.full:
                    print(json.dumps({"required": int(req)}))
                    return 3
                if args.full == "upload" and req == out.FULL_DOWNLOAD or args.full == "download" and req == out.FULL_UPLOAD:
                    die(f"--full {args.full} not allowed: required {int(req)}", 5)
                full_sync(col, args, auth, args.full == "upload", out.server_media_usn, not args.no_media)
                print(json.dumps({"required": int(req), "full": args.full}))
        elif args.cmd in ("full-upload", "full-download"):
            auth = get_auth(col, args)
            full_sync(col, args, auth, args.cmd == "full-upload")
        elif args.cmd == "media-sync":
            auth = get_auth(col, args)
            col.sync_media(auth)
            wait_media(col)
        elif args.cmd == "dump":
            cmd_dump(col, args)
    finally:
        if col.db:
            col.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
