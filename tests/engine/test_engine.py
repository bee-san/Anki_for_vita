#!/usr/bin/env python3
"""tests/engine/test_engine.py: the engine (src/core/engine.h) at its interfaces, through the host CLI
afv-sync, against a disposable local sync server (tests/infra/server.sh) with refclient.py as the
desktop. Never AnkiWeb. Runs where server.sh runs (a CI job's container: ci/jobs/engine-host.sh).

    AFV_SYNC=build/afv-sync python3 tests/engine/test_engine.py [--seed N]

Covers docs/interface.md and docs/engine.md:
  - sign-in (a wrong password stores nothing), a refused host key signs out, sign-out;
  - a new Vita: the inbox waits while the collection is empty; FULL_REQUIRED with upload_ok 0 and
    download_ok 1; the full download, then the inbox, then a normal sync that sends it;
  - two clients' notes: a note type by name, by a definition file (a new note type), fields by name,
    a deck made, tags, a GUID given or derived, media (one file named by two clients), duplicate_check
    against the collection and within the run, and every rejection, hostile names among them;
  - the desktop's dump has exactly the right notes, fields, note type and media;
  - outbox results (synced only after the server has the note), inbox files removed only when final,
    names that break the rules left alone; status.json and interface.json;
  - a full download re-adds notes the server never got;
  - a sync interrupted at every request (tlsproxy --drop-after-requests N, N = 1, 2, ... until one
    completes) and SIGKILLs of the CLI at random times converge, with no note twice;
  - no password, host key or user name in any log, outbox or status file (nor a field or media name).
"""
import hashlib
import json
import os
import random
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unicodedata

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SERVER = os.path.join(REPO, "tests", "infra", "server.sh")
AFV_SYNC = os.environ.get("AFV_SYNC", os.path.join(REPO, "build", "afv-sync"))
NAME = "engine%d" % os.getpid()

checks = 0
failures = []


def check(cond, what):
    global checks
    checks += 1
    if cond:
        print("PASS", what, flush=True)
    else:
        failures.append(what)
        print("FAIL", what, flush=True)
    return cond


def run(args, env=None, timeout=600, ok=(0,)):
    p = subprocess.run(args, env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
    if p.returncode not in ok:
        sys.stderr.write(p.stderr.decode(errors="replace")[-4000:])
        raise RuntimeError("%s: exit %d" % (" ".join(args[:4]), p.returncode))
    return p


# ---------------- the server and the desktop ----------------

class Server:
    def __init__(self):
        out = run(["bash", SERVER, "start", NAME], timeout=300).stdout.decode()
        self.env = {}
        for line in out.splitlines():
            m = re.match(r"^(?:export )?(ANKI_SYNC_[A-Z_]+)=(.*)$", line.strip())
            if m:
                self.env[m.group(1)] = m.group(2).strip("'\"")
        for k in ("ANKI_SYNC_URL", "ANKI_SYNC_USER", "ANKI_SYNC_PASS", "ANKI_SYNC_TLS_URL", "ANKI_SYNC_CA"):
            if k not in self.env:
                raise RuntimeError("server.sh start gave no " + k)
        self.user, self.password = self.env["ANKI_SYNC_USER"], self.env["ANKI_SYNC_PASS"]

    def tls(self, *opts):
        run(["bash", SERVER, "tls", NAME, "good"] + list(opts), timeout=120)

    def tls_cert(self, cert, *opts):
        run(["bash", SERVER, "tls", NAME, cert] + list(opts), timeout=120)

    def log(self):
        return run(["bash", SERVER, "log", NAME]).stdout.decode()

    def ref(self, col, *args, ok=(0,)):
        return run(["bash", SERVER, "ref", NAME, "--col", col] + list(args), timeout=600, ok=ok).stdout.decode()

    def stop(self):
        subprocess.run(["bash", SERVER, "stop", NAME], stdin=subprocess.DEVNULL, capture_output=True)


# ---------------- the Vita (afv-sync) ----------------

class Vita:
    def __init__(self, srv, root):
        self.srv, self.root = srv, root
        os.makedirs(os.path.join(root, "private"), exist_ok=True)
        shutil.copy(srv.env["ANKI_SYNC_CA"], os.path.join(root, "private", "extra_roots.pem"))

    def cli(self, *args, password=None, ok=(0, 1, 3), timeout=600):
        env = dict(os.environ)
        env.pop("ANKI_SYNC_PASS", None)
        if password is not None:
            env["ANKI_SYNC_PASS"] = password
        env.setdefault("ASAN_OPTIONS", "detect_leaks=1:abort_on_error=0")
        p = run([AFV_SYNC, "--root", self.root] + list(args), env=env, ok=ok, timeout=timeout)
        out = p.stdout.decode().strip().splitlines()
        res = json.loads(out[0]) if out else {}
        res["exit"] = p.returncode
        return res

    def roots_sha(self):
        return hashlib.sha256(open(self.path("private", "extra_roots.pem"), "rb").read()).hexdigest()

    def sign_in(self, password=None, trust=True):
        """Sign in; trust: the test CA in private/extra_roots.pem confirmed for this server (its SHA-256
        pinned, as the Account screen does after showing it)."""
        extra = ["--trust-roots", self.roots_sha()] if trust else []
        return self.cli("sign-in", "--server", self.srv.env["ANKI_SYNC_TLS_URL"], "--user", self.srv.user, *extra,
                        password=self.srv.password if password is None else password)

    def sync(self, *opts):
        return self.cli("sync", *opts)

    def path(self, *p):
        return os.path.join(self.root, *p)

    def inbox(self, client, nid, note=None, raw=None):
        d = self.path("inbox", client)
        os.makedirs(d, exist_ok=True)
        if note is not None:
            note = dict(note)
            note.setdefault("v", 1)
            note.setdefault("id", nid)
            note.setdefault("created", int(time.time()) - 60)
            note.setdefault("deck", "Vita::Mined")
            raw = json.dumps(note, ensure_ascii=False).encode()
        with open(os.path.join(d, nid + ".json"), "wb") as f:
            f.write(raw)

    def media(self, client, name, data, sub="media"):
        d = self.path("inbox", client, sub)
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, name), "wb") as f:
            f.write(data)

    def result(self, client, nid):
        p = self.path("outbox", client, nid + ".json")
        for q in (p, p + ".old"):
            if os.path.exists(q):
                with open(q, "rb") as f:
                    return json.loads(f.read().decode())
        return None

    def has_inbox(self, client, rel):
        return os.path.exists(self.path("inbox", client, rel))

    def status(self):
        with open(self.path("status.json"), "rb") as f:
            return json.loads(f.read().decode())

    def account(self):
        with open(self.path("private", "account.json"), "rb") as f:
            return json.loads(f.read().decode())

    def dump(self):
        """refclient's dump of a copy of the Vita's collection (the copy is opened, not the Vita's)."""
        d = tempfile.mkdtemp(prefix="afv-vcopy-")
        shutil.copy(self.path("private", "collection.anki2"), os.path.join(d, "collection.anki2"))
        try:
            return json.loads(self.srv.ref(os.path.join(d, "collection.anki2"), "dump"))
        finally:
            shutil.rmtree(d, ignore_errors=True)


