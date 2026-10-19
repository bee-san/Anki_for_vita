/* The duplicate index (src/index, docs/duplicate-index.md) of the collection, for every client that
 * asks (ROOT/index/<client>.request.json), built from the bridge's notes after a sync that left the
 * collection in step with the server (docs/interface.md, "What a sync does with the inbox", step 5),
 * and published as ROOT/index/<client>.idx by the .old rule (afv_index_publish).
 *
 * The collection is pushed to the build (afv_index.h): the note types (rsl_notetypes_foreach), then
 * the notes of each type the index takes (rsl_notes_foreach), in passes while the build asks for
 * another (a range of keys a pass when they do not all fit in the memory given). */
#ifndef AFV_INDEX_RSLIB_H
#define AFV_INDEX_RSLIB_H

#include <stdint.h>

#include "afv_rslib.h"
#include "arena.h"
#include "fs.h"

typedef struct {
    int requests;  /* clients that asked */
    int published; /* indexes written */
    int64_t keys;  /* their keys, summed */
} AfvIndexRun;

/* Every client's index. mod_ms: the collection's col.mod (rsl_collection_info); now_ms: the time;
 * notes: the collection's notes (rsl_get_counts). The builder gets the memory one pass needs for that
 * many notes (afv_index_mem_for), or the arena's free space when that is less (a build that does not
 * fit reads the notes again, a range of keys a pass). 0, or < 0 when the walk failed (the bridge, the
 * card); a client's request that is not valid is skipped and logged. */
int afv_index_rslib(rsl_ctx *ctx, const AfvFs *fs, const char *root, AfvArena *a, int64_t mod_ms, int64_t now_ms,
                    int64_t notes, void (*log)(void *ud, const char *line), void *log_ud, AfvIndexRun *run);

/* The Self-test page's dry run: every request parsed and its index built from the collection into
 * a sink that keeps nothing (no file written); run counts requests and keys. */
int afv_index_rslib_dry(rsl_ctx *ctx, const AfvFs *fs, const char *root, AfvArena *a, int64_t notes, AfvIndexRun *run);

#endif
