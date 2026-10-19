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

GPL-3.0-or-later ([LICENSE](LICENSE)). If the engine chosen in issue #1 links Anki's own Rust
library (rslib, AGPL-3.0-or-later), the app becomes AGPL-3.0-or-later. Code taken from other
projects is listed, with its source and licence, in `third_party/`.

## AI use

The code is written by AI coding agents, as [Rubi](https://github.com/bee-san/Rubi_for_vita)'s is,
under the rules in `AGENTS.md`.