B91 = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&()*+,-./:;<=>?@[]^_`{|}~"


def derive_guid(client, nid):
    """docs/interface.md: base91 of the first 64 bits of SHA-256("<client>:<id>")."""
    v = int.from_bytes(hashlib.sha256(("%s:%s" % (client, nid)).encode()).digest()[:8], "big")
    s = ""
    while v:
        v, m = divmod(v, 91)
        s = B91[m] + s
    return s or B91[0]


def notes_by(dump, field, value):
    return [n for n in dump["notes"] if n["fields"].get(field) == value]


def guid_counts(dump):
    c = {}
    for n in dump["notes"]:
        c[n["guid"]] = c.get(n["guid"], 0) + 1
    return c


def schema11_notetype(srv, name, fields, ntid):
    """A schema-11 definition made by Anki itself (models.new), as a client would ship one."""
    code = r'''
import json, os, sys, tempfile
from anki.collection import Collection
d = tempfile.mkdtemp()
col = Collection(os.path.join(d, "c.anki2"))
mm = col.models
m = mm.new(sys.argv[1])
for f in json.loads(sys.argv[2]):
    mm.add_field(m, mm.new_field(f))
t = mm.new_template("Card 1")
t["qfmt"] = "{{%s}}" % json.loads(sys.argv[2])[0]
t["afmt"] = "{{FrontSide}}<hr id=answer>" + "<br>".join("{{%s}}" % f for f in json.loads(sys.argv[2])[1:])
mm.add_template(m, t)
m["id"] = int(sys.argv[3])
sys.stdout.write(json.dumps(m))
col.close()
'''
    py = os.environ.get("ANKI_PYTHON", "/opt/venv-anki/bin/python")
    return run([py, "-c", code, name, json.dumps(fields), str(ntid)], timeout=120).stdout


# ---------------- the checks ----------------

def no_secrets(v, what, extra_words=()):
    """No password or host key in any file but private/account.json; no user name, field or media
    name in the log, the outbox, status.json or interface.json."""
    hkey = None
    try:
        hkey = v.account().get("hkey")
    except Exception:
        pass
    secrets = [v.srv.password.encode()] + ([hkey.encode()] if hkey else [])
    leaks = []
    for d, _, files in os.walk(v.root):
        for f in files:
            p = os.path.join(d, f)
            if os.path.relpath(p, v.root).startswith(os.path.join("private", "account.json")):
                continue
            data = open(p, "rb").read()
            for s in secrets:
                if s and s in data:
                    leaks.append(os.path.relpath(p, v.root))
    words = [re.escape(v.srv.user)] + [re.escape(w) for w in extra_words]
    pat = re.compile(r"(?<![A-Za-z0-9_])(" + "|".join(words) + r")(?![A-Za-z0-9_])")
    reported = [v.path("private", "log.txt"), v.path("status.json"), v.path("interface.json")]
    for d, _, files in os.walk(v.path("outbox")):
        reported += [os.path.join(d, f) for f in files]
    for p in reported:
        if os.path.exists(p) and pat.search(open(p, "rb").read().decode(errors="replace")):
            leaks.append(os.path.relpath(p, v.root) + " (" + pat.search(open(p, "rb").read().decode(errors="replace")).group(1) + ")")
    check(not leaks, "%s: no password, host key, user name, field or media name leaked %s" % (what, sorted(set(leaks))))


def scenario_accounts(srv, work):
    v = Vita(srv, os.path.join(work, "acct"))
    r = v.sign_in(password="wrong-" + srv.password)
    check(r["exit"] == 1 and r["rc"] == -124, "sign-in with a wrong password is refused (rc -124)")
    check(not os.path.exists(v.path("private", "account.json")), "a refused sign-in stores nothing")
    # the server's own CA is never trusted because its file is there (AGENTS.md, Security)
    r = v.sign_in(trust=False)
    check(r["exit"] == 1 and r["rc"] == -122, "sign-in without the pin: the extra roots file is not trusted (rc -122)")
    check(not os.path.exists(v.path("private", "account.json")), "no account after a refused certificate")
    info = v.cli("roots")
    check(info.get("present") == 1 and info.get("certs", 0) >= 1 and "CN=" in info.get("subject", "") and
          re.match(r"^([0-9A-F]{2}:){31}[0-9A-F]{2}$", info.get("fingerprint", "")) and
          info.get("file_sha256") == v.roots_sha(), "roots: the CA's subject, fingerprint and the file's SHA-256 (%s)" % info.get("subject"))
    r = v.cli("sign-in", "--server", srv.env["ANKI_SYNC_TLS_URL"], "--user", srv.user, "--trust-roots", "0" * 64, password=srv.password)
    check(r["exit"] == 1 and r["rc"] == -122, "sign-in pinning another file's SHA-256 is refused")
    r = v.sign_in()
    check(r["exit"] == 0, "sign-in, the CA confirmed for this server")
    check(v.status().get("last_result") == "none", "status.json: last_result none until a sync has run since the sign-in")
    acc = v.account()
    check(set(acc) <= {"v", "endpoint", "user", "hkey", "roots_sha256", "roots_host"} and acc.get("hkey"),
          "account.json holds only endpoint, user, host key and the pin")
    check(acc.get("roots_sha256") == v.roots_sha() and acc.get("roots_host") == "localhost", "the pin: the file's SHA-256 and the host")
    a2 = v.cli("account")
    check(a2.get("extra_roots") == 1 and a2.get("extra_roots_changed") == 0, "account: the extra roots in use, unchanged")
    with open(v.path("private", "extra_roots.pem"), "ab") as f:
        f.write(b"\n")
    check(v.cli("account").get("extra_roots_changed") == 1, "account: a changed file is reported")
    r = v.sync()
    check(r["exit"] == 1 and r["rc"] == -122 and "changed" in r.get("message", ""), "a changed file is refused until confirmed again")
    check(v.cli("trust", v.roots_sha())["rc"] == 0 and v.sync()["exit"] in (0, 3), "confirmed again: the sync connects")
    check(v.cli("trust", "off")["rc"] == 0 and v.sync()["rc"] == -122, "pin off: the server's CA is not trusted")
    check(v.cli("trust", v.roots_sha())["rc"] == 0, "pin on again")
    # deep F3: a certificate whose dates the Vita's clock puts it outside is the clock's problem: the
    # bridge says RSL_E_CLOCK, the engine -126 with the clock sentence (the test CA's expired certificate)
    srv.tls_cert("expired")
    r = v.sync()
    srv.tls()
    check(r["exit"] == 1 and r["rc"] == -126 and "clock" in r.get("message", "").lower(),
          "an expired certificate is reported as the clock's (-126): %s" % r.get("message"))
    # mutant M17: a trust change compares the file with the SHA-256 the user confirmed
    before = v.account().get("roots_sha256")
    check(v.cli("trust", "0" * 64)["rc"] == -122 and v.account().get("roots_sha256") == before,
          "trust with another SHA-256 than the file's is refused, the pin unchanged")
    # mutant M16: a pinned sign-in to AnkiWeb is refused before any network call (--no-net: the network
    # never starts, so a regression shows as -121, not as a call to AnkiWeb)
    r = v.cli("sign-in", "--server", "https://sync.ankiweb.net/", "--user", "u", "--trust-roots", v.roots_sha(), "--no-net",
              password="x")
    check(r["exit"] == 1 and r["rc"] == -122, "a pinned sign-in to AnkiWeb is refused before the network (%s)" % r)
    check(v.account().get("roots_host") == "localhost", "the refused AnkiWeb sign-in left the account alone")
    check(srv.password not in json.dumps(acc), "the password is not stored")
    st = v.status()
    check(st.get("signed_in") is True and st.get("server") == "localhost", "status.json: signed in, the server by host only")
    # a refused host key signs out (AnkiDroid's flow)
    acc = v.account()
    acc["hkey"] = "0" * len(acc["hkey"])
    with open(v.path("private", "account.json"), "w") as f:
        json.dump(acc, f)
    r = v.sync()
    check(r["exit"] == 1 and r["rc"] == -124, "a refused host key fails the sync with -124")
    check(not any(os.path.exists(v.path("private", "account.json" + s)) for s in ("", ".tmp", ".old")),
          "a refused host key removes account.json and its copies")
    check(v.status().get("signed_in") is False, "status.json: signed out after a refused host key")
    check("sign in" in r.get("message", "").lower(), "the message asks to sign in again")
    check(v.sign_in()["exit"] == 0, "sign-in again")
    with open(v.path("private", "account.json.tmp"), "w") as f:  # (mutant M03b: a leftover copy)
        f.write("{")
    r = v.cli("sign-out")
    check(r["exit"] == 0 and not os.path.exists(v.path("private", "account.json")), "sign-out removes account.json")
    check(not any(n.startswith("account.json") for n in os.listdir(v.path("private"))), "sign-out removes every account.json* copy")
    check(v.status().get("signed_in") is False and v.status().get("last_result") == "none", "status.json: signed out, last_result none")
    no_secrets(v, "accounts")


def scenario_main(srv, work):
    """Two clients' notes into a new Vita: everything docs/interface.md lists."""
    desk = os.path.join(work, "desk", "collection.anki2")
    os.makedirs(os.path.dirname(desk))
    srv.ref(desk, "new")
    srv.ref(desk, "add-basic", "<b>犬</b>", "いぬ")
    srv.ref(desk, "add-basic", "一", "いち")
    mdir = os.path.join(work, "deskmedia")
    os.makedirs(mdir)
    with open(os.path.join(mdir, "taken.jpg"), "wb") as f:
        f.write(b"DESKTOP-BYTES")
    srv.ref(desk, "add-media", os.path.join(mdir, "taken.jpg"))
    # a filtered deck, made by Anki's own code (engine audit B1: a note for it is rejected)
    py = os.environ.get("ANKI_PYTHON", "/opt/venv-anki/bin/python")
    run([py, "-c", "import sys\nfrom anki.collection import Collection\ncol = Collection(sys.argv[1])\n"
         "col.decks.new_filtered('Filt')\ncol.close()\n", desk], timeout=120)
    srv.ref(desk, "sync", "--full", "upload")
    v = Vita(srv, os.path.join(work, "vita"))
    check(v.sign_in()["exit"] == 0, "main: sign-in")
    # the interface's GUID scheme
    check(derive_guid("example", "note-1") == "oF4?,+sN%`", "the derived GUID matches the interface's example")
    shot, shared = b"\xff\xd8JPEG-r02" * 50, b"\xff\xd8SHARED" * 40
    defn = schema11_notetype(srv, "AfvMining", ["Word", "Reading", "Picture"], 1792400000123)
    # rubi
    v.inbox("rubi", "r01", {"notetype": {"name": "Basic"}, "fields": {"Front": "猫", "Back": "ねこ"}, "tags": ["vita", "mined"]})
    v.inbox("rubi", "r02", {"notetype": {"name": "Basic"}, "fields": {"Front": "鳥", "Back": '<img src="shot_r02.jpg">'},
                            "media": ["shot_r02.jpg"]})
    v.media("rubi", "shot_r02.jpg", shot)
    v.inbox("rubi", "r03", {"notetype": {"name": "AfvMining", "definition": "afvmining.json"},
                            "fields": {"Word": "魚", "Reading": "さかな"}})
    v.media("rubi", "afvmining.json", defn, sub="notetypes")
    v.inbox("rubi", "r04", {"notetype": {"name": "Basic"}, "fields": {"Front": "犬", "Back": "イヌ"},
                            "duplicate_check": {"fields": ["Front", "Back"]}})
    v.inbox("rubi", "r05", {"notetype": {"name": "Basic"}, "fields": {"Front": "誤", "Nope": "y"}})
    hostile = {"r06": "../evil.jpg", "r07": "Shot.jpg", "r08": "con.jpg", "r09": unicodedata.normalize("NFD", "café.jpg"),
               "r22": "a:b.jpg", "r23": "a\\b.jpg", "r24": "x.jpg.", "r25": "thumbs.db"}
    for nid, name in hostile.items():
        v.inbox("rubi", nid, {"notetype": {"name": "Basic"}, "fields": {"Front": "敵" + nid}, "media": [name]})
    v.media("rubi", "taken.jpg", b"VITA-BYTES")
    v.inbox("rubi", "r10", {"notetype": {"name": "Basic"}, "fields": {"Front": "取"}, "media": ["taken.jpg"]})
    v.inbox("rubi", "r11", {"notetype": {"name": "Basic"}, "fields": {"Front": "無"}, "media": ["missing.jpg"]})
    v.inbox("rubi", "r12", {"notetype": {"name": "NoSuchType"}, "fields": {"Front": "型"}})
    v.inbox("rubi", "r13", raw=b"not json")
    v.inbox("rubi", "r14", {"id": "r99", "notetype": {"name": "Basic"}, "fields": {"Front": "名"}})
    v.inbox("rubi", "r15", {"v": 2, "notetype": {"name": "Basic"}, "fields": {"Front": "版"}})
    v.inbox("rubi", "r16", raw=b"{" + b" " * 70000 + b"}")
    v.inbox("rubi", "r17", raw=json.dumps({"v": 1, "id": "r17", "created": 1792399000, "deck": "D", "notetype": {"name": "Basic"},
                                           "fields": {"Front": "a\u0000b"}}).encode())
    v.inbox("rubi", "r18", {"notetype": {"name": "X", "definition": "../x.json"}, "fields": {"Front": "定"}})
    v.inbox("rubi", "r19", {"guid": "g" * 33, "notetype": {"name": "Basic"}, "fields": {"Front": "長"}})
    v.inbox("rubi", "r20", {"notetype": {"name": "Basic"}, "fields": {"Front": "山", "Back": "やま"},
                            "duplicate_check": {"fields": ["Front", "Back"]}})
    v.inbox("rubi", "r21", {"notetype": {"name": "Basic"}, "fields": {"Front": "共", "Back": '<img src="shared.jpg">'},
                            "media": ["shared.jpg"]})
    v.media("rubi", "shared.jpg", shared)
    v.inbox("rubi", "UPPER", {"notetype": {"name": "Basic"}, "fields": {"Front": "大"}})  # a bad id: left alone
    v.inbox("rubi", "r30", {"notetype": {"name": "Basic"}, "deck": "Filt", "fields": {"Front": "濾"}})
    v.inbox("rubi", "r31", {"notetype": {"name": "Basic"}, "deck": "fILT", "fields": {"Front": "濾2"}})
    v.inbox("rubi", "r26", {"notetype": {"name": "Basic"}, "fields": {"Front": "", "Back": "空欄"}})  # Anki still makes a card
    v.inbox("rubi", "r27", {"notetype": {"name": "Basic"}, "fields": {"Front": "多"}, "tags": ["t%d" % i for i in range(33)]})
    v.inbox("rubi", "r28", {"notetype": {"name": "Basic"}, "fields": {"Front": "古"}, "created": 1000000000})
    v.inbox("rubi", "r29", raw='{"v": 1, "id": "r29", "id": "r29", "created": 1792399000, "deck": "D", "notetype": {"name": "Basic"}, "fields": {"Front": "重"}}'.encode())
    # other
    v.inbox("other", "o01", {"guid": "afv-o01", "notetype": {"name": "Basic"}, "fields": {"Front": "空", "Back": '<img src="shared.jpg">'},
                             "media": ["shared.jpg"]})
    v.media("other", "shared.jpg", shared)
    v.inbox("other", "o02", {"notetype": {"name": "Basic"}, "fields": {"Front": "山", "Back": "ヤマ"},
                             "duplicate_check": {"fields": ["Front", "Back"]}})
    v.inbox("Other", "x01", {"notetype": {"name": "Basic"}, "fields": {"Front": "外"}})  # a bad client name: left alone

    # the duplicate index rubi asks for (docs/duplicate-index.md)
    req = {"v": 1, "notetypes": ["Basic"], "key": "Front", "reading": "Back"}
    os.makedirs(v.path("index"), exist_ok=True)
    with open(v.path("index", "rubi.request.json"), "w") as f:
        json.dump(req, f)
    # 1. a new Vita: the inbox waits, a full download is required (download only)
    r = v.sync()
    check(r["exit"] == 3 and r["outcome"] == 2 and r["download_ok"] == 1 and r["upload_ok"] == 0,
          "new Vita: FULL_REQUIRED, download only (%s)" % r)
    check(not os.path.exists(v.path("outbox")) or not os.listdir(v.path("outbox")), "new Vita: the inbox waited (no results)")
    check(v.dump()["notes"] == [], "new Vita: nothing added to the empty collection")
    check(v.status().get("last_result") == "full_sync_needed", "status.json: full_sync_needed")
    # 2. the download, the inbox, the normal sync that sends it
    r = v.sync("--download")
    check(r["exit"] == 0 and r["rc"] == 0, "the full download and the inbox's sync (%s)" % r)
    expect = {"r01": "added", "r02": "added", "r03": "added", "r04": "duplicate", "r05": "rejected", "r10": "rejected",
              "r11": "rejected", "r12": "rejected", "r13": "rejected", "r14": "rejected", "r15": "rejected", "r16": "rejected",
              "r17": "rejected", "r18": "rejected", "r19": "rejected", "r21": "added", "r26": "added", "r27": "rejected",
              "r28": "rejected", "r29": "rejected", "r30": "rejected", "r31": "rejected"}
    del expect["r15"]  # (a later version of the interface: left in place, below)
    expect.update({k: "rejected" for k in hostile})
    for nid, want in sorted(expect.items()):
        res = v.result("rubi", nid) or {}
        check(res.get("status") == want, "rubi/%s: %s (%s)" % (nid, want, res.get("status")))
        if want == "added":
            check(res.get("synced") is True, "rubi/%s: synced" % nid)
        check(not v.has_inbox("rubi", nid + ".json"), "rubi/%s: its inbox file is removed (final)" % nid)
    res = v.result("other", "o01") or {}
    check(res.get("status") == "added" and res.get("synced") is True, "other/o01: added, synced")
    pair = sorted([(v.result("rubi", "r20") or {}).get("status"), (v.result("other", "o02") or {}).get("status")], key=str)
    check(pair == ["added", "duplicate"], "the same keys from two clients in one run: one added, one duplicate (%s)" % pair)
    for nid in hostile:
        msg = (v.result("rubi", nid) or {}).get("message", "")
        check("media file name" in msg and hostile[nid] not in msg, "rubi/%s: the message names the rule, not the name" % nid)
    check("a-z" in (v.result("rubi", "r07") or {}).get("message", ""), "rubi/r07: the media name rule (a-z 0-9 . _ -)")
    check("filtered deck" in (v.result("rubi", "r30") or {}).get("message", ""), "rubi/r30: a filtered deck rejects the note (the real bridge)")
    check((v.result("rubi", "r05") or {}).get("note_id") == 0, "a rejected note's note_id is 0")
    check(all((v.result("rubi", k) or {}).get("message") == "" for k in ("r01", "r02", "r04")), "messages are empty unless rejected")
    check(v.status().get("unknown") == 1, "status.json: unknown 1 (the v 2 note)")
    check(v.result("rubi", "UPPER") is None and v.has_inbox("rubi", "UPPER.json"), "a note file with a bad id is left alone")
    check(v.result("Other", "x01") is None and v.has_inbox("Other", "x01.json"), "a client dir with a bad name is left alone")
    check(v.result("rubi", "r15") is None and v.has_inbox("rubi", "r15.json"), "a note of a later version (v 2) is left in place")
    check(v.has_inbox("rubi", "media/shot_r02.jpg") and v.has_inbox("rubi", "media/shared.jpg") and
          v.has_inbox("other", "media/shared.jpg"), "inbox media files stay (they are the client's)")
    st = v.status()
    check(st.get("last_result") == "ok" and st.get("pending") == 0 and st.get("server") == "localhost", "status.json after the sync: %s" % st)
    with open(v.path("interface.json"), "rb") as f:
        check(json.loads(f.read()) == {"v": 1, "app": "Anki for Vita", "app_version": "0.1.0", "interfaces": [1]},
              "interface.json")
    check_index(srv, v, "main", [("猫", "ねこ", "pair"), ("犬", "いぬ", "pair"), ("山", "やま", "pair"), ("馬", "うま", "none")])
    m0 = os.stat(v.path("index", "rubi.idx")).st_mtime_ns
    r = v.sync()
    check(r["exit"] == 0 and os.stat(v.path("index", "rubi.idx")).st_mtime_ns == m0,
          "a sync that changed nothing leaves the index file as it is (N6; %s)" % r.get("message"))
    # 3. the desktop has exactly the right notes
    srv.ref(desk, "sync")
    d = json.loads(srv.ref(desk, "dump"))
    check(all(c == 1 for c in guid_counts(d).values()), "desktop: no GUID twice")
    added = ["猫", "鳥", "共", "空", "山", ""]
    for front in added:
        check(len(notes_by(d, "Front", front)) == 1, "desktop: one note %s" % front)
    check(len(notes_by(d, "Word", "魚")) == 1, "desktop: the note of the new note type")
    for front in ["誤", "取", "無", "型", "名", "版", "長", "定", "大", "外", "多", "古", "重", "濾", "濾2"] + ["敵" + k for k in hostile]:  # (版: r15, left in place)
        check(not notes_by(d, "Front", front), "desktop: no rejected note %s" % front)
    check(len(notes_by(d, "Front", "<b>犬</b>")) == 1 and not notes_by(d, "Front", "犬"), "desktop: the duplicate was not added")
    check(len(d["notes"]) == 2 + len(added) + 1, "desktop: %d notes (2 + %d added + 1)" % (len(d["notes"]), len(added)))
    n = notes_by(d, "Front", "猫")[0]
    check(n["guid"] == derive_guid("rubi", "r01") and sorted(n["tags"]) == ["mined", "vita"] and n["fields"]["Back"] == "ねこ",
          "desktop: r01's derived GUID, tags and fields")
    check(notes_by(d, "Front", "空")[0]["guid"] == "afv-o01", "desktop: o01's given GUID")
    nts = {m["name"]: m["fields"] for m in d["notetypes"]}
    check(nts.get("AfvMining") == ["Word", "Reading", "Picture"], "desktop: the new note type AfvMining (%s)" % nts.get("AfvMining"))
    check(any(x["name"] == "Vita::Mined" for x in d["decks"]) and any(x["name"] == "Vita" for x in d["decks"]),
          "desktop: deck Vita::Mined made, with its parent Vita")
    empty = notes_by(d, "Back", "空欄")
    check(len(empty) == 1 and len([c for c in d["cards"] if c["nid"] == empty[0]["id"]]) >= 1,
          "desktop: a note with an empty first field has a card, as Anki makes")
    dupe = (v.result("rubi", "r04") or {}).get("note_id")
    check(dupe == notes_by(d, "Front", "<b>犬</b>")[0]["id"], "a duplicate's note_id is the duplicated note's id")
    media = {m["name"]: m["sha1"] for m in d["media"]}
    check(media.get("shot_r02.jpg") == hashlib.sha1(shot).hexdigest(), "desktop: shot_r02.jpg, its bytes")
    check(media.get("shared.jpg") == hashlib.sha1(shared).hexdigest(), "desktop: shared.jpg once, its bytes")
    check(media.get("taken.jpg") == hashlib.sha1(b"DESKTOP-BYTES").hexdigest(), "desktop: taken.jpg kept its own bytes")
    check(not any(k.startswith("evil") or k.startswith("con") or "café" in k for k in media), "desktop: no hostile media name")
    no_secrets(v, "main", extra_words=["猫", "ねこ", "shot_r02.jpg", "shared.jpg", "taken.jpg", "afvmining.json"])
    return v, desk


