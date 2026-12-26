<p align="center"><b>First release: <a href="https://github.com/bee-san/Anki_for_vita/releases/tag/v0.1.0">v0.1.0</a>, a pre-release until it has run on a console.</b>
  Nothing has run on a PS Vita yet: the sync is tested on a computer, against a local copy of Anki's own
  sync server. <a href="#what-works">What works</a> · <a href="https://github.com/bee-san/Rubi_for_vita/issues/229">the console test</a></p>

<p align="center">
  <img src="docs/images/livearea.png" width="480" alt="Anki for Vita's LiveArea art: two cards, the front one framed in teal, with a teal sync ring at its corner, on a dark blue background.">
</p>

<h1 align="center">Anki for Vita</h1>

<p align="center">
  <b>Sync your Anki collection to and from AnkiWeb on your PS Vita.</b><br>
  No reviewing; other apps such as <a href="https://github.com/bee-san/Rubi_for_vita">Rubi</a> can add cards through it.<br>
  <sub>Your own Anki sync server works too. AnkiWeb has not approved the app yet: <a href="#ankiweb">what that means</a>.</sub>
</p>

<p align="center">
  <img alt="PS Vita homebrew" src="https://img.shields.io/badge/PS%20Vita-homebrew-003791">
  <a href="https://github.com/bee-san/Anki_for_vita/releases/tag/v0.1.0"><img alt="Release: v0.1.0 (pre-release)" src="https://img.shields.io/badge/release-v0.1.0%20(pre--release)-orange"></a>
  <a href="LICENSE"><img alt="Licence: AGPL-3.0-or-later" src="https://img.shields.io/badge/licence-AGPL--3.0--or--later-blue"></a>
  <a href="https://characterdictionary.tokyo/discord"><img alt="Discord" src="https://img.shields.io/discord/754001738184392704?logo=discord&label=Discord"></a>
</p>

<p align="center">
  ➡️ <a href="#install">Install</a> ·
  <a href="#first-sync">First sync</a> ·
  <a href="#using-it-with-rubi">With Rubi</a> ·
  <a href="#what-works">What works</a> ·
  <a href="#privacy-and-security">Privacy</a> ·
  <a href="docs/interface.md">For other apps</a> ⬅️
</p>

## What it does

- **Your whole collection on the Vita.** Anki for Vita keeps a copy of your Anki collection, with
  its pictures and sounds, on the memory card.
- **Syncs both ways.** Sign in once to AnkiWeb or to your own Anki sync server. Then **Sync now**
  sends the Vita's new notes and brings what changed elsewhere, media after the collection, as
  AnkiDroid does. The sync is Anki's own engine (rslib), not a copy of it.
- **Cards from other apps.** An app such as Rubi drops new notes into Anki for Vita's inbox. The
  next sync adds each note once, sends it to your server, and leaves its result in the outbox:
  added, already there, a duplicate, or rejected.
- **"Is this word in Anki already?", offline.** After each completed sync it writes a small index
  of the fields an app asks for (a word and its reading, say), so that app can check a word with
  no network.

It does not:

- **review cards.** There is no study screen, no scheduler and no card browser. The reviews you
  do elsewhere sync through untouched;
- let you edit notes. It only adds the new notes that other apps hand it;
- sync on its own. A sync runs while the app is open, when you press **Sync now**.

## What works

✅ passes its tests on a computer · ⚠️ partly tested, or with a caveat · ❓ not tested yet

