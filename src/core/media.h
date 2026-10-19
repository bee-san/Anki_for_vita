/* The Anki media sync, client side (docs/engine.md; rslib media/syncer.rs as the reference):
 * /msync/begin, mediaChanges, downloadFiles, uploadChanges and mediaSanity, with a local media
 * state of its own (media.db: each file's name, SHA-1, whether the Vita holds it and whether it
 * is to be uploaded; the server's last USN).
 *
 * Two modes. Record (the default): the Vita never reviews, so it keeps the server's files as
 * records only (name and SHA-1, no bytes), which is all the media sanity check counts, and
 * uploads its own new files. Download: the server's files are fetched into the media folder as
 * well (25 to a zip, as rslib asks for them), for a collection read on the Vita. Either way the
 * zips are stored (no deflate) and streamed: a file's bytes go between the socket and the memory
 * card through a fixed buffer. */
#ifndef AFV_MEDIA_H
#define AFV_MEDIA_H

#include <stdint.h>

#include "sync.h"

#define AFV_MEDIA_NAME_MAX 255   /* rslib MAX_MEDIA_FILENAME_LENGTH_SERVER */
#define AFV_MEDIA_ZIP_FILES 25   /* rslib MAX_MEDIA_FILES_IN_ZIP */
#define AFV_MEDIA_ZIP_BYTES (2621440u) /* rslib MEDIA_SYNC_TARGET_ZIP_BYTES, 2.5 MiB */
#define AFV_MEDIA_FILE_MAX (100u * 1024u * 1024u) /* rslib MAX_INDIVIDUAL_MEDIA_FILE_SIZE */

typedef struct {
    struct sqlite3 *db;
    char folder[AFV_COL_PATH_MAX];  /* the media folder (no trailing slash) */
    char err[160];
} AfvMedia;

typedef struct {
    int uploaded, deleted_up;   /* files (and deletions) sent */
    int downloaded, recorded;   /* files fetched (download mode), or recorded only */
    int removed;                /* files the server deleted */
    int64_t server_usn;
} AfvMediaResult;

/* Opens (creates) media.db at db_path for the folder. */
int afv_media_open(AfvMedia *m, const char *db_path, const char *folder);
void afv_media_close(AfvMedia *m);
/* A file the Vita added to the folder (name, its SHA-1): to be uploaded. */
int afv_media_add_local(AfvMedia *m, const char *name, const uint8_t sha1[20]);
/* Files with a SHA-1 (what mediaSanity compares). */
int afv_media_count(AfvMedia *m, int64_t *n);
/* The media sync. server_usn: meta's media_usn (-1: ask /msync/begin). download: the download
 * mode. */
int afv_media_sync(AfvSync *s, AfvMedia *m, int64_t server_usn, int download, AfvMediaResult *r);

#endif