def check_index(srv, v, what, words):
    """index/rubi.idx after the sync: present, equal byte for byte to the reference implementation's
    build of the same collection (tools/afv_index.py), and its lookups right."""
    idx, reqp = v.path("index", "rubi.idx"), v.path("index", "rubi.request.json")
    if not check(os.path.exists(idx), "%s: index/rubi.idx written after the sync" % what):
        return
    data = open(idx, "rb").read()
    built = struct.unpack_from("<Q", data, 40)[0]
    d = tempfile.mkdtemp(prefix="afv-idx-")
    try:
        shutil.copy(v.path("private", "collection.anki2"), os.path.join(d, "c.anki2"))
        tool = os.path.join(REPO, "tools", "afv_index.py")
        run([sys.executable, tool, "build", os.path.join(d, "c.anki2"), reqp, os.path.join(d, "ref.idx"), "--built-ms", str(built)])
        ref = open(os.path.join(d, "ref.idx"), "rb").read()
        check(ref == data, "%s: the engine's index equals the reference build byte for byte (%d B)" % (what, len(data)))
        for form, reading, want in words:
            got = run([sys.executable, tool, "find", idx, form, reading, "--request", reqp]).stdout.decode().strip()
            check(got == want, "%s: index lookup %s/%s -> %s (%s)" % (what, form, reading, want, got))
    finally:
        shutil.rmtree(d, ignore_errors=True)


