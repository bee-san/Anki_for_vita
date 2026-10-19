#!/usr/bin/env bash
# host_correctness.sh DRIVER [WORKDIR]: the bridge (through its C test driver, rsl_driver) as the
# "device" against a fresh local official sync server (tests/infra/server.sh: the pinned anki
# 26.9.3's own server, its TLS front and a throwaway test CA), with the reference client
# (tests/infra/refclient.py, Anki's own backend) as the "desktop". The device talks only to the TLS
# front (https://localhost:PORT/). Never AnkiWeb: the driver and refclient.py refuse any server
# that is not on this machine.
#
# Runs where tests/infra runs: in CI's rslib-host container (ci/Dockerfile.rslib-host), or wherever
# ANKI_PYTHON names a Python with the pinned anki package (glibc 2.35 or newer). heapcount.so is
# taken from DRIVER's directory (engine/rslib/build.sh host puts it there; the ASan build has none:
# its all-heap figure is skipped). Prints PASS/FAIL/SKIP lines and "host_correctness: N passed, M
# failed"; exit 1 on any failure.
#
#   bash engine/rslib/tests/host_correctness.sh build/rslib/host/rsl_driver [WORKDIR]
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
S=$ROOT/tests/infra/server.sh
DRIVER=$(realpath "${1:?usage: host_correctness.sh DRIVER [WORKDIR]}")
HC=$(dirname "$DRIVER")/heapcount.so
W=${2:-${TMPDIR:-/tmp}/rsl-correctness}
NAME=${NAME:-rslib}
PY=${ANKI_PYTHON:-/opt/venv-anki/bin/python}
export ANKI_PYTHON=$PY STATE=$W/srv

pass=0
fail=0
skip=0
ok() { echo "PASS: $*"; pass=$((pass + 1)); }
bad() { echo "FAIL: $*"; fail=$((fail + 1)); }
skipped() { echo "SKIP: $*"; skip=$((skip + 1)); }

rm -rf "$W"
mkdir -p "$W/desk" "$W/dev"
timeout 120 bash "$S" start "$NAME" < /dev/null > "$W/server.env" || { echo "FAIL: server start"; cat "$STATE/$NAME/server.log" 2>/dev/null; exit 1; }
. "$STATE/$NAME/env"
trap 'bash "$S" stop "$NAME" > /dev/null 2>&1' EXIT
cd "$W"

ref() { timeout 900 bash "$S" ref "$NAME" --col "$W/desk/collection.anki2" "$@" < /dev/null 2>> "$W/ref.stderr"; }
# dev ARGS: the device; its stdout (one JSON line) is kept in $out and in driver.stdout. It trusts
# the test CA for localhost only (rsl_config.extra_ca_host), as the app trusts a self-hosted
# server's CA for its host name only.
dev() {
    out=$(timeout 900 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "$ANKI_SYNC_TLS_URL" --ca "$ANKI_SYNC_CA" \
          --ca-host localhost "$@" < /dev/null 2>> "$W/driver.stderr")
    local rc=$?
    echo "$out" >> "$W/driver.stdout"
    echo "  dev $*: rc=$rc $out"
    return $rc
}
field() { python3 -c 'import json,sys; print(json.loads(sys.argv[1])[sys.argv[2]])' "$1" "$2" 2>/dev/null; }
dump_desk() { ref dump > "$W/desk.json"; }
dump_dev() {
    rm -rf "$W/devcopy" && mkdir -p "$W/devcopy"
    cp "$W/dev/collection.anki2" "$W/devcopy/" && cp -r "$W/dev/collection.media" "$W/devcopy/"
    timeout 300 bash "$S" ref "$NAME" --col "$W/devcopy/collection.anki2" dump < /dev/null > "$W/dev.json" 2>> "$W/ref.stderr"
}
same() { # same LABEL: both dumps equal (the device's from a copy, so the reference client changes nothing)
    dump_desk && dump_dev
    local r
    # col.mod and col.usn: when this side last synced and the server's sync counter then (each sync
    # bumps it), which differ between two clients by who synced last; every object's usn is compared
    r=$(python3 "$HERE/compare_dumps.py" "$W/desk.json" "$W/dev.json" --ignore col.mod --ignore col.usn)
    if [ $? -eq 0 ]; then ok "$1: dumps equal ($(echo "$r" | tail -1 | sed 's/^EQUAL: //'))"; else bad "$1: $r"; fi
}
integrity() { # PRAGMA integrity_check of the device's collection, through Anki (refclient copies it first)
    local r
    r=$(timeout 120 bash "$S" ref "$NAME" --col "$W/dev/collection.anki2" integrity < /dev/null 2>&1 | tail -1)
    [ "$r" = ok ] && ok "$1: integrity_check ok" || bad "$1: integrity_check: $r"
}
expect_rc() { # expect_rc WANT LABEL ARGS...: run dev, check its exit status
    local want=$1 label=$2
    shift 2
    dev "$@"
    local rc=$?
    [ "$rc" -eq "$want" ] && ok "$label (exit $rc)" || bad "$label: exit $rc, wanted $want"
}
no_tempfiles() { # rslib's temporary download (new_tempfile_in_parent_of) never stays beside the collection
    local left
    left=$(find "$W/dev" -maxdepth 1 -name '.tmp*' | wc -l)
    [ "$left" = 0 ] && ok "$1: no temporary file left beside the collection" || bad "$1: $left temporary files left"
}
pic() { python3 -c "import sys,os; open(sys.argv[1],'wb').write(b'\x89PNG\r\n\x1a\n'+os.urandom(int(sys.argv[2])))" "$1" "$2"; }
drops() { bash "$S" log "$NAME" | grep -c '^drop' ; }
# metrics LABEL ARGS...: one driver call under heapcount.so with --metrics; sets rust_work and all_work
metrics() {
    local label=$1 m
    shift
    local pre=
    [ -f "$HC" ] && pre=$HC
    m=$(LD_PRELOAD="$pre" timeout 600 "$DRIVER" --metrics --col "$W/dev/collection.anki2" "$@" < /dev/null 2>&1 >> "$W/driver.stdout" |
        grep '^{"metrics"' | tail -1)
    echo "{\"label\":\"$label\",${m#\{}" >> "$W/metrics.jsonl"
    rust_work=$(python3 -c 'import json,sys; m=json.loads(sys.argv[1]); print(m["rust_heap_peak"]-m["rust_heap_before"])' "$m")
    all_work=$(python3 -c 'import json,sys; m=json.loads(sys.argv[1]); print(m["all_heap_peak"]-m["all_heap_before"])' "$m")
    echo "  $label: rust work $rust_work B, all-heap work $all_work B"
}

