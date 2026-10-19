#!/usr/bin/env bash
# host_correctness.sh DRIVER [WORKDIR]: the bridge (through its C test driver, rsl_driver) as the
# "device" against a fresh local official sync server (pinned anki 26.9.3, testinfra/infra.sh),
# with the reference client (Anki's own backend, refclient.py) as the "desktop". Every network
# call goes over TLS to the server's test front (https://localhost:PORT/, its throwaway CA).
# Never AnkiWeb. Prints PASS/FAIL lines and "host_correctness: N passed, M failed"; exit 1 on any
# failure.
#
#   INFRA=.../testinfra/infra.sh NAME=anki-sync-rust-corr bash host_correctness.sh ./rsl_driver
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
DRIVER=$(realpath "${1:?usage: host_correctness.sh DRIVER [WORKDIR]}")
W=${2:-/tmp/rsl-correctness}
INFRA=${INFRA:-/local/home/skerraut/herd-vita-ocr/shared/artifacts/anki-sync/testinfra/infra.sh}
NAME=${NAME:-anki-sync-rust-corr}
PY=${PY:-python3}

pass=0
fail=0
ok() { echo "PASS: $*"; pass=$((pass + 1)); }
bad() { echo "FAIL: $*"; fail=$((fail + 1)); }

rm -rf "$W" "/tmp/anki-sync-srv/$NAME"
mkdir -p "$W/desk" "$W/dev"
"$INFRA" stop "$NAME" >/dev/null 2>&1
timeout 120 "$INFRA" start "$NAME" < /dev/null > "$W/server.env" || { echo "FAIL: server start"; exit 1; }
. "/tmp/anki-sync-srv/$NAME/env"
cd "$W"

ref() { timeout 900 "$INFRA" ref "$NAME" --col "$W/desk/collection.anki2" "$@" < /dev/null 2>> "$W/ref.stderr"; }
# dev ARGS: the device; its stdout (one JSON line) is kept in $out and in driver.stdout
dev() {
    out=$(timeout 900 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "$ANKI_SYNC_TLS_URL" --ca "$ANKI_SYNC_CA" \
          "$@" < /dev/null 2>> "$W/driver.stderr")
    local rc=$?
    echo "$out" >> "$W/driver.stdout"
    echo "  dev $*: rc=$rc $out"
    return $rc
}
field() { $PY -c 'import json,sys; print(json.loads(sys.argv[1])[sys.argv[2]])' "$1" "$2" 2>/dev/null; }
dump_desk() { ref dump > "$W/desk.json"; }
dump_dev() {
    rm -rf "$W/devcopy" && mkdir -p "$W/devcopy"
    cp "$W/dev/collection.anki2" "$W/devcopy/" && cp -r "$W/dev/collection.media" "$W/devcopy/"
    timeout 300 "$INFRA" ref "$NAME" --col "$W/devcopy/collection.anki2" dump < /dev/null > "$W/dev.json" 2>> "$W/ref.stderr"
}
same() { # same LABEL: both dumps equal (the device's from a copy, so the reference client changes nothing)
    dump_desk && dump_dev
    local r
    # col.mod and col.usn: when this side last synced and the server's sync counter then (each sync
    # bumps it), which differ between two clients by who synced last; every object's usn is compared
    r=$($PY "$HERE/compare_dumps.py" "$W/desk.json" "$W/dev.json" --ignore col.mod --ignore col.usn)
    if [ $? -eq 0 ]; then ok "$1: dumps equal ($(echo "$r" | tail -1 | sed 's/^EQUAL: //'))"; else bad "$1: $r"; fi
}
integrity() { # PRAGMA integrity_check through Anki itself (refclient's plain sqlite3 lacks the unicase collation)
    local r
    cp "$HERE/integrity.py" "$W/" 2>/dev/null
    r=$(timeout 120 "$INFRA" py "$W/integrity.py" "$W/devcopy/collection.anki2" < /dev/null 2>&1 | tail -1)
    [ "$r" = ok ] && ok "$1: integrity_check ok" || bad "$1: integrity_check: $r"
}
expect_rc() { # expect_rc WANT LABEL ARGS...: run dev, check its exit status
    local want=$1 label=$2
    shift 2
    dev "$@"
    local rc=$?
    [ "$rc" -eq "$want" ] && ok "$label (exit $rc)" || bad "$label: exit $rc, wanted $want"
}
pic() { $PY -c "import sys,os; open(sys.argv[1],'wb').write(b'\x89PNG\r\n\x1a\n'+os.urandom(int(sys.argv[2])))" "$1" "$2"; }