def tree_state(root):
    """Every file under root with its size and mtime: what a dry run must leave as it was."""
    out = {}
    for d, _, files in os.walk(root):
        for f in files:
            p = os.path.join(d, f)
            if f == "log.txt" or f.startswith("interface.json"):  # (the log; interface.json is written at every start)
                continue
            st = os.stat(p)
            out[os.path.relpath(p, root)] = (st.st_size, st.st_mtime_ns)
    return out


def scenario_selftest(srv, v):
    """The Self-test page's steps that need no network: a scratch collection, the inbox and index dry
    runs (nothing changed by them)."""
    before = tree_state(v.root)
    r = v.cli("self-test", "collection")
    check(r["rc"] == 0 and "made, opened, closed and removed" in r.get("line", ""), "self-test collection: %s" % r.get("line"))
    check(not os.path.exists(v.path("private", "selftest")), "self-test collection: the scratch folder is gone")
    r = v.cli("self-test", "inbox")
    check(r["rc"] == 0 and "nothing changed" in r.get("line", ""), "self-test inbox: %s" % r.get("line"))
    r = v.cli("self-test", "index")
    check(r["rc"] == 0 and "nothing written" in r.get("line", ""), "self-test index: %s" % r.get("line"))
    after = tree_state(v.root)
    check(before == after, "self-test: the dry runs changed no file (%s)" % sorted(set(before.items()) ^ set(after.items()))[:4])
    port = srv.env["ANKI_SYNC_TLS_URL"].rstrip("/").rsplit(":", 1)[1]
    r = v.cli("self-test", "tls", "--tls-host", "localhost:%s" % port)
    check(r["rc"] == 0 and "certificate checks out" in r.get("line", ""), "self-test tls (the pinned local front): %s" % r.get("line"))
    r = v.cli("self-test", "roots")
    check(r["rc"] == 0 and re.search(r"\d+ bundled roots, pin [0-9a-f]{16}", r.get("line", "")), "self-test roots: %s" % r.get("line"))
    no_secrets(v, "self-test")