echo "== server: anki 26.9.3 sync server on $ANKI_SYNC_URL, TLS front $ANKI_SYNC_TLS_URL"
expect_rc 0 "the library is ABI $(grep -m1 '#define RSL_ABI_VERSION' "$HERE/../bridge/include/afv_rslib.h" | awk '{print $3}'), as its header" abi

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
[ "$(field "$out" steps)" = 1 ] && ok "the full download named its integrity check before it ran (RSL_PROGRESS_STEP, RSL_STEP_INTEGRITY)" || bad "full download steps: $out"
same "after the full download"
integrity "after the full download"
no_tempfiles "after the full download"
expect_rc 0 "a sync right after: no changes" sync --media
[ "$(field "$out" required)" = 0 ] && [ -z "$(field "$out" steps)" ] && ok "no changes after the full download, and no step named by a normal sync" || bad "after the full download: $out"

echo "== 4. desktop -> device: add, edit, delete, review, a deck, media; a normal sync"
nid_new=$(ref add-basic 月 moon --deck "Japanese::Sky")
first=$(python3 -c 'import json; print(json.load(open("'"$W"'/desk.json"))["notes"][0]["id"])')
second=$(python3 -c 'import json; print(json.load(open("'"$W"'/desk.json"))["notes"][1]["id"])')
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
dev media-status desk_pic3.png "$W/desk_pic3.png"
[ "$(field "$out" state)" = 1 ] && ok "rsl_media_status: the desktop's synced picture is there with the same bytes (RSL_MEDIA_SAME)" || bad "media-status of a synced file: $out"
dev media-status desk_pic1.png "$W/desk_pic1.png"
[ "$(field "$out" state)" = 0 ] && ok "rsl_media_status: the picture the desktop removed is absent (RSL_MEDIA_ABSENT)" || bad "media-status of a removed file: $out"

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
python3 - "$W/desk.json" "$W/client_shot.jpg" <<'EOF' && ok "desktop has the device's note (GUID, deck, tag) and its picture (SHA-1 equal)" || bad "desktop lacks the device's note or picture"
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
expect_rc 0 "device: sync" sync --media
ref sync > /dev/null
dump_desk
c=$(python3 -c 'import json; print(sum(1 for n in json.load(open("'"$W"'/desk.json"))["notes"] if n["fields"].get("Front") == "鳥"))')
[ "$c" = 1 ] && ok "the desktop has exactly one 鳥 note" || bad "the desktop has $c 鳥 notes"

echo "== 6a. ABI 2: note types (find, get, foreach)"
read -r basic_id cloze_id nt_count < <(python3 -c 'import json; d=json.load(open("'"$W"'/desk.json")); t={n["name"]: n["id"] for n in d["notetypes"]}; print(t["Basic"], t["Cloze"], len(t))')
dev notetype-find 0 Basic
[ "$(field "$out" id)" = "$basic_id" ] && [ "$(field "$out" field_count)" = 2 ] && [ "$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["fields"])' "$out")" = "['Front', 'Back']" ] &&
    ok "rsl_notetype_find by name: the desktop's Basic id, its fields in order" || bad "notetype-find Basic: $out"
dev notetype-find "$basic_id" -
[ "$(field "$out" id)" = "$basic_id" ] && ok "rsl_notetype_find by id" || bad "notetype-find by id: $out"
dev notetype-find 1 basic
[ "$(field "$out" id)" = "$basic_id" ] && ok "rsl_notetype_find: an id the collection lacks falls back to the name, compared without case" || bad "notetype-find fallback: $out"
expect_rc 7 "rsl_notetype_find: no such note type (RSL_E_NOT_FOUND)" notetype-find 1 "No such type"
dev notetype-get "$cloze_id"
[ "$(field "$out" kind)" = 1 ] && [ "$(field "$out" template_count)" = 1 ] && ok "rsl_notetype_get: Cloze is a cloze note type with one card type" || bad "notetype-get Cloze: $out"
dev notetype-get "$basic_id"
[ "$(field "$out" kind)" = 0 ] && [ "$(field "$out" sort_field)" = 0 ] && [ "$(field "$out" field_count)" = 2 ] && ok "rsl_notetype_get: Basic is standard, sort field 0, 2 fields" || bad "notetype-get Basic: $out"
expect_rc 7 "rsl_notetype_get: an id the collection lacks (RSL_E_NOT_FOUND)" notetype-get 1
dev notetypes
python3 - "$W/desk.json" "$out" <<'EOF' && ok "rsl_notetypes_foreach: every note type of the desktop, ids, names and fields in order" || bad "notetypes: $out"
import json, sys
d = json.load(open(sys.argv[1])); o = json.loads(sys.argv[2])
want = sorted((n["id"], n["name"], n["fields"]) for n in d["notetypes"])
got = [(n["id"], n["name"], n["fields"]) for n in o["notetypes"]]
sys.exit(0 if o["rc"] == 0 and got == want and [g[0] for g in got] == sorted(g[0] for g in got) else 1)
EOF