echo "== server: anki 26.9.3 sync server on $ANKI_SYNC_URL, TLS front $ANKI_SYNC_TLS_URL"
"$DRIVER" --col "$W/dev/v/collection.anki2" counts > /dev/null 2>&1 # creates nothing important
rm -rf "$W/dev/v"

echo "== 1. login"
RSL_PASSWORD="wrong-$ANKI_SYNC_PASS" expect_rc 5 "login with a wrong password is refused (RSL_E_AUTH)" login test
[ ! -e "$W/dev/collection.anki2.hkey" ] && ok "no host key stored after the refused login" || bad "a host key was stored after a refused login"
RSL_PASSWORD="$ANKI_SYNC_PASS" expect_rc 0 "login" login test
mode=$(stat -c %a "$W/dev/collection.anki2.hkey" 2>/dev/null)
[ "$mode" = 600 ] && ok "host key stored, mode 0600 ($(wc -c < "$W/dev/collection.anki2.hkey") bytes)" || bad "host key mode $mode"

echo "== 2. the desktop makes a collection and uploads it"
ref new > /dev/null
for w in 犬:dog 猫:cat 魚:fish 水:water 火:fire; do ref add-basic "${w%%:*}" "${w#*:}" > /dev/null; done
ref add-basic 山 mountain --deck "Japanese::Nature" > /dev/null
ref add-note Basic "Front=空" "Back=sky" --tags "nature vita" > /dev/null
pic "$W/desk_pic1.png" 20000
pic "$W/desk_pic2.png" 70000
ref add-media "$W/desk_pic1.png" "$W/desk_pic2.png" > /dev/null
ref review --count 3 > /dev/null
ref sync --full upload > /dev/null && ok "desktop: first full upload" || bad "desktop: first full upload"

echo "== 3. the device's first sync: a full download"
dev sync --media
rc=$?
[ "$rc" -eq 3 ] && [ "$(field "$out" required)" = 2 ] && [ "$(field "$out" upload_ok)" = 0 ] &&
    [ "$(field "$out" download_ok)" = 1 ] && ok "first sync: full sync required, download only (upload_ok 0)" ||
    bad "first sync: rc $rc $out"
expect_rc 1 "an empty collection's full upload over the server's is refused (RSL_E_ARG)" full-upload --media
ref sync > /dev/null
[ $? -eq 0 ] && ok "the server's collection is unchanged: the desktop's sync needs no full sync" || bad "the desktop's sync after the refused upload"
dev sync --media > /dev/null
expect_rc 0 "full download with media" full-download --media
same "after the full download"
integrity "after the full download"
expect_rc 0 "a sync right after: no changes" sync --media
[ "$(field "$out" required)" = 0 ] && ok "no changes after the full download" || bad "after the full download: $out"

echo "== 4. desktop -> device: add, edit, delete, review, a deck, media; a normal sync"
nid_new=$(ref add-basic 月 moon --deck "Japanese::Sky")
first=$($PY -c 'import json; print(json.load(open("'"$W"'/desk.json"))["notes"][0]["id"])')
second=$($PY -c 'import json; print(json.load(open("'"$W"'/desk.json"))["notes"][1]["id"])')
ref edit "$first" "Back=dog (edited on the desktop)" > /dev/null
ref delete "$second" > /dev/null
ref review --count 2 > /dev/null
pic "$W/desk_pic3.png" 30000
ref add-media "$W/desk_pic3.png" > /dev/null
ref rm-media desk_pic1.png > /dev/null
ref sync > /dev/null && ok "desktop: normal sync" || bad "desktop: normal sync"
expect_rc 0 "device: normal sync with media" sync --media
[ "$(field "$out" required)" = 0 ] && ok "device: the normal sync finished (required 0)" || bad "device: $out"
same "desktop -> device (new note $nid_new, edit, delete, reviews, new deck, media added and removed)"