def scenario_concurrent(srv, v, desk):
    """Audit F1: the app's pages read the account and the roots, and may ask for a sign-out, while a
    sync runs on the worker: the reads work, the sign-out is refused busy, the sync is unharmed."""
    for i in range(60):
        v.inbox("rubi", "c%02d" % i, {"notetype": {"name": "Basic"}, "fields": {"Front": "並%d" % i, "Back": "x"}})
    env = dict(os.environ)
    p = run([AFV_SYNC, "--root", v.root, "sync", "--hammer", "--progress-log"], env=env, ok=(0, 1, 3))
    prog = [l.split() for l in p.stderr.decode().splitlines() if l.startswith("progress 3 ")]  # (stage 3: INBOX)
    check(len(prog) >= 60 and prog[-1][2] == "60" and prog[-1][3] == "60",
          "concurrent: the inbox step reports each of its 60 notes (%s)" % (prog[-1] if prog else None))
    lines = p.stdout.decode().strip().splitlines()
    r = json.loads(lines[0]) if lines else {}
    h = json.loads(lines[1]).get("hammer", {}) if len(lines) > 1 else {}
    check(p.returncode == 0 and r.get("rc") == 0, "concurrent: the sync succeeds while a page reads (%s)" % r)
    check(h.get("loads", 0) > 0 and h.get("load_errors") == 0, "concurrent: every account read during the sync worked (%s)" % h)
    check(h.get("not_busy") == 0 and h.get("busy", 0) > 0, "concurrent: a sign-out during the sync is refused busy (%s)" % h)
    check(all((v.result("rubi", "c%02d" % i) or {}).get("synced") is True for i in range(60)),
          "concurrent: the 60 notes are all added and synced")
    check(v.account().get("hkey"), "concurrent: still signed in")