| | What | How it was checked |
| :-: | --- | --- |
| ✅ | Sign in and sign out, with your own Anki sync server | a wrong password is refused; no password is kept |
| ❓ | AnkiWeb | never tried: no test contacts AnkiWeb, and AnkiWeb may refuse an app it has not approved ([why](#ankiweb)) |
| ✅ | The first sync: your collection and its media come down | both copies equal; Anki's own check of the file passes |
| ✅ | Later syncs: notes, edits, deletions, reviews, decks and media from elsewhere come down; the Vita's new notes go up | both copies equal after each one |
| ✅ | **Select the collection to keep**, either answer | after a desktop change that forces a full sync: both copies equal, whichever you keep |
| ✅ | A sync cut short: Cancel, a dropped connection, the app killed | the collection stays whole, the next sync finishes, and no note arrives twice |
| ✅ | Notes from other apps, their results, the duplicate index | two apps' inboxes and every kind of bad note; the index byte for byte against its reference |
| ✅ | HTTPS, with certificate checks | wrong-host, expired, self-signed and unknown certificates refused; `http://` refused |
| ⚠️ | The screens | tested on a computer with a stand-in engine and font; built for the Vita with the real engine, never run with it |
| ⚠️ | Rubi's side | in Rubi's test build [v0.8.0-test.6](https://github.com/bee-san/Rubi_for_vita/releases/tag/v0.8.0-test.6) (draft [#227](https://github.com/bee-san/Rubi_for_vita/pull/227), not merged); tested on a computer with this app's real engine |
| ❓ | The VPK on a console; speed and memory there | built; [the first console test](https://github.com/bee-san/Rubi_for_vita/issues/229) is open; memory measured on a computer only ([Memory](#memory-and-size)) |

Every ✅ is a test on a computer. Anki's official sync server (the `anki` 26.9.3 package) runs on
it, Anki's own engine plays the "desktop" that the Vita's copy is compared with, and the Vita's
side is the app's engine, built for the computer.

## Install

**Back up first:** in desktop Anki, **Sync**, then **File > Export…** an **Anki Collection Package
(.colpkg)** with media, and keep it. You need a PS Vita that runs homebrew (HENkaku/Ensō
or h-encore) with VitaShell, **Settings > HENkaku Settings > Enable Unsafe Homebrew** on (the app is
unsafe homebrew so that it can hold the PS button during a sync), Wi-Fi, and room on the memory
card for your collection and all its media.

1. Download `Anki_for_vita-0.1.0.vpk` from the release [v0.1.0](https://github.com/bee-san/Anki_for_vita/releases/tag/v0.1.0) (a pre-release until
   it has run on a console). The test build, `Anki_for_vita-0.1.0-test.1.vpk`
   ([v0.1.0-test.1](https://github.com/bee-san/Anki_for_vita/releases/tag/v0.1.0-test.1)), is the same app with a Self-test page and a longer log, for
   [the console test](https://github.com/bee-san/Rubi_for_vita/issues/229).
2. Copy it to the Vita with VitaShell's USB or FTP connection, press Enter on it in VitaShell and
   install it.
3. Open **Anki for Vita** (title ID `ANKV00001`) from LiveArea. It is a normal app, like a game, so
   a game that is running closes when it starts (to be checked on a console).

## First sync

Enter and Cancel are your Vita's own buttons: × and ○ on most consoles, ○ and × on Japanese ones.
Select changes the page.

1. **Sign in.** On the **Account** page, press Enter and choose **AnkiWeb** or **My own server**
   (then type its `https://` address). Type your user name (for AnkiWeb, your e-mail address) and
   your password. The password is sent once, for the server's sync key, and is not stored.
2. **Sync.** On the **Sync** page, press Enter: **Sync now**. The first time, the app asks
   **Select the collection to keep**. Choose **Download from the server**, and your collection
   and its media come down to the Vita. **Never upload first**: an upload replaces the server's
   collection with the Vita's.
3. **After that,** **Sync now** moves only what changed. When the two sides can't be merged (after
   a note type change, for example), the same question comes back: **Download from the server**
   replaces the Vita's copy, and **Upload from this Vita** replaces the server's, after asking once
   more (**Replace collection**).

Cancel stops a sync. Nothing is lost, and the next sync goes on from there.

<p align="center">
  <img src="docs/images/sign-in.png" width="49%" alt="The Account page asking “Sign in to”: AnkiWeb, or your own Anki sync server (its https:// address), then your user name and password; the password is sent once, for the server's key, and is not stored. Buttons: AnkiWeb, My own server, Cancel.">
  <img src="docs/images/full-sync.png" width="49%" alt="The Sync page asking “Select the collection to keep”: the collections cannot be combined; Download from the server replaces this Vita's copy, and Upload from this Vita replaces the server's collection, losing changes other devices made since their last sync. Buttons: Download from the server, Upload from this Vita, Cancel.">
  <br><sub>The app's own screens as its code lays them out, drawn on a computer with a desktop font:
  not a console screenshot (the Vita's font looks different).</sub>
</p>

## Using it with Rubi

[Rubi](https://github.com/bee-san/Rubi_for_vita), a Japanese reading overlay for the Vita that
turns words from your games into Anki cards, is the first app built to use Anki for Vita. Rubi's
side is in its test build [v0.8.0-test.6](https://github.com/bee-san/Rubi_for_vita/releases/tag/v0.8.0-test.6)
(draft [#227](https://github.com/bee-san/Rubi_for_vita/pull/227), not merged;
[Rubi #220](https://github.com/bee-san/Rubi_for_vita/issues/220)):

- **Send to Anki for Vita**, on Rubi's Anki page, puts your mined cards into Anki for Vita's inbox.
  Your next **Sync now** adds them to your collection and sends them to your server, and Rubi reads
  each card's result.
- **Already in Anki:** when you press Enter on a word to save it, Rubi's overlay looks it up in the
  index Anki for Vita writes after each sync (in the game, offline). If your collection has the
  word, Rubi says so and saves nothing.
- Rubi stays offline: it talks to Anki for Vita only through files in `ux0:data/Anki_for_vita/`.

Anki for Vita knows nothing about Rubi. Any app can do the same through its
[file interface](docs/interface.md) (version 1, a draft until both sides are tested); the index's
exact format is in [docs/duplicate-index.md](docs/duplicate-index.md).

## Privacy and security

- **HTTPS only.** Every server's certificate is checked, the whole chain and the server's name,
  against Mozilla's list of certificate authorities built into the app, over TLS 1.2 or 1.3. No
  setting accepts a bad certificate, and the Vita build has no plain `http://`.
- **Your password is never stored.** It is sent once, for the server's sync key, then wiped. The
  key, the server's address and your user name are kept in
  `ux0:data/Anki_for_vita/private/account.json`. **Sign out** deletes them; the Vita's copy of the
  collection stays.
- **Nothing personal in the log** (`private/log.txt`; the test build's longer one is
  `ux0:data/Anki_for_vita/log.txt`): no password, key, user name, card text or file name. A server
  appears by its host name only.
- **Your own server** with its own certificate authority: put the CA's certificate in
  `ux0:data/Anki_for_vita/private/extra_roots.pem` before you sign in. The app shows its name and
  SHA-256 fingerprint and asks **Trust this certificate authority?** Once trusted, it is used for
  that server only, never for AnkiWeb, and if the file changes, syncs stop until you trust it again
  (△ on the Account page).
- **The Vita's clock** must be right: certificates are checked against it. A wrong clock is
  reported (Settings > Date & Time), never worked around.
- **"Private" is not a lock.** On a Vita with homebrew, other apps can read and change
  `ux0:data/`, your sync key and collection included (an inference: unsafe homebrew has no file
  sandbox; not checked on a console).

## AnkiWeb

AnkiWeb, the sync service of Ankitects (the makers of Anki), lets only approved apps sync
([Anki's forum](https://forums.ankiweb.net/t/what-is-the-process-of-getting-new-clients-approved-for-ankiweb-sync/21350)).
Anki for Vita is not one yet, so AnkiWeb may refuse it. The app tells a server what it is: its
client string is `anki,26.09.3 (anki-for-vita-0.1.0),vita`, never desktop Anki's. Whether to ask
Ankitects for approval is still open ([issue #1](https://github.com/bee-san/Anki_for_vita/issues/1)). Anki's own
[self-hosted sync server](https://docs.ankiweb.net/sync-server.html) needs no one's approval, and
every test runs against it. The tests never contact AnkiWeb.

## Memory and size

- **The app:** v0.1.0, built the way CI's `app-vita-rslib` job builds it (`tools/make_release.sh`,
  at `main` `4a3ddee`): `Anki_for_vita-0.1.0.vpk` is 2,989,244 bytes and its `eboot.bin` 2,995,021
  bytes, the same bytes from two clean builds.
- **The memory card:** your whole collection and every media file are kept in
  `ux0:data/Anki_for_vita/private/`: about as much room as on your computer, plus one more copy of
  the collection file while a full sync runs (an estimate).
- **Memory:** a normal app gets a game's memory budget: 282 MiB of main memory on a retail console
  (Sony's SDK guide, as
  [Rubi's vita-memory.md](https://github.com/bee-san/Rubi_for_vita/blob/main/docs/vita-memory.md#61-memory-modes)
  cites it). Measured on a computer: a first sync of 50,000 notes with 20 MB of media, and 200 notes
  from the inbox, used at most 10.9 MiB of heap (31.9 MiB for the whole process), and a normal sync
  7.5 MiB (with the bridge 0.2.2; 0.2.3 streams media too, so one 30 MiB media file now takes the
  bridge to 5.4 MiB where 0.2.2 needed 61.9 MiB). The peak does not grow with the collection: Anki's engine peaked at 7.06 MiB in a full
  download of 10,000 notes and of 50,000. The Vita build sets aside a 48 MiB heap and a 12 MiB block
  for each sync: the build's settings, estimates not yet measured on a console.
- **Speed** on a Vita (TLS on its processor, the memory card) is not measured yet.

## Build from source

The code came in five pull requests:
[#2](https://github.com/bee-san/Anki_for_vita/pull/2) (the rules, the file interface, CI),
[#4](https://github.com/bee-san/Anki_for_vita/pull/4) (Anki's rslib behind a small C ABI),
[#3](https://github.com/bee-san/Anki_for_vita/pull/3) (the duplicate index),
[#5](https://github.com/bee-san/Anki_for_vita/pull/5) (the engine the app calls) and
[#6](https://github.com/bee-san/Anki_for_vita/pull/6) (the screens and the VPK). It builds with
VitaSDK and, for Anki's engine, a pinned Rust toolchain that `engine/rslib/build.sh` installs
([docs/engine-rslib.md](docs/engine-rslib.md)); the app's own build commands are at the top of
[`vita/CMakeLists.txt`](vita/CMakeLists.txt), and `tools/make_release.sh` makes a release's files.
Each release also carries its complete source: the app's, and Anki 26.09.3 with the app's
patches and every Rust crate it links.
`bash tools/local_ci.sh` runs every CI job of a commit, each in its pinned container, with no
network.

## Credits

- **[Anki](https://github.com/ankitects/anki)**, by Ankitects: Anki for Vita syncs with Anki's own
  engine, rslib (Anki 26.09.3), and its tests run Anki's own sync server.
- **[AnkiDroid](https://github.com/ankidroid/Anki-Android):** how a sync behaves, and the questions
  it asks, follow AnkiDroid and its [Rust backend](https://github.com/ankidroid/Anki-Android-Backend).
  No code was copied from them.
- **[Rubi](https://github.com/bee-san/Rubi_for_vita):** the screens' drawing, text and keyboard
  helpers come from Rubi's app (GPL-3.0).
- rustls, ring, webpki-roots (Mozilla's certificate authorities), SQLite, zstd, tokio, reqwest,
  libvita2d, jsmn and VitaSDK. Each one's version, pin and licence is in
  [third_party/README.md](third_party/README.md).

Anki for Vita is not made, approved or supported by Ankitects. AnkiWeb is a service of Ankitects.

## AI use

The code is written by AI coding agents, as [Rubi](https://github.com/bee-san/Rubi_for_vita)'s is,
under the rules in [AGENTS.md](AGENTS.md). The LiveArea art is a placeholder, drawn by a script
([`tools/make_placeholder_art.py`](tools/make_placeholder_art.py)).

## Licence

Copyright (C) 2026 bee-san and the Anki for Vita contributors.

Anki for Vita is free software under the GNU Affero General Public License, version 3 or later
([LICENSE](LICENSE)): it links Anki's rslib, which is AGPL-3.0-or-later. It comes with no warranty.
Each release's page has its complete source. Code from other projects keeps its own licence,
listed in [third_party/README.md](third_party/README.md).
