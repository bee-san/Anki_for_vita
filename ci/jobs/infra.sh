#!/usr/bin/env bash
# The tests' infrastructure checks itself (tests/infra), in ci/Dockerfile's image:
# - the pinned official sync server starts, and the reference client syncs through it: a desktop's
#   collection with a note and a media file uploaded, then downloaded by a second desktop, the same
#   notes and media (SHA-1) on both;
# - the TLS front: the good certificate is trusted with the test CA only; the wrong-host, expired and
#   self-signed ones are refused (by curl, as a stand-in client);
# - the front's interruptions: --drop-after-requests drops exactly one request and then lets requests
#   pass; --drop-after-bytes cuts one response; the request log names no header.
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
echo "infra: $pass checks passed"
