#!/usr/bin/env bash
# tests/engine/measure.sh AFV_SYNC HEAPCOUNT_SO [WORKDIR]: the whole engine's memory and time on the
# host, for docs/engine.md. A fresh local official sync server (tests/infra/server.sh), and a desktop
# collection of N notes (default 50,000) made by engine/rslib/tests/gen_collection.py. The notes are
# Basic ones shaped like mined notes, with 20 MB of media in 340 files. Then:
#   - sign-in;
#   - a normal sync, which says a full sync is needed;
#   - the full download with its media. It then takes an inbox of 200 notes (100 with a 100 KB media
#     file each, every one with a duplicate_check), sends them, and writes a duplicate index of every
#     Basic note;
#   - a normal sync with 20 new desktop notes.
# afv-sync (a build without sanitizers) runs under engine/rslib/driver/heapcount.so, which counts
# every malloc'd byte: the bridge's Rust, SQLite, zstd and rustls. Each call reports:
#   - the C layer's arena peak;
#   - the bridge's own heap peak (Rust only);
#   - malloc's peak;
#   - the process's peak RSS.
# Writes WORKDIR/measure.jsonl and prints it. Runs where tests/infra runs (CI's container). Never
# AnkiWeb.
set -euo pipefail
AFV_SYNC=$(realpath "${1:?usage: measure.sh AFV_SYNC HEAPCOUNT_SO [WORKDIR]}")
HC=$(realpath "${2:?heapcount.so}")
W=${3:-${TMPDIR:-/tmp}/afv-measure}
N=${N:-50000}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
S=$ROOT/tests/infra/server.sh
PY=${ANKI_PYTHON:-/opt/venv-anki/bin/python}
export STATE=$W/srv
rm -rf "$W"
mkdir -p "$W"
eval "$(bash "$S" start measure)"
trap 'bash "$S" stop measure > /dev/null 2>&1' EXIT
bash "$S" tls measure good > /dev/null
D=$W/desk/collection.anki2
mkdir -p "$(dirname "$D")"
"$PY" "$ROOT/engine/rslib/tests/gen_collection.py" --col "$D" --notes "$N" --media-mb 20 --media-files 340 > "$W/gen.json"
bash "$S" ref measure --col "$D" sync --full upload > /dev/null
V=$W/vita
mkdir -p "$V/private" "$V/index" "$V/inbox/meas/media"
cp "$ANKI_SYNC_CA" "$V/private/extra_roots.pem"
SHA=$(sha256sum < "$V/private/extra_roots.pem" | cut -c1-64)
python3 - "$V" <<'EOF'
import json, os, sys, random
v = sys.argv[1]
rng = random.Random(1)
for i in range(200):
    note = {"v": 1, "id": "m%04d" % i, "notetype": {"name": "Basic"}, "deck": "Vita::Measure",
            "fields": {"Front": "測定%d" % i, "Back": "そくてい %d" % i}, "created": 1792399000 + i,
            "duplicate_check": {"fields": ["Front", "Back"]}}
    if i % 2 == 0:
        name = "meas_%04d.jpg" % i
        with open(os.path.join(v, "inbox/meas/media", name), "wb") as f:
            f.write(bytes(rng.getrandbits(8) for _ in range(100 * 1024)))
        note["media"] = [name]
        note["fields"]["Back"] += '<img src="%s">' % name
    with open(os.path.join(v, "inbox/meas", note["id"] + ".json"), "w") as f:
        json.dump(note, f, ensure_ascii=False)
with open(os.path.join(v, "index/meas.request.json"), "w") as f:
    json.dump({"v": 1, "notetypes": ["Basic"], "key": "Front", "reading": "Back"}, f)
EOF
: > "$W/measure.jsonl"
run() { # run LABEL ARGS...: one afv-sync call under heapcount.so; its --measure line to measure.jsonl
    local label=$1 out
    shift
    out=$(LD_PRELOAD=$HC timeout 3600 "$AFV_SYNC" --root "$V" "$@" --measure < /dev/null 2>> "$W/stderr.txt" | tail -1) || true
    echo "{\"label\":\"$label\",\"notes\":$N,${out#\{}" >> "$W/measure.jsonl"
}
ANKI_SYNC_PASS=$ANKI_SYNC_PASS run sign-in sign-in --server "$ANKI_SYNC_TLS_URL" --user "$ANKI_SYNC_USER" --trust-roots "$SHA"
run normal_full_needed sync
run full_download_inbox_index sync --download
for i in $(seq 1 20); do echo "desk$i	new"; done > "$W/new.tsv"
"$PY" "$ROOT/engine/rslib/tests/gen_collection.py" --col "$D" --add-tsv "$W/new.tsv" > /dev/null
bash "$S" ref measure --col "$D" sync > /dev/null
run normal_20_new sync
python3 - "$V" "$W/measure.jsonl" <<'EOF'
import json, sys
v, path = sys.argv[1], sys.argv[2]
rows = [json.loads(l) for l in open(path)]
print("label                       rc  seconds  arena_peak  bridge_heap  malloc_peak  peak_rss")
for r in rows:
    m = r.get("measure", {})
    print("%-26s %3s %8.2f %11d %12d %12d %8d KiB" % (r["label"], m.get("rc"), m.get("seconds", 0), m.get("arena_peak", 0),
          m.get("bridge_heap_peak", 0), m.get("malloc_peak", 0), m.get("peak_rss_kb", 0)))
st = json.load(open(v + "/status.json"))
print("status.json:", st)
EOF
