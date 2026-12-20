/* smo_hud.h - PC port: the runtime's pop-ups and boxes drawn in the game's own look (smo_hud.c). Render thread only. */
#ifndef SMO_HUD_H
#define SMO_HUD_H
#include <stdint.h>

int hud_ready(void);                               /* the game's pieces are loaded (once); 0 = draw the plain way */
int hud_begin(int w, int h);                       /* a new clear picture of w x h pixels */
void hud_end(unsigned char *bgra, int stride_px);  /* the picture into bgra, premultiplied alpha */

/* colours are 0xRRGGBBAA; positions in pixels of the picture, y down */
void hud_rect(float x, float y, float w, float h, uint32_t rgba);
void hud_panel(float x, float y, float w, float h, float r, uint32_t rgba, int shadow);   /* the confirm window's rounded box */
void hud_bar(float x, float y, float w, float h, float r);                                 /* the pause menu's chosen row: white, a soft shadow */
void hud_pill(float x, float y, float w, float h, uint32_t rgba);                          /* the info balloon of Cappy's hints */
void hud_cappy(float x, float y, float size);                                              /* Cappy, as that balloon shows him */
void hud_cursor(float x, float y, float size);                                             /* the cap cursor */
int  hud_keycap(float x, float y, float size, int vk);
void hud_arrow(float cx, float cy, float size, int left, uint32_t rgba);
void hud_save_icon(float cx, float cy, float size, float deg, uint32_t rgba);   /* the save icon, turned (white in the game: tinted here) */

enum { HUD_TITLE = 1, HUD_SHADOW = 2, HUD_RIGHT = 4, HUD_CENTRE = 8, HUD_OUTLINE = 16 };
float hud_text(float x, float y, float px, uint32_t rgba, int flags, const char *fmt, ...);
float hud_text_width(const char *utf8, float px, int flags);
int hud_has_glyphs(const char *utf8);
int hud_tag(const char *utf8, unsigned char *bgra, int maxw, int maxh, int win_h, int *w, int *h, int px);
#endif
