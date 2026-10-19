#!/usr/bin/env bash
# tests/infra/server.sh: a disposable official Anki sync server for the tests, its TLS front and the
# reference "desktop" client, run directly (no Docker): inside a CI job's container, where the pinned
# anki package is at /opt/venv-anki (ci/Dockerfile, ci/requirements-anki.txt), or anywhere
# ANKI_PYTHON names a Python with it (the anki wheels need glibc 2.35 or newer). Loopback only.
# Never AnkiWeb: refclient.py refuses any server that is not on this machine.
#
#   server.sh start NAME            start server NAME; prints (and writes to $STATE/NAME/env) the shell
#                                   lines ANKI_SYNC_URL (http://127.0.0.1:P/), ANKI_SYNC_USER=test,
#                                   ANKI_SYNC_PASS (random), ANKI_SYNC_TLS_URL (https://localhost:P2/),
#                                   ANKI_SYNC_CA (the test CA), ANKI_SYNC_DIR, ANKI_SYNC_PORT, ANKI_SYNC_TLS_PORT
#   server.sh tls NAME CERT [OPT..] (re)start the TLS front with certs/CERT.pem (good, wronghost,
#                                   expired, selfsigned) and tlsproxy.py's options, e.g.
#                                   --drop-after-requests 3 or --drop-after-bytes 100000
#   server.sh ref NAME ARGS...      refclient.py against NAME (--server/--user/--password given)
#   server.sh log NAME              the front's request log (number, method, path: never a header)
#   server.sh stop NAME             stop NAME's processes (its data stays in $STATE/NAME)
#
# STATE defaults to ${TMPDIR:-/tmp}/afv-sync-srv. Each server has its own throwaway test CA.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
PY=${ANKI_PYTHON:-/opt/venv-anki/bin/python}
STATE=${STATE:-${TMPDIR:-/tmp}/afv-sync-srv}
cmd=${1:?command}; shift
name=${1:?NAME}; shift
[[ "$name" =~ ^[A-Za-z0-9_-]{1,40}$ ]] || { echo "server.sh: bad name '$name'" >&2; exit 2; }
dir=$STATE/$name
freeport() { "$PY" -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()'; }
waitport() { # host port: up to 10 s
  for _ in $(seq 1 100); do
    "$PY" -c "import socket,sys; s=socket.socket(); sys.exit(s.connect_ex(('$1',$2)))" 2>/dev/null && return 0
    sleep 0.1
  done
  return 1
}
stop_pid() { [ -f "$1" ] && kill "$(cat "$1")" 2>/dev/null; rm -f "$1"; true; }
case "$cmd" in
start)
  stop_pid "$dir/server.pid"; stop_pid "$dir/tls.pid"
  mkdir -p "$dir/data" "$dir/certs"
  port=$(freeport); pass=$("$PY" -c 'import secrets; print(secrets.token_hex(12))')
  SYNC_HOST=127.0.0.1 SYNC_PORT=$port SYNC_BASE=$dir/data SYNC_USER1="test:$pass" RUST_LOG=${RUST_LOG:-anki=info} \
    nohup "$PY" -m anki.syncserver > "$dir/server.log" 2>&1 < /dev/null &
  echo $! > "$dir/server.pid"
  waitport 127.0.0.1 "$port" || { echo "server.sh: the server did not start ($dir/server.log)" >&2; exit 1; }
  [ -f "$dir/certs/ca.pem" ] || bash "$HERE/make_test_certs.sh" "$dir/certs" > "$dir/certs/summary.txt"
  tport=$(freeport)
  printf 'ANKI_SYNC_URL=http://127.0.0.1:%s/\nANKI_SYNC_USER=test\nANKI_SYNC_PASS=%s\nANKI_SYNC_DIR=%s\nANKI_SYNC_PORT=%s\nANKI_SYNC_TLS_PORT=%s\nANKI_SYNC_TLS_URL=https://localhost:%s/\nANKI_SYNC_CA=%s/certs/ca.pem\n' \
    "$port" "$pass" "$dir" "$port" "$tport" "$tport" "$dir" > "$dir/env"
  "$0" tls "$name" good > /dev/null
  cat "$dir/env" ;;
tls)
  cert=${1:-good}; shift || true
  [ -f "$dir/env" ] || { echo "server.sh: no server $name" >&2; exit 2; }
  . "$dir/env"
  stop_pid "$dir/tls.pid"
  nohup "$PY" "$HERE/tlsproxy.py" --listen "127.0.0.1:$ANKI_SYNC_TLS_PORT" --backend "127.0.0.1:$ANKI_SYNC_PORT" \
    --cert "$dir/certs/$cert.pem" --key "$dir/certs/$cert.key" --log "$dir/requests.log" "$@" \
    > "$dir/tls.log" 2>&1 < /dev/null &
  echo $! > "$dir/tls.pid"
  waitport 127.0.0.1 "$ANKI_SYNC_TLS_PORT" || { echo "server.sh: the TLS front did not start ($dir/tls.log)" >&2; exit 1; }
  echo "tls $name: $cert $* on $ANKI_SYNC_TLS_PORT" ;;
ref)
  # the server, user and password through the environment (refclient.py's defaults), never on a
  # command line, where `ps` would show the password
  . "$dir/env"
  ANKI_SYNC_URL=$ANKI_SYNC_URL ANKI_SYNC_USER=$ANKI_SYNC_USER ANKI_SYNC_PASS=$ANKI_SYNC_PASS \
    "$PY" "$HERE/refclient.py" "$@" ;;
log)
  cat "$dir/requests.log" 2>/dev/null || true ;;
stop)
  stop_pid "$dir/tls.pid"; stop_pid "$dir/server.pid" ;;
*) echo "server.sh: unknown command $cmd" >&2; exit 2 ;;
esac
