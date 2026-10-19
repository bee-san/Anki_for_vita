# Anki for Vita

A standalone PS Vita app that keeps a copy of your Anki collection on the Vita and syncs it with
a self-hosted Anki sync server, or with AnkiWeb (see the caveat below). It does not review
cards. Other Vita apps can hand it new notes through a small, documented file interface: an
inbox of notes to add, an outbox with each note's result, and a compact duplicate index of the
synced collection. [Rubi](https://github.com/bee-san/Rubi_for_vita) is one such app.

**Status: in development. Nothing here has run on a console yet.** The plan, the design choices
and their evidence are tracked in this repository's issue #1.

## What it will do

- Sign in once to a sync server. The password is exchanged for the server's host key and is
  never stored; Sign out deletes the key.
- Sync both ways: the first full download, normal incremental syncs of the collection and its
  media, and the full-sync direction question when the server asks for it.
- Add the notes other apps put in its inbox, with stable IDs and no duplicates, then sync them.
- Write a duplicate index after each sync, so an app can tell offline that a word is already
  in your collection.

## AnkiWeb

AnkiWeb lets only approved apps sync, and this app is not one yet. Ankitects decides exceptions
through its private support tickets. This app speaks Anki's open sync protocol, the protocol of
Anki's own [self-hosted sync server](https://docs.ankiweb.net/sync-server.html), which needs no
one's permission. Its tests run only against a disposable local server; they never contact
AnkiWeb.

## Licence

**AGPL-3.0-or-later** ([LICENSE](LICENSE)). Why: the app's sync engine is Anki's own Rust library,
rslib, which Ankitects publish under the AGPL-3.0-or-later. Issue #1 chose it (decision of
2026-10-19). An app that links it is a combined work under the AGPL, so the whole app is
AGPL-3.0-or-later. Using Anki's own engine keeps every protocol and merge rule Anki's; the app
does not reimplement them. `engine/rslib/` (the bridge, and Anki's source with its patches; see
[docs/engine-rslib.md](docs/engine-rslib.md)) is under the same licence. So is the C layer that the app's
screens call (`src/core/`, see [docs/engine.md](docs/engine.md)): it keeps the account, runs a sync and takes
the file interface's inbox ([docs/interface.md](docs/interface.md)) over the bridge.

What that means for a release:
- Whoever receives the app also receives the right to its complete source: this repository at the
  commit it was built from, the Anki tag and patches in `engine/rslib/`, and the build scripts.
  Each release states that commit.
- Section 13 of the AGPL (users of a modified version over a network) does not change this for
  the app on the console. It would apply to anyone who ran a modified copy as a network service.

Code and dependencies from other projects are listed, with source, version, pin and licence, in
[third_party/README.md](third_party/README.md). All of them can be combined with the AGPL.

## AI use

The code is written by AI coding agents, as [Rubi](https://github.com/bee-san/Rubi_for_vita)'s is,
under the rules in `AGENTS.md`.