echo "== 6b. ABI 2: a note type from schema-11 JSON, to the desktop by a normal sync"
vocab_id=1792000000001
"$PY" "$HERE/notetype_json.py" "$W/vocab.json" --id $vocab_id > /dev/null
"$PY" "$HERE/notetype_json.py" "$W/vocab2.json" --id $vocab_id --fields Word,Meaning > /dev/null
"$PY" "$HERE/notetype_json.py" "$W/nofields.json" --id 1792000000002 --fields "" > /dev/null
"$PY" "$HERE/notetype_json.py" "$W/nofront.json" --id 1792000000003 --qfmt "no field here" > /dev/null
"$PY" "$HERE/notetype_json.py" "$W/huge.json" --id 1792000000004 --pad 262144 > /dev/null
printf '{"id": 1792000000005, "name": ' > "$W/broken.json"
dev notetype-add "$W/vocab.json"
[ "$(field "$out" id)" = $vocab_id ] && ok "rsl_notetype_add_schema11: added, the JSON's free id kept ($vocab_id)" || bad "notetype-add: $out"
dev notetype-get $vocab_id
[ "$(field "$out" usn)" = -1 ] && [ "$(field "$out" field_count)" = 3 ] && ok "the new note type is marked for the next sync (usn -1)" || bad "notetype-get new: $out"
dev notetype-add "$W/vocab2.json"
vocab2_id=$(field "$out" id)
[ -n "$vocab2_id" ] && [ "$vocab2_id" != $vocab_id ] && ok "the same id again, other fields: a NEW note type (id $vocab2_id)" || bad "notetype-add same id: $out"
dev notetype-find $vocab_id -
[ "$(field "$out" field_count)" = 3 ] && ok "the existing note type is unchanged (3 fields)" || bad "existing note type changed: $out"
dev notetypes
python3 -c 'import json,sys; o=json.loads(sys.argv[1]); n={t["id"]: t["name"] for t in o["notetypes"]}; sys.exit(0 if n[int(sys.argv[2])] == "AFV Vocab" and n[int(sys.argv[3])] == "AFV Vocab+" else 1)' "$out" $vocab_id "$vocab2_id" &&
    ok "a name in use gets rslib's \"+\" (AFV Vocab, AFV Vocab+)" || bad "names: $out"
for f in nofields:"no fields" nofront:"a front template naming no field" huge:"over 256 KiB" broken:"not JSON"; do
    expect_rc 1 "rsl_notetype_add_schema11 refuses ${f#*:} (RSL_E_ARG)" notetype-add "$W/${f%%:*}.json"
done
dev counts
[ "$(field "$out" notetypes)" = $((nt_count + 2)) ] && ok "the refused definitions added nothing ($((nt_count + 2)) note types)" || bad "note types after the refusals: $out"
dev add-note - Mined vocab.guid-0001 --ntid $vocab_id "単語" "たんご" "word"
[ "$(field "$out" duplicate)" = 0 ] && ok "a note of the new note type, found by notetype_id" || bad "add-note --ntid: $out"
expect_rc 0 "device: normal sync" sync --media
[ "$(field "$out" required)" = 0 ] && ok "the new note types needed no full sync (required 0)" || bad "sync after notetype-add: $out"
ref sync > /dev/null
[ $? -eq 0 ] && ok "desktop: a normal sync, no full sync asked" || bad "desktop: the sync after the new note types asked for a full sync"
same "new note types, device -> desktop"
python3 - "$W/desk.json" $vocab_id <<'EOF' && ok "the desktop has AFV Vocab (the same id, Word/Reading/Meaning) and its note's fields by name" || bad "the desktop lacks the note type or its note"
import json, sys
d = json.load(open(sys.argv[1])); vid = int(sys.argv[2])
t = [n for n in d["notetypes"] if n["id"] == vid]
n = [x for x in d["notes"] if x["guid"] == "vocab.guid-0001"]
sys.exit(0 if t and t[0]["name"] == "AFV Vocab" and t[0]["fields"] == ["Word", "Reading", "Meaning"] and n
         and n[0]["mid"] == vid and n[0]["fields"] == {"Word": "単語", "Reading": "たんご", "Meaning": "word"} else 1)
EOF
dev notetype-get $vocab_id
[ "$(field "$out" usn)" -ge 0 ] 2>/dev/null && ok "after the sync the note type is no longer pending (usn $(field "$out" usn))" || bad "notetype usn after sync: $out"

