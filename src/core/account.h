/* The sync account, ROOT/private/account.json (AFV_ACCOUNT): the one reader and writer of the file,
 * owned by the engine (feat/app-ui's engine stand-in calls it too). The file is a small JSON object
 *
 *     {"v":1,"endpoint":"https://sync.ankiweb.net/","user":"...","hkey":"..."}
 *
 * with, when the user trusted a self-hosted server's own CA for its host (AGENTS.md, Security),
 * "roots_sha256" (the CA file's SHA-256, 64 lower-case hex digits) and "roots_host". It never holds
 * the password. Adopted from feat/app-ui's src/app/account.c (anki-sync-ui), over AfvFs instead of
 * sceIo:
 *   - a read is bounded (AFV_ACCOUNT_MAX) and strict: exactly these keys, each once, "v" the integer
 *     1, every value as a write checks it, nothing after the object. Anything else is unreadable (the
 *     Account page offers Sign out, which removes it);
 *   - a write follows the .old rule (src/core/fs.c: .tmp written, flushed and closed; the file to
 *     .old; .tmp to the file; the card synced; .old removed), so a failure or a power cut at any step
 *     leaves the old account or the new one, never a half file; a read takes the .old when the file
 *     is missing (a write stopped between its two renames);
 *   - a sign-out removes the file and every other account.json* in private/ (.tmp, .old, .bak, ...).
 * No function here logs or puts a user name, a host key or an endpoint into a message. Callers wipe
 * an AfvAccount (afv_account_wipe) when they are done with it. */
#ifndef AFV_ACCOUNT_H
#define AFV_ACCOUNT_H

#include <stddef.h>

#include "engine.h"

/* The host key's room, its NUL included: a self-hosted server's is 40 hex digits (rslib 26.09.3
 * sync/http_server: the SHA-1 of user:password, so as secret as a password); a client takes the
 * server's string as it is (rslib sync/login.rs), up to this. */
#define AFV_ACCOUNT_HKEY_MAX 128
/* The file at most: every value at its longest and escaped, and the keys [the format above]. */
#define AFV_ACCOUNT_MAX 2048

typedef struct {
    char endpoint[AFV_ENDPOINT_MAX]; /* printable ASCII, no space */
    char user[AFV_USER_MAX];         /* UTF-8, no control character */
    char hkey[AFV_ACCOUNT_HKEY_MAX]; /* printable ASCII, no space */
    char roots_sha256[65];           /* "" or 64 lower-case hex digits: the extra-roots pin */
    char roots_host[AFV_ENDPOINT_MAX]; /* "" with no pin, else printable ASCII */
} AfvAccount;

/* 0 with *out, 1 when there is no account (no file and no .old), < 0 (AFV_E_SYNC_LOCAL) when the file
 * is unreadable: *out is then all zero. */
int afv_account_read(const AfvFs *fs, const char *root, AfvAccount *out);
/* Stores the account (an endpoint "" stores AFV_ANKIWEB). 0; AFV_E_PARSE or AFV_E_TOO_LARGE for a value
 * it refuses (nothing changed); AFV_E_SYNC_LOCAL for a write, rename or the card's sync that failed (the
 * old account or the new one is there: read it again). */
int afv_account_write(const AfvFs *fs, const char *root, const AfvAccount *a);
/* Sign-out: account.json and every other account.json* in private/ (folders are left). 0, or
 * AFV_E_SYNC_LOCAL when one could not be removed, private/ could not be listed (the usual names are
 * still removed) or the card not synced. */
int afv_account_remove(const AfvFs *fs, const char *root);
void afv_account_wipe(AfvAccount *a);

/* The server's host name as the pages show and log it ("sync.ankiweb.net", "192.168.1.10",
 * "[2001:db8::1]"; never its path, port, query or anything before an @): "" when the endpoint is not
 * http:// or https://. */
void afv_endpoint_host(const char *endpoint, char *out, size_t cap);

/* The endpoint's one grammar (sign-in, the stored account, a server's new endpoint, the AnkiWeb test,
 * the extra-roots scope; the app's address field uses it too): "https://" HOST [":" PORT] [PATH], HOST
 * [A-Za-z0-9.-] or a bracketed IPv6 literal, PORT 1-65535, PATH "/" then [A-Za-z0-9._~/-]; no userinfo,
 * backslash, percent sign, query, fragment or space. 1 when e is one. */
int afv_endpoint_ok(const char *e);
/* e with its host lower-cased into out (the form the account stores): 0, or AFV_E_PARSE when e is not
 * an endpoint or out too small. */
int afv_endpoint_lower(const char *e, char *out, size_t cap);
/* A server moved the account (a sync's new endpoint): acc takes it, lower-cased, and loses its
 * extra-roots pin when the new host is not the pinned one. 0 nothing to change (none, or the same),
 * 1 changed on the same host, 2 changed to another host, AFV_E_PARSE not of the grammar (acc as it was). */
int afv_account_follow(AfvAccount *acc, const char *new_endpoint);

#endif
