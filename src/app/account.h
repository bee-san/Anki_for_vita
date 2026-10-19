/* The account file: AFV_APP_ACCOUNT (src/app/paths.h: the engine's AFV_ACCOUNT, private/account.json),
 * a small JSON object
 *
 *     {"v":1,"endpoint":"https://sync.ankiweb.net/","user":"...","hkey":"...","last_sync":1791790205}
 *
 * holding the server, the user name (shown on the Account page, never logged) and the host key the
 * server gave for the password at the sign-in: never the password. It is written to a temporary name,
 * flushed (sceIoSyncByFd), closed, the old file moved to a backup name, the new one renamed in, the
 * memory card synced, and the backup removed, so that a failure or a power cut at any step leaves the
 * old account or the new one, never a half file (a load finds the backup when the file itself is
 * missing: a save stopped between its two renames). A read is bounded (AFV_ACCOUNT_MAX); a file over
 * it, or one that is not this object, is unreadable, and the Account page offers Sign out, which
 * removes the file and every temporary or backup copy.
 *
 * afv_account_load (which never returns the key) and afv_account_sign_out are engine.h's
 * afv_sync_account_load and afv_sync_sign_out for an engine that keeps its account here (the host
 * tests' fake engine, src/app/engine_none.c); afv_account_save (after a sign-in and after each sync)
 * and afv_account_key, the only function that returns the host key, are an engine's. No function
 * here puts a user name, a host key or an endpoint into the log or into a message: their log lines
 * name the step, the fixed file name and the error code. Adapted from the draft written for a Rubi
 * page (third_party/README.md). */
#ifndef AFV_ACCOUNT_H
#define AFV_ACCOUNT_H
#include <stddef.h>
#include <stdint.h>
#include "engine.h"
#include "paths.h"

#define AFV_ACCOUNT_TMP AFV_APP_ACCOUNT ".tmp"
#define AFV_ACCOUNT_BAK AFV_APP_ACCOUNT ".bak"
/* The host key's room, its NUL included. The self-hosted server's is 40 hex digits, the SHA-1 of
 * "user:password" [source: rslib 26.09.3 sync/http_server/mod.rs derive_hkey]: a hash of the
 * password, so it is kept as secret as one. AnkiWeb's is not known here (the fleet never talks to
 * AnkiWeb); a client takes the server's string as it is (rslib sync/login.rs), up to this. */
#define AFV_ACCOUNT_HKEY_MAX 128
/* The file's size at most: the three strings at their longest, each character escaped (\" or \\), and
 * the keys, the version and the time [source: the format above]. A longer file is unreadable. */
#define AFV_ACCOUNT_MAX 1536

/* The account as the pages show it (never the host key): 0 (a->signed_in 0 when there is no account
 * file), or < 0 when the file is unreadable (the Account page offers Sign out, which removes it). */
int afv_account_load(AfvSyncAccount *a);
/* Removes the account file and every temporary, backup or other copy of it (account.json*); the
 * Vita's copy of the collection stays. 0, or AFV_E_SYNC_LOCAL when one could not be removed or the
 * card not synced (logged; the page says so). */
int afv_account_sign_out(void);

/* Engine only. Stores the account: endpoint ("" stores AFV_ANKIWEB), user, hkey and last_sync
 * (seconds UTC of the last successful sync, 0: never). 0, or < 0 with nothing changed but a removed
 * temporary file: AFV_E_PARSE for a value it refuses (an endpoint that is not printable ASCII or
 * holds a space, a user name with a control character or that is not UTF-8, an empty key or one that
 * is not printable ASCII; each also refused when too long: AFV_E_TOO_LARGE), AFV_E_SYNC_LOCAL for a
 * write, flush, rename or the card's sync that failed (logged). A failure after the new file is in
 * place (the card's sync) still returns AFV_E_SYNC_LOCAL: the caller reads the account again for what is
 * there. */
int afv_account_save(const char *endpoint, const char *user, const char *hkey, int64_t last_sync);

/* Engine only: the account and its host key (hkey: AFV_ACCOUNT_HKEY_MAX bytes). As afv_account_load:
 * 0 (a->signed_in 0 and hkey "" when there is no account), or < 0, the file unreadable (hkey ""). The
 * caller wipes hkey (src/secure_wipe.h) as soon as it is done with it. */
int afv_account_key(AfvSyncAccount *a, char hkey[AFV_ACCOUNT_HKEY_MAX]);

/* The server's host name as the pages show and log it ("sync.ankiweb.net", "192.168.1.10"; never
 * its path, port or anything before an @): "" when the endpoint has none. */
void afv_endpoint_host(const char *endpoint, char *out, size_t cap);
/* The endpoint is AnkiWeb's (its host is ankiweb.net or under it, as its sync redirects are). */
int afv_endpoint_is_ankiweb(const char *endpoint);

#endif
