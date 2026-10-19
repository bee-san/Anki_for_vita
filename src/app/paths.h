/* Where the app's pages find the files: the engine's names (src/core/engine.h: AFV_PRIVATE,
 * AFV_ACCOUNT, AFV_EXTRA_ROOTS, relative to the platform's root) under the Vita's root, and the file
 * interface's directories (docs/interface.md). A host test runs with the same paths, relative to its
 * own temporary directory. */
#ifndef AFV_APP_PATHS_H
#define AFV_APP_PATHS_H
#include "engine.h"

#define AFV_APP_ROOT "ux0:data/Anki_for_vita"
#define AFV_APP_PRIVATE AFV_APP_ROOT "/" AFV_PRIVATE
#define AFV_APP_ACCOUNT AFV_APP_ROOT "/" AFV_ACCOUNT
#define AFV_APP_EXTRA_ROOTS AFV_APP_ROOT "/" AFV_EXTRA_ROOTS
#define AFV_APP_COLLECTION AFV_APP_ROOT "/" AFV_COLLECTION
#ifdef AFV_TEST_BUILD /* the owner's test build logs verbosely beside the interface (src/app/flavour.h) */
#define AFV_APP_LOG AFV_APP_ROOT "/log.txt"
#define AFV_APP_LOG_OLD AFV_APP_ROOT "/log.old.txt"
#else
#define AFV_APP_LOG AFV_APP_PRIVATE "/log.txt"
#define AFV_APP_LOG_OLD AFV_APP_PRIVATE "/log.old.txt"
#endif
#define AFV_APP_EXPORT AFV_APP_ROOT "/export"
#define AFV_APP_INBOX AFV_APP_ROOT "/inbox"
#define AFV_APP_OUTBOX AFV_APP_ROOT "/outbox"

#endif
