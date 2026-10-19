#!/usr/bin/env bash
# ram.sh DRIVER HEAPCOUNT_SO [WORKDIR]: the bridge's memory on the host for the sync calls #220
# asks about, against a fresh local official sync server (testinfra/infra.sh), with collections
# of about 1,000, 10,000 and 50,000 notes made by the pinned anki package (gen_collection.py; the
# 10,000-note one with 20 MB of media). For each: a full download, a media sync (the media one),
# open + a normal sync (20 new notes and 20 reviews from the desktop), a full upload; the full
# transfers again with SQLite's soft heap limit at 4 MiB (--soft-heap 4). Each call runs in its own
# process under heapcount.so (every malloc'd byte: Rust's, SQLite's, zstd's, rustls/ring's), with
# the bridge's own counting allocator (Rust only) and SQLite's high-water mark beside it.
# Writes WORKDIR/ram.jsonl (one line a call) and prints a table. Never AnkiWeb.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
DRIVER=$(realpath "${1:?usage: ram.sh DRIVER HEAPCOUNT_SO [WORKDIR]}")
HC=$(realpath "${2:?heapcount.so}")
W=${3:-/tmp/rsl-ram}
INFRA=${INFRA:-/local/home/skerraut/herd-vita-ocr/shared/artifacts/anki-sync/testinfra/infra.sh}
SIZES=${SIZES:-"1000 10000 50000"}
MEDIA_SIZE=${MEDIA_SIZE:-10000}
# VARIANT_ARGS: driver options for every call (e.g. "--cache-kib 2048 --soft-heap 4", the Vita
# setting); SOFT_ROWS=0 skips the extra soft-limit rows
VARIANT_ARGS=${VARIANT_ARGS:-}
SOFT_ROWS=${SOFT_ROWS:-1}
mkdir -p "$W"
cp "$HERE/gen_collection.py" "$W/"
cd "$W"
: > "$W/ram.jsonl"

run() { # run LABEL N ARGS...: one driver call with metrics, appended to ram.jsonl
    local label=$1 n=$2
    shift 2
    local m
    m=$(LD_PRELOAD="$HC" timeout 1800 "$DRIVER" --metrics --col "$W/dev-$n/collection.anki2" --endpoint "$ANKI_SYNC_TLS_URL" \
          --ca "$ANKI_SYNC_CA" $VARIANT_ARGS "$@" < /dev/null 2>&1 >> "$W/driver.stdout" | grep '^{"metrics"' | tail -1)
    echo "{\"label\":\"$label\",\"notes\":$n,\"args\":\"$VARIANT_ARGS $*\",${m#\{}" >> "$W/ram.jsonl"
    echo "  $label n=$n: $m"
}

for n in $SIZES; do
    NAME=anki-sync-rust-ram
    "$INFRA" stop "$NAME" >/dev/null 2>&1
    rm -rf "/tmp/anki-sync-srv/$NAME" "$W/desk-$n" "$W/dev-$n"
    timeout 120 "$INFRA" start "$NAME" < /dev/null > /dev/null || { echo "server start failed"; exit 1; }
    . "/tmp/anki-sync-srv/$NAME/env"
    media=""
    [ "$n" = "$MEDIA_SIZE" ] && media="--media-mb 20 --media-files 340"
    if [ ! -f "$W/gen-$n/collection.anki2" ] && [ -f "${GEN_CACHE:-/nonexistent}/gen-$n/collection.anki2" ]; then
        cp -r "$GEN_CACHE/gen-$n" "$W/" && cp "$GEN_CACHE/gen-$n.json" "$W/" 2>/dev/null
    fi
    if [ ! -f "$W/gen-$n/collection.anki2" ]; then
        timeout 1800 "$INFRA" py "$W/gen_collection.py" --col "$W/gen-$n/collection.anki2" --notes "$n" \
            --reviews-per-card 4 $media --seed "$n" < /dev/null | tee "$W/gen-$n.json"
    fi
    cp -r "$W/gen-$n" "$W/desk-$n"
    ref() { timeout 1800 "$INFRA" ref "$NAME" --col "$W/desk-$n/collection.anki2" "$@" < /dev/null; }
    ref sync --full upload > /dev/null || { echo "desktop upload failed ($n)"; exit 1; }
    mkdir -p "$W/dev-$n"
    RSL_PASSWORD="$ANKI_SYNC_PASS" timeout 60 "$DRIVER" --col "$W/dev-$n/collection.anki2" --endpoint "$ANKI_SYNC_TLS_URL" \
        --ca "$ANKI_SYNC_CA" login test < /dev/null > /dev/null || { echo "login failed"; exit 1; }
    echo "== $n notes: $(cat "$W/gen-$n.json" 2>/dev/null)"
    run full-download "$n" full-download
    [ -n "$media" ] && run media-sync "$n" media-sync
    for i in $(seq 1 20); do echo "新$i	new $i"; done > "$W/new.tsv"
    timeout 600 "$INFRA" py "$W/gen_collection.py" --col "$W/desk-$n/collection.anki2" --add-tsv "$W/new.tsv" < /dev/null > /dev/null
    ref review --count 20 > /dev/null
    ref sync --no-media > /dev/null
    run normal-sync "$n" sync
    ref force-full > /dev/null
    ref add-basic 雨 rain > /dev/null
    ref sync --full upload --no-media > /dev/null
    run full-upload "$n" full-upload
    # the same full transfers with SQLite's soft heap limit (the Vita setting)
    if [ "$SOFT_ROWS" = 1 ]; then
    ref force-full > /dev/null
    ref add-basic 雪 snow > /dev/null
    ref sync --full upload --no-media > /dev/null
    run full-download-soft4 "$n" --soft-heap 4 full-download
    ref force-full > /dev/null
    ref add-basic 風 wind > /dev/null
    ref sync --full upload --no-media > /dev/null
    run full-upload-soft4 "$n" --soft-heap 4 full-upload
    fi
    ls -la "$W/dev-$n/collection.anki2" | awk '{print "  device collection: " $5 " B"}'
    "$INFRA" stop "$NAME" >/dev/null 2>&1
done

python3 - "$W/ram.jsonl" <<'EOF'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1]) if l.strip()]
mib = lambda b: f"{b / 1048576:7.2f}"
print(f"{'call':22} {'notes':>6} {'s':>6} {'all peak':>9} {'all work':>9} {'rust peak':>9} {'sqlite pk':>9} {'HWM MiB':>8}")
for r in rows:
    work = r["all_heap_peak"] - r["all_heap_before"]
    print(f"{r['label']:22} {r['notes']:>6} {r['seconds']:>6.1f} {mib(r['all_heap_peak'])}  {mib(work)}  {mib(r['rust_heap_peak'])}  "
          f"{mib(r['sqlite_peak'])}  {r['hwm_kib'] / 1024:7.1f}  rc={r['status']}")
EOF
