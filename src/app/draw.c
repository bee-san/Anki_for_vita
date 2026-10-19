/* The pages' drawing (src/draw.h): Rubi_for_vita's settings/main.c helpers (text, wrapped_text with
 * its layout memo, centered_text, focus_card, badge, status_box, footer, header), with this app's
 * names. */
#include "draw.h"

#include <stdio.h>
#include <string.h>
#include <vita2d.h>

#include "text_layout.h"

static vita2d_pvf *font;
/* Calibrated from full-width glyph advances, not PVF's nominal line height (Rubi's rule). */
static float font_em = 18.0f;
static AfvTextMemo memo;

int afv_draw_init(void)
{
    static const char *const samples[] = {"\xE3\x81\x82", "\xE6\xBC\xA2", "\xEF\xBC\xB7"}; /* あ 漢 Ｗ */
    int em = 0;
    font = vita2d_load_default_pvf();
    if (!font)
        return -1;
    for (int i = 0; i < 3; i++) {
        int w = vita2d_pvf_text_width(font, 1.0f, samples[i]);
        if (w > em)
            em = w;
    }
    if (em > 0)
        font_em = (float)em;
    afv_text_memo_clear(&memo);
    return 0;
}

void afv_draw_fini(void)
{
    if (font)
        vita2d_free_pvf(font);
    font = NULL;
}

static float scale(float pixels) { return pixels / font_em; }

void afv_text(int x, int y, unsigned color, float pixels, const char *s)
{
    vita2d_pvf_draw_text(font, x, y, color, scale(pixels), s);
}

int afv_text_width(float pixels, const char *s)
{
    return vita2d_pvf_text_width(font, scale(pixels), s);
}

void afv_wrapped(int x, int y, int width, unsigned color, float pixels, int line_height, int lines, const char *s)
{
    AfvTextLayout scratch;
    const AfvTextLayout *layout = afv_text_memo_layout(&memo, s, width, pixels, lines, afv_text_width, &scratch);
    char row[512];
    for (int r = 0; r < layout->rows; r++) {
        afv_text_layout_row(s, layout, r, row);
        afv_text(x, y + r * line_height, color, pixels, row);
    }
}

void afv_centered(int x, int y, int width, unsigned color, float pixels, const char *s)
{
    afv_text(x + (width - afv_text_width(pixels, s)) / 2, y, color, pixels, s);
}

void afv_rect(int x, int y, int width, int height, unsigned color)
{
    vita2d_draw_rectangle((float)x, (float)y, (float)width, (float)height, color);
}

void afv_card(int y, int height, int focus)
{
    afv_rect(24, y, 912, height, focus ? AFV_SELECTED : AFV_CARD);
    if (focus) {
        afv_rect(24, y, 4, height, AFV_ACCENT);
        afv_rect(24, y, 912, 2, AFV_ACCENT);
        afv_rect(24, y + height - 2, 912, 2, AFV_ACCENT);
        afv_rect(932, y, 4, height, AFV_ACCENT);
    }
}

void afv_badge(int x, int y, int width, int height, const char *label, int active)
{
    /* (inactive: the background's colour, which shows on a card whether it is focused or not) */
    afv_rect(x, y, width, height, active ? AFV_ACCENT : AFV_BG);
    afv_centered(x, y + height / 2 + 9, width, active ? AFV_BG : AFV_WHITE, 26, label);
}

void afv_header(const char *const *tabs, int page, const char *version)
{
    static int version_x;
    afv_rect(0, 0, 960, 4, AFV_ACCENT);
    afv_text(24, 35, AFV_WHITE, 32, "Anki for Vita");
    if (!version_x)
        version_x = 24 + afv_text_width(32, "Anki for Vita") + 14;
    afv_text(version_x, 34, AFV_DIM, 22, version);
    afv_text(744, 34, AFV_DIM, 24, "Select: page");
    for (int i = 0; i < AFV_PAGES; i++) {
        afv_rect(AFV_TAB_X(i), AFV_TAB_Y, AFV_TAB_W, AFV_TAB_H, page == i ? AFV_ACCENT : AFV_CARD);
        afv_centered(AFV_TAB_X(i), AFV_TAB_Y + 33, AFV_TAB_W, page == i ? AFV_BG : AFV_WHITE, 28, tabs[i]);
    }
}

void afv_footer(const char *message, int error, const char *controls)
{
    afv_rect(24, AFV_FOOTER_Y, 912, AFV_FOOTER_H, AFV_CARD);
    vita2d_enable_clipping();
    vita2d_set_clip_rectangle(24, AFV_FOOTER_Y + 2, 936, AFV_FOOTER_Y + AFV_FOOTER_H);
    afv_wrapped(40, AFV_FOOTER_TEXT_Y, 880, error ? AFV_OFF : AFV_WHITE, 24, 28, AFV_FOOTER_LINES, message);
    vita2d_disable_clipping();
    afv_wrapped(24, AFV_HINTS_Y, 912, AFV_DIM, 24, 26, 1, controls);
}

void afv_progress_bar(int x, int y, int width, int height, uint64_t done, uint64_t total)
{
    afv_rect(x, y, width, height, AFV_BG);
    if (total)
        afv_rect(x, y, (int)((uint64_t)width * (done > total ? total : done) / total), height, AFV_ACCENT);
}
