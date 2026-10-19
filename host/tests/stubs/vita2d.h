/* Host-only libvita2d: the drawing calls the app makes, recorded per frame (sdk.c), with stub text
 * metrics (10 units for an ASCII character, 18 for any other, at scale 1: an 18-unit em). The Vita
 * build never includes it. */
#ifndef AFV_TEST_VITA2D_H
#define AFV_TEST_VITA2D_H
#include <stdint.h>
typedef struct vita2d_pvf vita2d_pvf;
int vita2d_init(void);
int vita2d_fini(void);
void vita2d_set_clear_color(unsigned int color);
void vita2d_start_drawing(void);
void vita2d_end_drawing(void);
int vita2d_common_dialog_update(void);
void vita2d_swap_buffers(void);
void vita2d_clear_screen(void);
void vita2d_wait_rendering_done(void);
void vita2d_enable_clipping(void);
void vita2d_disable_clipping(void);
void vita2d_set_clip_rectangle(int x_min, int y_min, int x_max, int y_max);
void vita2d_draw_rectangle(float x, float y, float w, float h, unsigned int color);
vita2d_pvf *vita2d_load_default_pvf(void);
void vita2d_free_pvf(vita2d_pvf *font);
int vita2d_pvf_draw_text(vita2d_pvf *font, int x, int y, unsigned int color, float scale, const char *text);
int vita2d_pvf_text_width(vita2d_pvf *font, float scale, const char *text);
#endif