def scenario_redownload(srv, v, desk):
    """Notes the server never got come back from the inbox after a full download replaces the collection."""
    v.inbox("rubi", "s01", {"notetype": {"name": "Basic"}, "fields": {"Front": "春", "Back": "はる"}})
    v.inbox("rubi", "s02", {"notetype": {"name": "Basic"}, "fields": {"Front": "夏", "Back": '<img src="s02.jpg">'}, "media": ["s02.jpg"]})
    v.media("rubi", "s02.jpg", b"S02-BYTES" * 30)
    # cut the sync after the inbox was taken: the first sync (up to date) passes, the second (that
    # sends) is cut, so s01 and s02 are in the Vita's collection and not on the server
    cut = None
    for n in range(1, 40):
        srv.tls("--drop-after-requests", str(n))
        r = v.sync()
        res = v.result("rubi", "s01") or {}
        if r["exit"] == 0:
            break
        if res.get("status") == "added" and res.get("synced") is False:
            cut = n
            break
    srv.tls()
    check(cut is not None, "redownload: a sync cut after the inbox was taken (request %s)" % (cut + 1 if cut else None))
    check(r["exit"] == 1, "redownload: the sync after the inbox is cut (%s)" % r)
    check((v.result("rubi", "s01") or {}).get("status") == "added" and (v.result("rubi", "s01") or {}).get("synced") is False,
          "redownload: s01 added, not synced")
    check(v.has_inbox("rubi", "s01.json") and v.has_inbox("rubi", "media/s02.jpg"), "redownload: the inbox files stay (not final)")
    check(v.account().get("hkey"), "redownload: a network error does not sign out")
    srv.ref(desk, "force-full")
    srv.ref(desk, "add-basic", "秋", "あき")  # (refclient's force-full leaves col.mod alone: without a change, no full sync)
    srv.ref(desk, "sync", "--full", "upload")
    r = v.sync()
    check(r["exit"] == 3 and r["upload_ok"] == 1 and r["download_ok"] == 1, "redownload: FULL_REQUIRED, both ways (%s)" % r)
    r = v.sync("--download")
    check(r["exit"] == 0, "redownload: the download (%s)" % r)
    for nid in ("s01", "s02"):
        res = v.result("rubi", nid) or {}
        check(res.get("status") == "added" and res.get("synced") is True, "redownload: %s added again and synced" % nid)
        check(not v.has_inbox("rubi", nid + ".json"), "redownload: %s's inbox file removed" % nid)
    srv.ref(desk, "sync")
    d = json.loads(srv.ref(desk, "dump"))
    check(len(notes_by(d, "Front", "春")) == 1 and len(notes_by(d, "Front", "夏")) == 1, "redownload: the desktop has s01 and s02 once")
    check({m["name"]: m["sha1"] for m in d["media"]}.get("s02.jpg") == hashlib.sha1(b"S02-BYTES" * 30).hexdigest(),
          "redownload: s02.jpg on the desktop")
    check(all(c == 1 for c in guid_counts(d).values()), "redownload: no GUID twice")