echo "== 5. device -> desktop: a note with a picture, through the C ABI"
pic "$W/client_shot.jpg" 60000
dev add-media "$W/client_shot.jpg" client_0123456789abcdef.jpg
[ "$(field "$out" name)" = client_0123456789abcdef.jpg ] && ok "device: picture added to the media folder" || bad "device: add-media $out"
dev add-note Basic "Mined" "client.guid-0001" --tags mined "鳥" 'bird<br><img src="client_0123456789abcdef.jpg">'
nid_dev=$(field "$out" note_id)
[ "$(field "$out" duplicate)" = 0 ] && [ -n "$nid_dev" ] && ok "device: note added (id $nid_dev)" || bad "device: add-note $out"
expect_rc 0 "device: normal sync with media" sync --media
ref sync > /dev/null && ok "desktop: normal sync (collection and media)" || bad "desktop: sync"
same "device -> desktop"
$PY - "$W/desk.json" "$W/client_shot.jpg" <<'EOF' && ok "desktop has the device's note (GUID, deck, tag) and its picture (SHA-1 equal)" || bad "desktop lacks the device's note or picture"
import hashlib, json, sys
d = json.load(open(sys.argv[1]))
n = [x for x in d["notes"] if x["guid"] == "client.guid-0001"]
deck = {x["id"]: x["name"] for x in d["decks"]}
cards = [c for c in d["cards"] if n and c["nid"] == n[0]["id"]]
sha = hashlib.sha1(open(sys.argv[2], "rb").read()).hexdigest()
m = [x for x in d["media"] if x["name"] == "client_0123456789abcdef.jpg"]
ok = (len(n) == 1 and n[0]["tags"] == ["mined"] and n[0]["fields"]["Front"] == "鳥"
      and cards and deck[cards[0]["did"]] == "Mined" and m and m[0]["sha1"] == sha)
sys.exit(0 if ok else 1)
EOF

echo "== 6. the same note twice is one note"
dev add-note Basic "Mined" "client.guid-0001" "鳥" "bird again"
[ "$(field "$out" duplicate)" = 1 ] && [ "$(field "$out" note_id)" = "$nid_dev" ] && ok "same GUID: not added, the existing note's id returned (RSL_DUP_GUID)" || bad "same GUID: $out"
dev add-note Basic "Mined" "client.guid-0002" --skip-dup "鳥" "bird from another sentence"
[ "$(field "$out" duplicate)" = 2 ] && [ "$(field "$out" note_id)" = "$nid_dev" ] && ok "same first field with --skip-dup: not added (RSL_DUP_FIRST_FIELD)" || bad "same first field: $out"
dev counts
notes_dev=$(field "$out" notes)
expect_rc 0 "device: sync" sync --media
ref sync > /dev/null
dump_desk
c=$($PY -c 'import json; print(sum(1 for n in json.load(open("'"$W"'/desk.json"))["notes"] if n["fields"].get("Front") == "鳥"))')
[ "$c" = 1 ] && ok "the desktop has exactly one 鳥 note" || bad "the desktop has $c 鳥 notes"

echo "== 7. a schema change on the desktop: full sync required; the device downloads"
# A schema change in Anki changes the collection too (rslib meta.rs compares col.mod before scm):
# refclient's force-full changes scm only, so a note is added with it.
ref force-full > /dev/null
ref add-basic 雨 rain > /dev/null
ref sync > /dev/null
[ $? -eq 3 ] && ok "desktop: after force-full, a full sync is required" || bad "desktop: sync after force-full did not ask for a full sync"
ref sync --full upload > /dev/null && ok "desktop: full upload" || bad "desktop: full upload"
dev sync --media
rc=$?
[ "$rc" -eq 3 ] && [ "$(field "$out" upload_ok)" = 1 ] && [ "$(field "$out" download_ok)" = 1 ] &&
    ok "device: full sync required, either way allowed" || bad "device: rc $rc $out"
expect_rc 0 "device: full download" full-download --media
same "schema change, desktop -> device"

echo "== 8. a schema change, the device uploads: its local change wins"
dev add-note Basic Default "client.guid-0003" "星" "star (added on the device)"
ref force-full > /dev/null
ref add-basic 雪 snow > /dev/null
ref sync --full upload > /dev/null
dev sync --media
[ "$(field "$out" required)" = 2 ] && [ "$(field "$out" upload_ok)" = 1 ] && ok "device: full sync required after the desktop's schema change" || bad "device: $out"
expect_rc 0 "device: full upload with media" full-upload --media
ref sync > /dev/null
[ $? -eq 3 ] && ok "desktop: full sync required after the device's upload" || bad "desktop: no full sync asked after the device's upload"
ref sync --full download > /dev/null && ok "desktop: full download" || bad "desktop: full download"
same "schema change, device -> desktop"
grep -q '"client.guid-0003"' "$W/desk.json" && ok "the desktop has the device's 星 note" || bad "the desktop lacks the device's 星 note"

