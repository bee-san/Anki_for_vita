/* The system keyboard (SceImeDialog) for one line of text: a server address, a user name, a
 * password. As Rubi_for_vita's Games search (settings/search.c; third_party/README.md), but with the keyboard's type, its password
 * mode and a bound in bytes, and every buffer that held the text wiped before it returns. */
#ifndef AFV_TEXT_ENTRY_H
#define AFV_TEXT_ENTRY_H
#include <stddef.h>

/* The most characters (UTF-16 units) a field takes: a server address of 255 bytes is the longest. */
#define AFV_TEXT_ENTRY_CHARS 255

enum {
    AFV_TEXT_PLAIN,    /* any text (SCE_IME_TYPE_DEFAULT) */
    AFV_TEXT_URL,      /* an address (SCE_IME_TYPE_URL) */
    AFV_TEXT_MAIL,     /* an e-mail address (SCE_IME_TYPE_MAIL) */
    AFV_TEXT_PASSWORD  /* masked (SCE_IME_DIALOG_TEXTBOX_MODE_PASSWORD), no prediction, not trimmed */
};

typedef struct {
    const char *title;    /* UTF-8, at most 64 characters */
    const char *initial;  /* UTF-8 or NULL (a password field never has one) */
    int kind;             /* AFV_TEXT_* */
    unsigned max_chars;   /* characters the keyboard takes, at most AFV_TEXT_ENTRY_CHARS */
} AfvTextEntry;

/* Runs the keyboard, drawing a frame with draw(ud) while it is open. 1: accepted, out holds the text
 * (UTF-8, trimmed of white space at both ends unless a password), 0: cancelled (out ""), < 0: the
 * system's error, or AFV_E_TOO_LARGE when the text needs more than cap - 1 bytes (out ""). */
int afv_text_entry(const AfvTextEntry *e, char *out, size_t cap, void (*draw)(void *ud), void *ud);

#endif