def scenario_upload(srv, v, desk):
    """A chosen full upload: the inbox goes into the Vita's collection first, and the upload sends it."""
    v.inbox("rubi", "u01", {"notetype": {"name": "Basic"}, "fields": {"Front": "冬", "Back": "ふゆ"}})
    v.inbox("rubi", "u02", {"notetype": {"name": "Basic"}, "fields": {"Front": "雪", "Back": "ゆき"}})
    srv.ref(desk, "force-full")
    srv.ref(desk, "add-basic", "霜", "しも")
    srv.ref(desk, "sync", "--full", "upload")
    r = v.sync()
    check(r["exit"] == 3 and r["upload_ok"] == 1, "upload: FULL_REQUIRED, upload allowed (%s)" % r)
    check(v.result("rubi", "u01") is None, "upload: the inbox waits while a full sync is required")
    r = v.sync("--upload")
    check(r["exit"] == 0 and r["added"] == 2, "upload: the inbox taken, then the upload (%s)" % r)
    for nid in ("u01", "u02"):
        res = v.result("rubi", nid) or {}
        check(res.get("status") == "added" and res.get("synced") is True and not v.has_inbox("rubi", nid + ".json"),
              "upload: %s added, synced, its inbox file removed" % nid)
    out = srv.ref(desk, "sync", ok=(0, 3))
    if '"required"' in out and '"required": 0' not in out and '"required": 1' not in out:
        srv.ref(desk, "sync", "--full", "download")
    d = json.loads(srv.ref(desk, "dump"))
    check(len(notes_by(d, "Front", "冬")) == 1 and len(notes_by(d, "Front", "雪")) == 1, "upload: the desktop has u01 and u02 once")
    check(all(c == 1 for c in guid_counts(d).values()), "upload: no GUID twice")


def converged(srv, v, desk, ids, fronts, what):
    srv.ref(desk, "sync")
    d = json.loads(srv.ref(desk, "dump"))
    vd = v.dump()
    check(all(c == 1 for c in guid_counts(d).values()), "%s: desktop has no GUID twice" % what)
    check(all(c == 1 for c in guid_counts(vd).values()), "%s: the Vita has no GUID twice" % what)
    missing = [f for f in fronts if len(notes_by(d, "Front", f)) != 1]
    check(not missing, "%s: the desktop has each inbox note once (missing or twice: %s)" % (what, missing))
    vg, dg = sorted(guid_counts(vd)), sorted(guid_counts(d))
    check(vg == dg, "%s: the Vita and the desktop hold the same notes (%d, %d)" % (what, len(vg), len(dg)))
    notfinal = [i for i in ids if (v.result("rubi", i) or {}).get("synced") is not True or v.has_inbox("rubi", i + ".json")]
    check(not notfinal, "%s: every result final and synced, every inbox file gone (%s)" % (what, notfinal))
    statuses = sorted(set((v.result("rubi", i) or {}).get("status") for i in ids))
    check(statuses == ["added"], "%s: every note reported added (%s)" % (what, statuses))


def scenario_interrupted(srv, v, desk):
    """A sync cut at its N-th request, N = 1, 2, ... until one completes; then one clean sync."""
    ids, fronts, n, completed = [], [], 0, False
    while not completed and n < 60:
        n += 1
        srv.ref(desk, "add-basic", "机%d" % n, "desk")
        srv.ref(desk, "sync")
        nid = "i%02d" % n
        note = {"notetype": {"name": "Basic"}, "fields": {"Front": "割%d" % n, "Back": "x"}}
        if n % 2:
            note["media"] = ["i%02d.jpg" % n]
            note["fields"]["Back"] = '<img src="i%02d.jpg">' % n
            v.media("rubi", "i%02d.jpg" % n, b"I-BYTES-%d" % n * 20)
        v.inbox("rubi", nid, note)
        ids.append(nid)
        fronts.append("割%d" % n)
        srv.tls("--drop-after-requests", str(n))
        r = v.sync()
        completed = r["exit"] == 0
        print("  drop after %d requests: exit %d, %s" % (n, r["exit"], r.get("message")), flush=True)
        check(r["exit"] in (0, 1), "interrupted at request %d: a clean failure or success" % (n + 1))
        check(v.account().get("hkey"), "interrupted at request %d: still signed in" % (n + 1))
        json.loads(open(v.path("status.json"), "rb").read())
    srv.tls()
    check(completed and n > 3, "interrupted: a sync completed once the cut came after its last request (N = %d)" % n)
    r = v.sync()
    check(r["exit"] == 0, "interrupted: a clean sync afterwards (%s)" % r)
    converged(srv, v, desk, ids, fronts, "interrupted")
    vd = v.dump()
    check(all(len(notes_by(vd, "Front", "机%d" % k)) == 1 for k in range(1, n + 1)), "interrupted: the Vita has every desktop note once")


