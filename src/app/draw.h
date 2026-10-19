/* The pages' drawing, on libvita2d with the system font (ScePvf): Rubi_for_vita's Rubi app layout
 * grammar (settings/main.c; docs/settings-readability.md there; third_party/README.md): a 960 x 544
 * screen, the title row, four page tabs of 220 x 48, cards 912 pixels wide from x 24, 28-pixel
 * titles, 24-pixel text, a 3-line status box above the controls line. Text sizes are em targets
 * calibrated from full-width glyph advances, as there; PVF widths on a console are unmeasured. */
#ifndef AFV_DRAW_H
#define AFV_DRAW_H
#include <stdint.h>

#define AFV_BG 0xFF170F09u       /* RGBA8(9, 15, 23, 255) */
#define AFV_CARD 0xFF2C1F15u     /* RGBA8(21, 31, 44, 255) */
#define AFV_SELECTED 0xFF463823u /* RGBA8(35, 56, 70, 255) */
#define AFV_WHITE 0xFFFFF4EEu    /* RGBA8(238, 244, 255, 255) */
#define AFV_DIM 0xFFDECFC1u      /* RGBA8(193, 207, 222, 255) */
#define AFV_ACCENT 0xFFCFDC5Bu   /* RGBA8(91, 220, 207, 255) */
#define AFV_OFF 0xFFA7A0F4u      /* RGBA8(244, 160, 167, 255): errors */

#ifdef AFV_TEST_BUILD /* (src/app/flavour.h: the test build's fifth page, Self-test) */
#define AFV_PAGES 5
#define AFV_TAB_W 176
#define AFV_TAB_PITCH 184
#else
#define AFV_PAGES 4
#define AFV_TAB_W 220
#define AFV_TAB_PITCH 228
#endif
#define AFV_TAB_Y 52
#define AFV_TAB_H 48
#define AFV_TAB_X(i) (24 + (i) * AFV_TAB_PITCH)
#define AFV_CONTENT_Y 112   /* below the tabs */
#define AFV_CONTENT_END 408 /* above the status box */
#define AFV_FOOTER_Y 416
#define AFV_FOOTER_H 92
#define AFV_FOOTER_TEXT_Y 443
#define AFV_FOOTER_LINES 3
#define AFV_HINTS_Y 535     /* the controls line's baseline */

/* Loads the font and measures its em (0), or < 0 when there is no font. */
int afv_draw_init(void);
void afv_draw_fini(void);

void afv_text(int x, int y, unsigned color, float pixels, const char *s);
int afv_text_width(float pixels, const char *s);
/* s in at most lines rows of width pixels (line_height apart), the last cut with "...". */
void afv_wrapped(int x, int y, int width, unsigned color, float pixels, int line_height, int lines, const char *s);
void afv_centered(int x, int y, int width, unsigned color, float pixels, const char *s);
void afv_rect(int x, int y, int width, int height, unsigned color);
/* A card 912 wide from x 24; focused: the selected colour and an accent frame. */
void afv_card(int y, int height, int focus);
/* A label in a box, filled with the accent when active, else with the background's colour. */
void afv_badge(int x, int y, int width, int height, const char *label, int active);
/* The title row and the tabs, page `page` chosen (names: AFV_PAGES). */
void afv_header(const char *const *tabs, int page, const char *version);
/* The status box (3 lines, the error colour when error) and the controls line. */
void afv_footer(const char *message, int error, const char *controls);
/* A bar of width pixels, done of total filled. */
void afv_progress_bar(int x, int y, int width, int height, uint64_t done, uint64_t total);

#endif
