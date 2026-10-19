/* Wrapped text for the pages (src/app/draw.c afv_wrapped), laid out once and drawn many times. A
 * layout is where each drawn row starts in the source string, how many bytes it takes and whether it
 * ends in "..."; it is computed by the measurement rule of Rubi_for_vita's app (the widest prefix
 * whose PVF width fits, cut back to its last space when the text goes on). Measuring is what costs:
 * every prefix of a row is measured, so a row of n characters costs about n * n / 2 glyph
 * measurements, and the memo keeps the layouts of the texts drawn every frame. From Rubi_for_vita's
 * settings/text_layout.h (third_party/README.md). */
#ifndef AFV_SETTINGS_TEXT_LAYOUT_H
#define AFV_SETTINGS_TEXT_LAYOUT_H
#include <stdint.h>

/* The text's width in pixels at a size (main.c: vita2d_pvf_text_width). */
typedef int (*AfvTextMeasure)(float pixels, const char *s);

/* The most rows a layout holds; the app asks for at most 2. */
#define AFV_TEXT_ROWS 6
/* A drawn row's bytes are at most this (fit_line's 512-byte row with "..."). */
#define AFV_TEXT_ROW_BYTES 508

typedef struct {
    unsigned start;         /* the row's text: source[start, start + bytes) */
    unsigned short bytes;
    unsigned char ellipsis; /* followed by "..." (the last row, text cut) */
} AfvTextRow;

typedef struct {
    unsigned char rows; /* rows drawn, an empty one included */
    AfvTextRow row[AFV_TEXT_ROWS];
} AfvTextLayout;

/* Lays s out in rows of at most width pixels, at most lines rows (clamped to
 * AFV_TEXT_ROWS), as wrapped_text draws it. */
void afv_text_layout(const char *s, int width, float pixels, int lines, AfvTextMeasure measure,
                     AfvTextLayout *out);
/* Row r's text, as drawn: out holds AFV_TEXT_ROW_BYTES + 4 bytes. */
void afv_text_layout_row(const char *s, const AfvTextLayout *layout, int r, char out[512]);

/* A few recent layouts by exact source text, width, size and rows: the
 * status line, the hints and the page header, which are drawn every frame
 * and change only on an event. Text longer than AFV_TEXT_MEMO_TEXT - 1 bytes
 * is laid out every time, as before. */
#define AFV_TEXT_MEMO 16
#define AFV_TEXT_MEMO_TEXT 256
typedef struct {
    uint32_t hash;
    unsigned used;          /* 0: empty; else the memo's clock at the last use */
    unsigned short bytes;   /* strlen of text */
    int width;
    unsigned char lines;
    float pixels;
    AfvTextLayout layout;
    char text[AFV_TEXT_MEMO_TEXT];
} AfvTextMemoEntry;
typedef struct {
    AfvTextMemoEntry entry[AFV_TEXT_MEMO];
    unsigned clock, hits, misses;
} AfvTextMemo;

/* s's layout: the memo's when it has one, else computed (into the least
 * recently used entry, or into *scratch for text too long to keep). */
const AfvTextLayout *afv_text_memo_layout(AfvTextMemo *memo, const char *s, int width, float pixels, int lines,
                                          AfvTextMeasure measure, AfvTextLayout *scratch);
void afv_text_memo_clear(AfvTextMemo *memo);

#endif
