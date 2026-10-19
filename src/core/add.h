/* Notes added to the local collection before a sync (docs/engine.md): the inbox's notes
 * (docs/interface.md) with stable GUIDs, fields by name, a note type found by its id, else by its
 * name, else added from the client's schema-11 JSON (a new note type: never a schema change), a
 * deck by its name (else created), and the cards the note type's "req" rules give (rslib's card
 * generation for standard note types; cloze note types are refused). A GUID the collection has
 * already is not added again ("present"); with a duplicate check, a note whose listed fields
 * (after HTML is stripped) equal a note's of that type is not added either ("duplicate"). Every
 * row goes in pending (usn -1), so the next normal sync sends it, and col.mod moves on. */
#ifndef AFV_ADD_H
#define AFV_ADD_H

#include <stddef.h>
#include <stdint.h>

#include "col.h"

#define AFV_ADD_FIELDS_MAX 64
#define AFV_ADD_BATCH_MAX 512

typedef struct {
    const char *name, *value; /* the field's name, its HTML */
} AfvAddField;

typedef struct {
    const char *guid;           /* at most 64 bytes, no control characters */
    int64_t notetype_id;        /* 0: by name */
    const char *notetype_name;
    const char *notetype_json;  /* NULL, or the schema-11 note type added when neither is found */
    size_t notetype_json_len;
    const char *deck;           /* its name */
    int64_t deck_id;            /* the id for a new deck (0: from the time) */
    const AfvAddField *fields;
    int n_fields;
    const char *tags;           /* space-separated, "" none */
    int64_t created;            /* seconds UTC: the note's id and mod come from it (0: now) */
    const char *dup_fields[4];  /* the duplicate check's fields (n_dup of them; 0: no check) */
    int n_dup;
} AfvAddNote;

enum { AFV_ADD_ADDED = 1, AFV_ADD_PRESENT = 2, AFV_ADD_DUPLICATE = 3 };

typedef struct {
    int result;     /* AFV_ADD_*, or 0 when rc < 0 */
    int rc;         /* 0, or why this note was not added (AFV_E_*) */
    int64_t nid;    /* the note's id (added, present or the duplicate's) */
    int cards;      /* cards made */
    char message[96]; /* why it was rejected (no field values in it) */
} AfvAddResult;

/* Adds the batch (at most AFV_ADD_BATCH_MAX notes) in one transaction: res[i] for notes[i]. One
 * scan of the notes finds the GUIDs present; a note that cannot be added (an unknown note type
 * without JSON, a field the note type does not have, a cloze note type) is rejected with its rc
 * and message. now: seconds UTC. AFV_OK, or < 0 when the transaction failed (nothing added). */
int afv_add_notes(AfvCol *c, AfvArena *a, const AfvAddNote *notes, int n, int64_t now, AfvAddResult *res);
/* The interface's GUID for a note without one: base91 (Anki's alphabet) of the first 64 bits of
 * the SHA-256 of "<client>:<id>". */
void afv_add_derive_guid(const char *client, const char *id, char out[16]);

#endif