echo "== 6c. ABI 2: notes_foreach, created times, media status, collection info"
dev notes "$basic_id" --out "$W/notes_basic.txt"
python3 - "$W/desk.json" "$W/notes_basic.txt" "$basic_id" "$out" <<'EOF' && ok "rsl_notes_foreach: the Basic notes in id order, id, GUID and fields joined by 0x1F, as the desktop has them" || bad "notes: $out"
import json, sys
d = json.load(open(sys.argv[1])); ntid = int(sys.argv[3])
order = {n["id"]: n["fields"] for n in d["notetypes"]}[ntid]
want = "".join(f"{n['id']}\t{n['guid']}\t" + "\x1f".join(n["fields"][f] for f in order) + "\n"
               for n in sorted(d["notes"], key=lambda n: n["id"]) if n["mid"] == ntid)
got = open(sys.argv[2], encoding="utf-8").read()
o = json.loads(sys.argv[4])
sys.exit(0 if got == want and o["count"] == want.count("\n") and o["count"] > 0 else 1)
EOF
dev notes 0
total=$(python3 -c 'import json; print(len(json.load(open("'"$W"'/desk.json"))["notes"]))')
[ "$(field "$out" count)" = "$total" ] && ok "rsl_notes_foreach(0): every note ($total)" || bad "notes 0: $out (want $total)"
expect_rc 4 "rsl_notes_foreach: a nonzero return stops it (RSL_E_CANCELLED)" notes 0 --stop-after 2
[ "$(field "$out" count)" = 2 ] && ok "  ... after exactly 2 notes" || bad "stop-after: $out"
dev notes 1
[ "$(field "$out" count)" = 0 ] && [ "$(field "$out" rc)" = 0 ] && ok "rsl_notes_foreach of a note type the collection lacks: no note, RSL_OK" || bad "notes 1: $out"
expect_rc 0 "a call into the bridge from inside a callback is refused (RSL_E_STATE), the walk stops" reenter 0
metrics notes-small --cache-kib 2048 notes 0
small_rust=$rust_work small_all=$all_work
dev col-info
mod0=$(field "$out" mod) usn0=$(field "$out" usn)
dump_dev
python3 -c 'import json,sys; c=json.load(open(sys.argv[1]))["col"]; sys.exit(0 if c["mod"] == int(sys.argv[2]) and c["usn"] == int(sys.argv[3]) else 1)' "$W/dev.json" "$mod0" "$usn0" &&
    ok "rsl_collection_info: col.mod $mod0 and col.usn $usn0, as Anki reads them" || bad "col-info: $mod0 $usn0, Anki: $(python3 -c 'import json; print(json.load(open("'"$W"'/dev.json"))["col"])')"
dev add-note Basic Mined created.guid-0001 --created 1700000000 "時" "time, created 2023-11-14"
nid_c1=$(field "$out" note_id)
[ "$nid_c1" = 1700000000000 ] && ok "rsl_note.created: note id = created * 1000" || bad "created: $out"
dev add-note - Mined created.guid-0002 --ntid "$basic_id" --created 1700000000 "分" "minute, same second"
[ "$(field "$out" note_id)" = 1700000000001 ] && ok "  ... the next note of the same second gets the next free id" || bad "created twice: $out"
future=$(( $(date +%s) + 86400 ))
dev add-note Basic Mined created.guid-0003 --created $future "明日" "tomorrow"
nid_f=$(field "$out" note_id)
[ -n "$nid_f" ] && [ "$nid_f" -le $(( ($(date +%s) + 60) * 1000 )) ] && ok "  ... a creation time in the future becomes now" || bad "created in the future: $out"
expect_rc 7 "rsl_note.notetype_id the collection lacks (RSL_E_NOT_FOUND)" add-note - Mined created.guid-0004 --ntid 1 x
# a stop (SIGKILL) at any moment of an add with a creation time leaves the note with its final id
# (created * 1000 and on) or nothing: the deck, the note and the id are one transaction. The kills
# sweep a whole driver run, from its start to its end; a correct bridge cannot fail this check.
t0=$(date +%s%N)
"$DRIVER" --col "$W/dev/collection.anki2" add-note Basic "Kill::Deck0" kill.guid-0000 --created 1700000100 "殺0" "kill 0" < /dev/null > /dev/null 2>&1
span_us=$(( ($(date +%s%N) - t0) / 1000 ))
for i in $(seq 1 24); do
    us=$(( span_us * i / 24 ))
    printf -v d '%d.%06d' $((us / 1000000)) $((us % 1000000))
    "$DRIVER" --col "$W/dev/collection.anki2" add-note Basic "Kill::Deck$i" "kill.guid-$(printf %04d "$i")" --created 1700000100 \
        "殺$i" "kill $i" < /dev/null > /dev/null 2>&1 &
    p=$!
    sleep "$d"
    kill -9 "$p" 2> /dev/null
    wait "$p" 2> /dev/null
done
echo "  (a driver run took $span_us us; the kills fell from 1/24 to 24/24 of that after each start)"
dev notes 0 --out "$W/notes_killed.txt"
python3 - "$W/notes_killed.txt" <<'EOF' && ok "a sweep of 24 SIGKILLs over an add with a creation time: each left no note or the note with its final id, as $(cat "$W/kills.txt")" || bad "a killed add left a note with another id: $(cat "$W/kills.txt")"
import sys
found = {}
for line in open(sys.argv[1], encoding="utf-8"):
    nid, guid, _ = line.rstrip("\n").split("\t", 2)
    if guid.startswith("kill.guid-"):
        found.setdefault(guid, []).append(int(nid))
