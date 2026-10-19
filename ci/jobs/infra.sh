#!/usr/bin/env bash
# The tests' infrastructure checks itself (tests/infra), in ci/Dockerfile's image, with no network:
# - the pinned official sync server and the TLS front listen on loopback only; the reference client
#   refuses a server that is not on this machine;
# - the server and the reference client sync: a desktop's collection with a note and a media file
#   uploaded, then downloaded by a second desktop, the same notes and media (SHA-1) on both, and
#   the downloaded collection's integrity check through Anki; force-full makes the next sync a full one;
# - the TLS front: the good certificate is trusted with the test CA only; the wrong-host, expired and
#   self-signed ones are refused (by curl, as a stand-in client); 40 requests on one keep-alive
#   connection pass through it as they pass directly;
# - the front's interruptions: --drop-after-requests drops exactly one request and then lets requests
#   pass; --drop-after-bytes cuts one response; the request log names no header.
# It ends with the exact number of checks, so a check that goes missing fails the job.
set -euo pipefail
S=tests/infra/server.sh
export STATE=$(mktemp -d)
W=$(mktemp -d)
trap 'bash $S stop ci >/dev/null 2>&1 || true; rm -rf "$W" "$STATE"' EXIT
bash $S start ci > "$W/env"
. "$W/env"
pass=0
ok() { echo "PASS: $*"; pass=$((pass + 1)); }
fail() { echo "FAIL: $*"; exit 1; }

# 0. loopback only
listening() { # PORT: the local addresses listening on it, from /proc/net/tcp and tcp6
  /opt/venv-anki/bin/python - "$1" <<'PY'
import sys
port = int(sys.argv[1])
for path in ("/proc/net/tcp", "/proc/net/tcp6"):
    try:
        lines = open(path).read().splitlines()[1:]
    except OSError:
        continue
    for line in lines:
        f = line.split()
        addr, p = f[1].rsplit(":", 1)
        if int(p, 16) == port and f[3] == "0A":  # LISTEN
            print(addr)
PY
}
for p in $ANKI_SYNC_PORT $ANKI_SYNC_TLS_PORT; do
  addrs=$(listening $p | sort -u | tr '\n' ' ')
  [ "$addrs" = "0100007F " ] && ok "port $p listens on 127.0.0.1 only" || fail "port $p listens on: $addrs"