echo "== 9. interrupted syncs leave the collection as it was; the retry converges"
for i in $(seq 1 3000); do echo "語$i	word $i, a longer back side so the transfer takes a few hundred milliseconds"; done > "$W/bulk.tsv"
cp "$HERE/gen_collection.py" "$W/" && timeout 600 "$INFRA" py "$W/gen_collection.py" --col "$W/desk/collection.anki2" --add-tsv "$W/bulk.tsv" < /dev/null > /dev/null 2>> "$W/ref.stderr"
ref sync > /dev/null
dev counts
before=$out
expect_rc 4 "device: a normal sync of 3,000 new notes cancelled at its second progress call (RSL_E_CANCELLED)" --cancel-kind 1 --cancel-after 2 sync --media
dev counts
[ "$out" = "$before" ] && ok "after the cancel: the device's counts are as before" || bad "after the cancel: $before -> $out"
dump_dev
integrity "after the cancelled normal sync"
expect_rc 0 "device: the retried sync" sync --media
same "after the cancelled sync and its retry"
ref force-full > /dev/null
ref add-basic 風 wind > /dev/null
ref sync --full upload > /dev/null
dev sync --media > /dev/null
dev counts
before=$out
expect_rc 4 "device: a full download cancelled at its first transfer progress call" --cancel-kind 2 --cancel-after 1 full-download --media
dev counts
[ "$out" = "$before" ] && ok "after the cancelled full download: the old collection is intact" || bad "after the cancelled full download: $before -> $out"
dump_dev
integrity "after the cancelled full download"
dev sync --media > /dev/null
expect_rc 0 "device: the retried full download" full-download --media
same "after the cancelled full download and its retry"

echo "== 10. TLS and http"
for cert in wronghost expired selfsigned; do
    "$INFRA" tls "$NAME" "$cert" > /dev/null
    expect_rc 6 "a $cert certificate is refused (RSL_E_TLS)" sync
done
"$INFRA" tls "$NAME" good > /dev/null
out=$(timeout 60 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "$ANKI_SYNC_TLS_URL" sync < /dev/null 2>> "$W/driver.stderr"); rc=$?
echo "$out" >> "$W/driver.stdout"
[ $rc -eq 6 ] && ok "the test CA is not trusted without --ca (built-in roots only): refused (exit 6)" || bad "without --ca: exit $rc $out"
out=$(timeout 60 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "$ANKI_SYNC_TLS_URL" --ca "/tmp/anki-sync-srv/$NAME/certs/otherca.pem" --no-builtin-roots sync < /dev/null 2>> "$W/driver.stderr"); rc=$?
echo "$out" >> "$W/driver.stdout"
[ $rc -eq 6 ] && ok "another CA only (--no-builtin-roots): refused (exit 6)" || bad "other CA: exit $rc $out"
out=$(timeout 60 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "$ANKI_SYNC_URL" --ca "$ANKI_SYNC_CA" sync < /dev/null 2>> "$W/driver.stderr"); rc=$?
echo "$out" >> "$W/driver.stdout"
[ $rc -eq 1 ] && echo "$out" | grep -q 'only https' && ok "http:// is refused (RSL_E_ARG, only https://)" || bad "http://: exit $rc $out"
expect_rc 0 "the good certificate again: sync" sync --media

echo "== 11. no secret in any output"
hkey=$(cat "$W/dev/collection.anki2.hkey")
"$INFRA" logs "$NAME" 100000 > "$W/server.log" 2>&1
for f in driver.stdout driver.stderr; do
    if grep -qF -- "$ANKI_SYNC_PASS" "$W/$f" || grep -qF -- "$hkey" "$W/$f"; then bad "$f has the password or the host key"; else ok "$f: no password, no host key ($(wc -l < "$W/$f") lines)"; fi
done
grep -qF -- "$ANKI_SYNC_PASS" "$W/server.log" && bad "the server log has the password" || ok "the server log has no password"
grep -cF -- "$hkey" "$W/server.log" | sed 's/^/  (server log lines with the host key, the server'"'"'s own logging: /; s/$/)/'

"$INFRA" stop "$NAME" > /dev/null 2>&1
echo "host_correctness: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