exact = sum(1 for g, ids in found.items() if len(ids) == 1 and ids[0] // 1000 == 1700000100 and g != "kill.guid-0000")
bad = [g for g, ids in found.items() if len(ids) != 1 or ids[0] // 1000 != 1700000100]
absent = 24 - exact - sum(1 for g in bad if g != "kill.guid-0000")
open(sys.argv[1].rsplit("/", 1)[0] + "/kills.txt", "w").write(f"{absent} stopped before the add, {exact} after it, {len(bad)} wrong")
sys.exit(0 if not bad and "kill.guid-0000" in found else 1)
EOF
integrity "after the killed adds"
dev col-info
[ "$(field "$out" mod)" -gt "$mod0" ] && ok "rsl_collection_info: col.mod moved on after the adds" || bad "col-info after adds: $out (was $mod0)"
expect_rc 0 "device: sync" sync --media
ref sync > /dev/null
same "created times, device -> desktop"
python3 - "$W/desk.json" <<'EOF' && ok "the desktop has the notes with ids 1700000000000/1 and mod 1700000000" || bad "the desktop's created notes differ"
import json, sys
d = json.load(open(sys.argv[1]))
n = {x["guid"]: x for x in d["notes"]}
sys.exit(0 if n["created.guid-0001"]["id"] == 1700000000000 and n["created.guid-0001"]["mod"] == 1700000000
         and n["created.guid-0002"]["id"] == 1700000000001 else 1)
EOF
dev media-status client_0123456789abcdef.jpg "$W/client_shot.jpg"
[ "$(field "$out" state)" = 1 ] && ok "rsl_media_status: same name, same bytes (RSL_MEDIA_SAME)" || bad "media-status same: $out"
dev media-status CLIENT_0123456789ABCDEF.JPG "$W/client_shot.jpg"
[ "$(field "$out" state)" = 1 ] && ok "  ... the name in capitals finds the file as rsl_add_media would (lower case)" || bad "media-status capitals: $out"
pic "$W/other.jpg" 100
dev media-status client_0123456789abcdef.jpg "$W/other.jpg"
[ "$(field "$out" state)" = 2 ] && ok "rsl_media_status: same name, other bytes (RSL_MEDIA_DIFFERENT)" || bad "media-status different: $out"
dev media-status never_added.jpg "$W/other.jpg"
[ "$(field "$out" state)" = 0 ] && ok "rsl_media_status: a name not there (RSL_MEDIA_ABSENT)" || bad "media-status absent: $out"
expect_rc 1 "rsl_media_status: a name empty in Anki's normal form (RSL_E_ARG)" media-status '[]' "$W/other.jpg"
dev media-sha1 client_0123456789abcdef.jpg
[ "$(field "$out" present)" = 1 ] && [ "$(field "$out" sha1)" = "$(sha1sum < "$W/client_shot.jpg" | cut -c1-40)" ] && ok "rsl_media_sha1: present, the file's SHA-1" || bad "media-sha1: $out"
dev media-sha1 never_added.jpg
[ "$(field "$out" present)" = 0 ] && ok "rsl_media_sha1: absent" || bad "media-sha1 absent: $out"
chmod a-w "$W/dev/collection.media"
dev add-media "$W/other.jpg" private_name_0001.jpg
rc=$?
chmod u+w "$W/dev/collection.media"
[ $rc -eq 1 ] && [ "$(field "$out" rc)" = -14 ] && ! echo "$out" | grep -q -e private_name_0001 -e collection.media &&
    ok "a file error (a read-only media folder) is RSL_E_IO, and its message names no file or path" || bad "add-media to a read-only folder: rc $rc $out"

echo "== 7. a schema change on the desktop: full sync required; the device downloads"
# refclient's force-full changes the schema and the collection (rslib's meta.rs compares col.mod
# before scm); the note added after it is a desktop change for the dumps to compare.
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
[ "$(field "$out" steps)" = 2 ] && ok "the full upload named its VACUUM before it ran (RSL_PROGRESS_STEP, RSL_STEP_OPTIMIZE)" || bad "full upload steps: $out"
ref sync > /dev/null
[ $? -eq 3 ] && ok "desktop: full sync required after the device's upload" || bad "desktop: no full sync asked after the device's upload"
ref sync --full download > /dev/null && ok "desktop: full download" || bad "desktop: full download"
same "schema change, device -> desktop"
grep -q '"client.guid-0003"' "$W/desk.json" && ok "the desktop has the device's 星 note" || bad "the desktop lacks the device's 星 note"

echo "== 9. interrupted syncs leave the collection as it was; the retry converges"
# 8,000 notes, so that the sync lasts well past its second progress call (100 ms apart) even on a
# fast, idle machine
for i in $(seq 1 8000); do echo "語$i	word $i, a longer back side so the transfer takes a few hundred milliseconds"; done > "$W/bulk.tsv"
timeout 600 "$PY" "$HERE/gen_collection.py" --col "$W/desk/collection.anki2" --add-tsv "$W/bulk.tsv" < /dev/null > /dev/null 2>> "$W/ref.stderr"
ref sync > /dev/null
dev counts
before=$out
expect_rc 4 "device: a normal sync of 8,000 new notes cancelled at its second progress call (RSL_E_CANCELLED)" --cancel-kind 1 --cancel-after 2 sync --media
dev counts
[ "$out" = "$before" ] && ok "after the cancel: the device's counts are as before" || bad "after the cancel: $before -> $out"
integrity "after the cancelled normal sync"
expect_rc 0 "device: the retried sync" sync --media
same "after the cancelled sync and its retry"
metrics notes-8k --cache-kib 2048 notes 0
[ "$rust_work" -lt 65536 ] && [ "$small_rust" -lt 65536 ] && ok "rsl_notes_foreach holds one row at a time: the bridge's own heap work $small_rust B at $total notes, $rust_work B at 8,000 more" || bad "notes_foreach rust work: $small_rust -> $rust_work B"
if [ ! -f "$HC" ]; then
    skipped "  ... all heap work: heapcount.so is not used with this build (ASan's runtime must be loaded first)"
elif [ "$all_work" -lt $((3 * 1048576)) ]; then ok "  ... all heap work with a 2 MiB SQLite cache: $small_all B -> $all_work B (bounded by the cache)"
else bad "notes_foreach all-heap work: $all_work B"; fi
ref force-full > /dev/null
ref add-basic 風 wind > /dev/null
ref sync --full upload > /dev/null
dev sync --media > /dev/null
dev counts
before=$out
expect_rc 4 "device: a full download cancelled at its first transfer progress call" --cancel-kind 2 --cancel-after 1 full-download --media
dev counts
[ "$out" = "$before" ] && ok "after the cancelled full download: the old collection is intact" || bad "after the cancelled full download: $before -> $out"
integrity "after the cancelled full download"
no_tempfiles "after the cancelled full download"
bash "$S" tls "$NAME" good --drop-after-bytes 20000 > /dev/null
d0=$(drops)
dev full-download --media
rc=$?
[ "$rc" -eq 1 ] && [ "$(field "$out" rc)" = -4 ] && [ "$(drops)" -gt "$d0" ] && ok "a full download whose response is cut after 20,000 bytes fails as a network error (RSL_E_NETWORK)" || bad "cut full download: rc $rc $out"
bash "$S" tls "$NAME" good > /dev/null
dev counts
[ "$out" = "$before" ] && ok "after the cut full download: the old collection is intact" || bad "after the cut: $before -> $out"
integrity "after the cut full download"
no_tempfiles "after the cut full download"
dev sync --media > /dev/null
expect_rc 0 "device: the retried full download" full-download --media
same "after the cancelled and the cut full download, and the retry"

echo "== 9a. a cancel at a long step (RSL_PROGRESS_STEP) stops before it"
ref force-full > /dev/null
ref add-basic 霧 fog > /dev/null
ref sync --full upload > /dev/null
dev sync --media > /dev/null
dev counts
before=$out
expect_rc 4 "a full download cancelled when its integrity check is named" --cancel-kind 4 --cancel-after 1 full-download --media
dev counts
[ "$out" = "$before" ] && ok "  ... the old collection is intact" || bad "after the cancel at the integrity check: $before -> $out"
integrity "after the cancel at the integrity check"
no_tempfiles "after the cancel at the integrity check"
expect_rc 0 "device: the retried full download" full-download --media
same "after the cancel at the integrity check and the retry"
dev add-note Basic Default up.guid-0001 "霜" "frost (on the device)"
ref force-full > /dev/null
ref add-basic 露 dew > /dev/null
ref sync --full upload > /dev/null
dev sync --media > /dev/null
dev col-info
info_before=$out
dev counts
before=$out
expect_rc 4 "a full upload cancelled when its VACUUM is named" --cancel-kind 4 --cancel-after 1 full-upload --media
dev counts
c_after=$out
dev col-info
[ "$c_after" = "$before" ] && [ "$out" = "$info_before" ] && ok "  ... the device's collection is untouched (counts, col.mod, col.usn)" || bad "after the cancel at VACUUM: $before $info_before -> $c_after $out"
ref sync > /dev/null
[ $? -eq 0 ] && ok "  ... the server's collection is unchanged: the desktop needs no full sync" || bad "the desktop's sync after the cancelled upload"
expect_rc 0 "device: the retried full upload" full-upload --media
ref sync > /dev/null
[ $? -eq 3 ] && ref sync --full download > /dev/null && ok "desktop: full download of the device's upload" || bad "desktop after the retried upload"
same "after the cancel at VACUUM and the retry"

echo "== 9b. a normal sync dropped at each request converges, with no duplicate note"
dev add-note Basic Default drop.guid-0001 "嵐" "storm (on the device)"
ref add-basic 雷 thunder > /dev/null
ref sync > /dev/null
n=0
fails=0
while [ $n -le 30 ]; do
    bash "$S" tls "$NAME" good --drop-after-requests $n > /dev/null
    d0=$(drops)
    dev sync --media
    rc=$?
    if [ "$(drops)" = "$d0" ]; then
        [ "$rc" -eq 0 ] && ok "a sync dropped before each of its requests 1..$n failed as a network error each time (RSL_E_NETWORK, $fails times), and the next one completed" || bad "the undropped sync: rc $rc $out"
        break
    fi
    [ "$rc" -eq 1 ] && [ "$(field "$out" rc)" = -4 ] && fails=$((fails + 1)) || bad "the sync dropped before request $((n + 1)): exit $rc $out"
    n=$((n + 1))
done
[ $n -gt 30 ] && bad "a sync never completed within 30 drops"
bash "$S" tls "$NAME" good > /dev/null
integrity "after the dropped syncs"
ref sync > /dev/null
same "after a drop at each request"
python3 - "$W/desk.json" <<'EOF' && ok "exactly one 嵐 and one 雷 note on both sides" || bad "duplicate or missing notes after the drops"
import json, sys
d = json.load(open(sys.argv[1]))
c = lambda w: sum(1 for n in d["notes"] if n["fields"].get("Front") == w)
sys.exit(0 if c("嵐") == 1 and c("雷") == 1 else 1)
EOF

echo "== 10. TLS and http"
for cert in wronghost expired selfsigned; do
    bash "$S" tls "$NAME" "$cert" > /dev/null
    expect_rc 6 "the $cert certificate is refused (RSL_E_TLS)" sync
done
bash "$S" tls "$NAME" good > /dev/null
out=$(timeout 60 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "$ANKI_SYNC_TLS_URL" sync < /dev/null 2>> "$W/driver.stderr"); rc=$?
echo "$out" >> "$W/driver.stdout"
[ $rc -eq 6 ] && ok "the test CA is not trusted without --ca (built-in roots only): refused (exit 6)" || bad "without --ca: exit $rc $out"
out=$(timeout 60 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "$ANKI_SYNC_TLS_URL" --ca "$ANKI_SYNC_DIR/certs/otherca.pem" --no-builtin-roots sync < /dev/null 2>> "$W/driver.stderr"); rc=$?
echo "$out" >> "$W/driver.stdout"
[ $rc -eq 6 ] && ok "another CA only (--no-builtin-roots): refused (exit 6)" || bad "other CA: exit $rc $out"
out=$(timeout 60 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "$ANKI_SYNC_URL" --ca "$ANKI_SYNC_CA" sync < /dev/null 2>> "$W/driver.stderr"); rc=$?
echo "$out" >> "$W/driver.stdout"
[ $rc -eq 1 ] && echo "$out" | grep -q 'only https' && ok "http:// is refused (RSL_E_ARG, only https://)" || bad "http://: exit $rc $out"
# the extra CA for one host name only (rsl_config.extra_ca_host)
tls_try() { # tls_try ARGS...: one sync with the given TLS options; sets out and rc
    out=$(timeout 60 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "$ANKI_SYNC_TLS_URL" "$@" sync < /dev/null 2>> "$W/driver.stderr"); rc=$?
    echo "$out" >> "$W/driver.stdout"
    echo "  tls $*: rc=$rc $out"
}
tls_try --ca "$ANKI_SYNC_CA" --ca-host other.invalid
[ $rc -eq 6 ] && ok "the test CA given for another host name only: localhost's certificate refused (exit 6)" || bad "CA for another host: exit $rc $out"
tls_try --ca "$ANKI_SYNC_CA" --ca-host other.invalid --no-builtin-roots
[ $rc -eq 6 ] && ok "  ... and with no built-in roots, any other host has no root at all (exit 6)" || bad "CA for another host, no built-in roots: exit $rc $out"
tls_try --ca "$ANKI_SYNC_CA" --ca-host LocalHost.
[ $rc -eq 0 ] && ok "the host name compares without letter case or a trailing dot (LocalHost.)" || bad "CA host LocalHost.: exit $rc $out"
tls_try --ca "$ANKI_SYNC_CA" --ca-host sync.ankiweb.net
[ $rc -eq 1 ] && [ "$(field "$out" op)" = new ] && echo "$out" | grep -q AnkiWeb && ok "extra roots for an AnkiWeb host name are refused by rsl_new (RSL_E_ARG)" || bad "CA host sync.ankiweb.net: exit $rc $out"
tls_try --ca "$ANKI_SYNC_CA"
[ $rc -eq 0 ] && ok "without extra_ca_host the extra CA serves every host (tests; the app always names its host)" || bad "CA without a host: exit $rc $out"
tls_try --old-config --ca "$ANKI_SYNC_CA" --ca-host other.invalid
[ $rc -eq 0 ] && ok "a caller built with the 0.2.0 header (smaller rsl_config): extra_ca_host is not read" || bad "old config size: exit $rc $out"
# the extra roots as the bytes the caller checked (rsl_config.extra_ca_pem_data), not a path read later
tls_try --ca-bytes "$ANKI_SYNC_CA" --ca-host localhost
[ $rc -eq 0 ] && ok "the extra roots given as bytes (extra_ca_pem_data): trusted for their host" || bad "CA as bytes: exit $rc $out"
tls_try --ca-bytes "$ANKI_SYNC_DIR/certs/otherca.pem" --ca-host localhost
[ $rc -eq 6 ] && ok "  ... another CA's bytes: refused (exit 6)" || bad "other CA as bytes: exit $rc $out"
tls_try --ca "$ANKI_SYNC_CA" --ca-bytes "$ANKI_SYNC_CA" --ca-host localhost
[ $rc -eq 1 ] && [ "$(field "$out" op)" = new ] && ok "  ... a path and bytes both given: rsl_new refuses (RSL_E_ARG)" || bad "path and bytes: exit $rc $out"
tls_try --config-0.2.1 --ca-bytes "$ANKI_SYNC_CA" --ca-host localhost
[ $rc -eq 1 ] && [ "$(field "$out" op)" = new ] && ok "  ... a caller built with the 0.2.1 header: the bytes are not read (extra_ca_host alone is refused)" || bad "0.2.1 config size: exit $rc $out"
timeout 10 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint https://sync.ankiweb.net/ sync < /dev/null > /dev/null 2>&1; rc=$?
[ $rc -eq 2 ] && ok "the test driver refuses a server that is not on this machine (AnkiWeb's name), before any request" || bad "the driver took a remote endpoint: exit $rc"
expect_rc 0 "the good certificate again: sync" sync --media

echo "== 10a. a server's redirect (308) to another host name: the extra CA does not follow it"
# redirector.py answers every request with 308 to the real TLS front under another host name
# (127.0.0.1: the good certificate is for localhost and 127.0.0.1); rslib follows a 308 at
# /sync/meta itself and reports the new endpoint
rport=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')
python3 "$HERE/redirector.py" --listen "127.0.0.1:$rport" --cert "$ANKI_SYNC_DIR/certs/good.pem" --key "$ANKI_SYNC_DIR/certs/good.key" \
    --to "https://127.0.0.1:$ANKI_SYNC_TLS_PORT/" --log "$W/redirect.log" > "$W/redirector.out" 2>&1 < /dev/null &
rpid=$!
for _ in $(seq 1 100); do python3 -c "import socket,sys; s=socket.socket(); sys.exit(s.connect_ex(('127.0.0.1',$rport)))" 2>/dev/null && break; sleep 0.1; done
redir() { # redir ARGS...: a normal sync through the redirector; sets out and rc
    out=$(timeout 60 "$DRIVER" --col "$W/dev/collection.anki2" --endpoint "https://localhost:$rport/" "$@" sync < /dev/null 2>> "$W/driver.stderr"); rc=$?
    echo "$out" >> "$W/driver.stdout"
    echo "  redirect $*: rc=$rc $out"
}
redir --ca "$ANKI_SYNC_CA"
[ $rc -eq 0 ] && [ "$(field "$out" new_endpoint)" = "https://127.0.0.1:$ANKI_SYNC_TLS_PORT/" ] &&
    ok "control: with the test CA for every host, the device follows the 308 and reports the new endpoint" || bad "redirect, CA for every host: exit $rc $out"
r0=$(grep -c '^308' "$W/redirect.log" 2>/dev/null)
redir --ca "$ANKI_SYNC_CA" --ca-host localhost
r1=$(grep -c '^308' "$W/redirect.log" 2>/dev/null)
[ $rc -eq 6 ] && [ "$r1" -gt "$r0" ] && echo "$out" | grep -q UnknownIssuer &&
    ok "with the test CA for localhost only, the redirect was served and its host (127.0.0.1) got the built-in roots only: refused (RSL_E_TLS)" ||
    bad "redirect, CA for localhost only: exit $rc, redirects $r0 -> $r1, $out"
kill "$rpid" 2> /dev/null
wait "$rpid" 2> /dev/null
# a 308 to plain http:// (the server itself, behind the TLS front): never followed
python3 "$HERE/redirector.py" --listen "127.0.0.1:$rport" --cert "$ANKI_SYNC_DIR/certs/good.pem" --key "$ANKI_SYNC_DIR/certs/good.key" \
    --to "http://127.0.0.1:$ANKI_SYNC_PORT/" --log "$W/redirect.log" > "$W/redirector.out" 2>&1 < /dev/null &
rpid=$!
for _ in $(seq 1 100); do python3 -c "import socket,sys; s=socket.socket(); sys.exit(s.connect_ex(('127.0.0.1',$rport)))" 2>/dev/null && break; sleep 0.1; done
r0=$(grep -c '^308' "$W/redirect.log" 2>/dev/null)
redir --ca "$ANKI_SYNC_CA" --ca-host localhost
r1=$(grep -c '^308' "$W/redirect.log" 2>/dev/null)
[ $rc -ne 0 ] && [ "$r1" -gt "$r0" ] && [ "$(field "$out" new_endpoint)" = "" ] &&
    ok "a 308 to http:// is not followed: the sync fails (exit $rc) and reports no new endpoint" || bad "redirect to http://: exit $rc, redirects $r0 -> $r1, $out"
kill "$rpid" 2> /dev/null
wait "$rpid" 2> /dev/null
dev counts
[ "$(field "$out" rc)" = 0 ] && ok "  ... and the device's collection is still usable" || bad "after the redirects: $out"

echo "== 11. no secret in any output"
hkey=$(cat "$W/dev/collection.anki2.hkey")
for f in driver.stdout driver.stderr; do
    if grep -qF -- "$ANKI_SYNC_PASS" "$W/$f" || grep -qF -- "$hkey" "$W/$f"; then bad "$f has the password or the host key"; else ok "$f: no password, no host key ($(wc -l < "$W/$f") lines)"; fi
done
grep -qF -- "$ANKI_SYNC_PASS" "$ANKI_SYNC_DIR/server.log" && bad "the server log has the password" || ok "the server log has no password"
echo "  (server log lines with the host key, the server's own logging: $(grep -cF -- "$hkey" "$ANKI_SYNC_DIR/server.log"))"
bash "$S" log "$NAME" > "$W/front.log"
if grep -qF -- "$hkey" "$W/front.log" || grep -qF -- "$ANKI_SYNC_PASS" "$W/front.log"; then bad "the TLS front's log has a secret"; else ok "the TLS front's request log: no password, no host key ($(wc -l < "$W/front.log") lines)"; fi

echo "host_correctness: $pass passed, $fail failed$( [ $skip -gt 0 ] && echo ", $skip skipped")"
[ "$fail" -eq 0 ]