done
# (a name under .invalid never resolves, RFC 6761: if the guard broke, nothing could be reached)
set +e; out=$(/opt/venv-anki/bin/python tests/infra/refclient.py --col "$W/x/collection.anki2" \
  --server https://sync.example.invalid/ --user u --password p sync 2>&1); rc=$?; set -e
guard=$(cd tests/infra && /opt/venv-anki/bin/python -c 'import refclient
for url in ("https://sync.ankiweb.net/", "https://ankiweb.net/", "http://10.0.0.1:8080/"):
    try:
        refclient.check_local(url)
        print("accepted", url)
    except SystemExit:
        pass' 2>/dev/null)
[ $rc = 2 ] && echo "$out" | grep -q "refusing non-local server" && [ ! -e "$W/x" ] && [ -z "$guard" ] &&
  ok "refclient refuses a server that is not on this machine (AnkiWeb's URL among them), before it opens anything" ||
  fail "refclient's local-only guard: rc=$rc $out $guard"

# 1. the server and the reference client
A=$W/a/collection.anki2 B=$W/b/collection.anki2
bash $S ref ci --col "$A" new > /dev/null
bash $S ref ci --col "$A" add-basic 犬 dog > /dev/null
printf 'hello' > "$W/hello.txt"
bash $S ref ci --col "$A" add-media "$W/hello.txt" > /dev/null
set +e; bash $S ref ci --col "$A" sync > "$W/sync1.json"; rc=$?; set -e
[ $rc = 3 ] && grep -q '"required": 4' "$W/sync1.json" && ok "a new account's first sync asks for a full upload" || fail "first sync: rc=$rc $(cat "$W/sync1.json")"
bash $S ref ci --col "$A" sync --full upload > /dev/null && ok "full upload"
bash $S ref ci --col "$B" sync --full download > /dev/null && ok "a second desktop's full download"
bash $S ref ci --col "$A" dump > "$W/a.json"
bash $S ref ci --col "$B" dump > "$W/b.json"
/opt/venv-anki/bin/python - "$W/a.json" "$W/b.json" <<'PY' && ok "the same notes and media on both desktops" || fail "dumps differ"
import json, sys
a, b = (json.load(open(p)) for p in sys.argv[1:])
key = lambda d: ([(n["guid"], n["fields"]) for n in d["notes"]], [(m["name"], m["sha1"]) for m in d["media"]])
sys.exit(0 if key(a) == key(b) and len(a["notes"]) == 1 and len(a["media"]) == 1 else 1)
PY
[ "$(bash $S ref ci --col "$B" integrity)" = ok ] && ok "the downloaded collection's integrity check, through Anki" || fail "integrity"
bash $S ref ci --col "$A" sync > "$W/sync-a.json"  # A back in step with the server
grep -q '"required": 0' "$W/sync-a.json" || fail "desktop a not in step: $(cat "$W/sync-a.json")"
bash $S ref ci --col "$A" force-full > /dev/null
set +e; bash $S ref ci --col "$A" sync > "$W/sync2.json"; rc=$?; set -e
[ $rc = 3 ] && grep -q '"required": 2' "$W/sync2.json" && ok "after force-full the next sync is a full one" ||
  fail "force-full: rc=$rc $(cat "$W/sync2.json")"

# 2. the TLS front
health() { curl -s -o /dev/null -w '%{http_code}' --max-time 10 "$@" "${ANKI_SYNC_TLS_URL}health"; }
[ "$(health --cacert "$ANKI_SYNC_CA")" = 200 ] && ok "the good certificate, with the test CA" || fail "good certificate"
set +e; health > /dev/null; rc=$?; set -e
[ $rc != 0 ] && ok "the good certificate without the test CA: refused (curl $rc)" || fail "trusted without the CA"
for cert in wronghost expired selfsigned; do
  bash $S tls ci $cert > /dev/null
  set +e; health --cacert "$ANKI_SYNC_CA" > /dev/null; rc=$?; set -e
  [ $rc != 0 ] && ok "$cert: refused (curl $rc)" || fail "$cert accepted"
done

# keep-alive: 40 requests on one connection, through the front and directly, with no reconnection
bash $S tls ci good > /dev/null
/opt/venv-anki/bin/python - "$ANKI_SYNC_TLS_PORT" "$ANKI_SYNC_PORT" "$ANKI_SYNC_CA" <<'PY' && ok "40 requests on one keep-alive connection, through the front and directly" || fail "keep-alive"
import http.client, ssl, sys
tls_port, port, ca = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
for conn in (http.client.HTTPSConnection("localhost", tls_port, context=ssl.create_default_context(cafile=ca), timeout=10),
             http.client.HTTPConnection("127.0.0.1", port, timeout=10)):
    conn.connect()
    sock = conn.sock
    for i in range(40):
        conn.request("GET", "/health")
        r = conn.getresponse()
        r.read()
        if r.status != 200 or conn.sock is not sock:
            sys.exit(f"request {i + 1}: status {r.status}, same connection {conn.sock is sock}")
    conn.close()
PY

# 3. the front's interruptions (one curl call per request: curl retries a request once on a fresh
#    connection when a reused one dies, which would hide the drop)
bash $S tls ci good --drop-after-requests 1 > /dev/null
[ "$(health --cacert "$ANKI_SYNC_CA")" = 200 ] && ok "--drop-after-requests 1: the first request passes" || fail "first request"
set +e; code=$(health --cacert "$ANKI_SYNC_CA"); rc=$?; set -e
[ $rc != 0 ] && [ "$code" != 200 ] && ok "the second request is dropped (curl $rc)" || fail "second request passed ($code)"
[ "$(health --cacert "$ANKI_SYNC_CA")" = 200 ] && ok "after the one drop, requests pass again" || fail "no pass after the drop"
bash $S log ci | grep -q '^drop before request 2' && ok "the log names the drop" || fail "no drop in the log"
! bash $S log ci | grep -q -i -E 'anki-sync|host:|content-' && ok "the log holds no header" || fail "a header in the log"
bash $S tls ci good --drop-after-bytes 10 > /dev/null
set +e; health --cacert "$ANKI_SYNC_CA" > /dev/null; rc=$?; set -e
[ $rc != 0 ] && ok "--drop-after-bytes 10: the response is cut (curl $rc)" || fail "response not cut"
[ "$(health --cacert "$ANKI_SYNC_CA")" = 200 ] && ok "after the cut, responses pass again" || fail "no pass after the cut"
WANT=22
[ $pass = $WANT ] || fail "$pass checks passed, $WANT expected"
echo "infra: $pass checks passed"