def scenario_killat(srv, v, desk):
    """Audit F8: one sync of three new notes with media, killed at its N-th file-system step (a write,
    a flush, a rename, a removal, a sync: AFV_KILL_AT in host/fs_posix.c), N = 1, 2, ... until a run
    completes, whatever the host's speed; then one clean sync converges, no note twice, every note
    'added'. A desktop note per round keeps the first sync moving changes too."""
    ids, fronts = [], []
    for k in range(1, 4):
        nid = "z%02d" % k
        v.media("rubi", "z%02d.jpg" % k, b"Z-BYTES-%d" % k * 300)
        v.inbox("rubi", nid, {"notetype": {"name": "Basic"}, "fields": {"Front": "段%d" % k, "Back": '<img src="z%02d.jpg">' % k},
                              "media": ["z%02d.jpg" % k]})
        ids.append(nid)
        fronts.append("段%d" % k)
    n, completed, kills = 0, False, 0
    while not completed and n < 400:
        n += 1
        if n % 10 == 1:
            srv.ref(desk, "add-basic", "階%d" % n, "desk")
            srv.ref(desk, "sync")
        env = dict(os.environ, AFV_KILL_AT=str(n), ASAN_OPTIONS="detect_leaks=0")
        p = subprocess.run([AFV_SYNC, "--root", v.root, "sync"], stdin=subprocess.DEVNULL, capture_output=True, env=env, timeout=600)
        completed = p.returncode >= 0  # (a negative return code: killed)
        kills += not completed
    print("  killat: %d runs killed, one at each file-system step, then a run completed (kill point %d)" % (kills, n), flush=True)
    check(completed and kills >= 10, "killat: a sync was killed at each of its file-system steps (%d), then one completed" % kills)
    r = v.sync()
    check(r["exit"] == 0, "killat: a clean sync afterwards (%s)" % r)
    converged(srv, v, desk, ids, fronts, "killat")


def scenario_sigkill(srv, v, desk, rng):
    ids, fronts, killed_n = [], [], 0
    for k in range(1, 25):
        if k % 3 == 0:
            srv.ref(desk, "add-basic", "卓%d" % k, "desk")
            srv.ref(desk, "sync")
        nid = "k%02d" % k
        note = {"notetype": {"name": "Basic"}, "fields": {"Front": "殺%d" % k, "Back": '<img src="k%02d.jpg">' % k}, "media": ["k%02d.jpg" % k]}
        v.media("rubi", "k%02d.jpg" % k, b"K-BYTES-%d" % k * 500)
        v.inbox("rubi", nid, note)
        ids.append(nid)
        fronts.append("殺%d" % k)
        delay = rng.uniform(0.0, 0.25) if k % 4 else rng.uniform(0.25, 1.0)  # (a host sync takes ~0.1-0.3 s)
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0")
        p = subprocess.Popen([AFV_SYNC, "--root", v.root, "sync"], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL, env=env)
        time.sleep(delay)
        killed = p.poll() is None
        if killed:
            p.send_signal(signal.SIGKILL)
            killed_n += 1
        p.wait()
        print("  SIGKILL after %.2f s: %s" % (delay, "killed" if killed else "had finished (exit %d)" % p.returncode), flush=True)
    for _ in range(3):
        r = v.sync()
        if r["exit"] == 0:
            break
    print("  sigkill: %d of 24 runs were killed mid-way (timing; the deterministic kills are scenario_killat's)" % killed_n, flush=True)
    check(r["exit"] == 0, "sigkill: a clean sync afterwards (%s)" % r)
    converged(srv, v, desk, ids, fronts, "sigkill")


def main():
    seed = int(sys.argv[sys.argv.index("--seed") + 1]) if "--seed" in sys.argv else random.SystemRandom().randrange(1 << 30)
    print("engine tests: afv-sync %s, seed %d" % (AFV_SYNC, seed), flush=True)
    if not os.access(AFV_SYNC, os.X_OK):
        sys.exit("no afv-sync at %s (AFV_SYNC)" % AFV_SYNC)
    work = tempfile.mkdtemp(prefix="afv-eng-")
    srv = Server()
    try:
        srv.tls()
        scenario_accounts(srv, work)
        v, desk = scenario_main(srv, work)
        scenario_selftest(srv, v)
        scenario_concurrent(srv, v, desk)
        scenario_redownload(srv, v, desk)
        scenario_upload(srv, v, desk)
        scenario_interrupted(srv, v, desk)
        scenario_killat(srv, v, desk)
        scenario_sigkill(srv, v, desk, random.Random(seed))
        check_index(srv, v, "after every scenario", [("猫", "ねこ", "pair"), ("馬", "うま", "none")])
        no_secrets(v, "after every scenario", extra_words=["shot_r02.jpg", "shared.jpg", "s02.jpg", "i01.jpg", "k01.jpg"])
        log = srv.log()
        check(srv.password not in log, "the proxy's request log holds no password")
    except Exception as e:  # a harness error is a failure, with its reason
        import traceback
        traceback.print_exc()
        failures.append("harness: %r" % e)
    finally:
        srv.stop()
        if not failures and not os.environ.get("AFV_KEEP"):
            shutil.rmtree(work, ignore_errors=True)
        else:
            print("work dir kept: %s" % work)
    print("engine: %d checks, %d failed (seed %d)" % (checks, len(failures), seed))
    for f in failures:
        print("  failed:", f)
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
