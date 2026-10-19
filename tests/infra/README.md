# The tests' sync server and reference client

Anki for Vita is tested only against a disposable local copy of Anki's official sync server.
It never talks to AnkiWeb. The pieces:

- `server.sh`: the pinned `anki` package's `python -m anki.syncserver` on 127.0.0.1. It runs with
  a throwaway user (`test`, random password), a throwaway test CA and a TLS front.
  - It runs where `ANKI_PYTHON` (default `/opt/venv-anki/bin/python`, as in `ci/Dockerfile`'s
    image) has the package of `ci/requirements-anki.txt`.
  - The anki wheels need glibc 2.35 or newer, so on an older host run the jobs through
    `tools/local_ci.sh`.
- `refclient.py`: a "desktop" on Anki's own backend. Its commands:
  - `new`, `import-apkg`, `add-basic`, `add-note`, `edit`, `delete`, `add-media`, `rm-media`;
  - `review`, which makes revlog rows;
  - `force-full`, which changes the schema time;
  - `sync [--full upload|download]`;
  - `dump`, the notes, cards, decks, note types and media (with SHA-1) as JSON.

  It refuses any server not on this machine.
- `tlsproxy.py`: the TLS front, TLS 1.2 and 1.3, with the certificate chosen by `server.sh tls`.
  - It forwards the client's bytes unchanged. It counts the client's requests and can interrupt
    exactly one sync step:
    - `--drop-after-requests N` closes the connection when request N+1 arrives;
    - `--drop-after-bytes N` cuts the response that carries byte N+1.
  - Each is done once, so a retry can complete.
  - `--log` names each request by number, method and path, never by a header: the sync header
    holds the host key.
- `make_test_certs.sh`: the test CA and four server certificates:
  - `good`, for localhost and 127.0.0.1;
  - `wronghost`;
  - `expired`;
  - `selfsigned`.

  It also makes `otherca`, a CA that signed nothing.

```sh
eval "$(bash tests/infra/server.sh start t1)"   # ANKI_SYNC_URL, _USER, _PASS, _TLS_URL, _CA, ...
bash tests/infra/server.sh ref t1 --col /tmp/x/a/collection.anki2 new
bash tests/infra/server.sh ref t1 --col /tmp/x/a/collection.anki2 add-basic 犬 dog
bash tests/infra/server.sh ref t1 --col /tmp/x/a/collection.anki2 sync --full upload
bash tests/infra/server.sh tls t1 good --drop-after-requests 3    # the 4th request is dropped, once
bash tests/infra/server.sh log t1
bash tests/infra/server.sh stop t1
```

The client under test talks to `ANKI_SYNC_TLS_URL` and trusts `ANKI_SYNC_CA` as an extra root. The
plain `ANKI_SYNC_URL` is the reference client's: the Vita client refuses `http://`.

`ci/jobs/infra.sh` checks these pieces themselves:
- a sync through the server, desktop to desktop;
- each certificate refused or trusted as it should be;
- the drop and the cut, each happening exactly once, and nothing in the log but numbers, methods
  and paths.
