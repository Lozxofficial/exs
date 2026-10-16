// 2D drawing on 32-bit 0xAARRGGBB pixel buffers: rectangles, rounded
// rectangles, gradients, lines, images and anti-aliased text. Used by the
// display server and by the UI toolkit.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../fonts/ui_font.h"

#define RGB(r, g, b) (0xFF000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
#define RGBA(r, g, b, a) (((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
#define HEX(v) (0xFF000000u | (uint32_t)(v))
#define ALPHA(c) ((c) >> 24)
#define WITH_ALPHA(c, a) (((c) & 0xFFFFFF) | ((uint32_t)(a) << 24))

struct gfx_rect {
    int x, y, w, h;
};

struct gfx {
    uint32_t *px;
    int width, height;
    int stride;           // pixels per row
    struct gfx_rect clip; // drawing is limited to this
    int ox, oy;           // origin: added to every coordinate
};

// A canvas over an existing pixel buffer, clipped to its bounds.
void gfx_init(struct gfx *g, uint32_t *px, int width, int height, int stride);
// Narrows the clip to r (in current coordinates); returns the old clip.
struct gfx_rect gfx_push_clip(struct gfx *g, int x, int y, int w, int h);
void gfx_set_clip(struct gfx *g, struct gfx_rect clip);

bool gfx_rect_intersect(struct gfx_rect a, struct gfx_rect b, struct gfx_rect *out);
struct gfx_rect gfx_rect_union(struct gfx_rect a, struct gfx_rect b);
bool gfx_rect_contains(struct gfx_rect r, int x, int y);

uint32_t gfx_blend(uint32_t dst, uint32_t src, unsigned alpha);
uint32_t gfx_mix(uint32_t a, uint32_t b, unsigned t); // t 0..255: a -> b
uint32_t gfx_lighten(uint32_t c, int amount);         // negative darkens

void gfx_clear(struct gfx *g, uint32_t color); // whole clip, no blending
void gfx_fill(struct gfx *g, int x, int y, int w, int h, uint32_t color);
void gfx_outline(struct gfx *g, int x, int y, int w, int h, uint32_t color);
void gfx_hline(struct gfx *g, int x, int y, int w, uint32_t color);
void gfx_vline(struct gfx *g, int x, int y, int h, uint32_t color);
void gfx_line(struct gfx *g, int x0, int y0, int x1, int y1, uint32_t color);
void gfx_gradient(struct gfx *g, int x, int y, int w, int h, uint32_t top, uint32_t bottom);
// Rounded rectangles with anti-aliased corners.
void gfx_round_fill(struct gfx *g, int x, int y, int w, int h, int r, uint32_t color);
void gfx_round_outline(struct gfx *g, int x, int y, int w, int h, int r, uint32_t color);
void gfx_round_gradient(struct gfx *g, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom);
void gfx_circle_fill(struct gfx *g, int cx, int cy, int r, uint32_t color);
// A soft shadow around the rectangle x, y, w, h (drawn outside it).
void gfx_shadow(struct gfx *g, int x, int y, int w, int h, int radius, int spread, unsigned strength);
// Copies pixels; with `blend` the source alpha is honoured.
void gfx_blit(struct gfx *g, int x, int y, const uint32_t *src, int w, int h, int stride, bool blend);
// A one-colour image from an 8-bit coverage mask (icons).
void gfx_mask(struct gfx *g, int x, int y, const uint8_t *mask, int w, int h, uint32_t color);

// Text: UTF-8, drawn with its baseline at y. Returns the advance in pixels.
int gfx_text(struct gfx *g, int x, int y, const struct ui_font *f, const char *s, uint32_t color);
int gfx_text_n(struct gfx *g, int x, int y, const struct ui_font *f, const char *s, int bytes, uint32_t color);
int gfx_char(struct gfx *g, int x, int y, const struct ui_font *f, uint32_t code, uint32_t color);
int gfx_text_width(const struct ui_font *f, const char *s);
int gfx_text_width_n(const struct ui_font *f, const char *s, int bytes);
int gfx_char_width(const struct ui_font *f, uint32_t code);
int gfx_line_height(const struct ui_font *f);
// Byte index in s closest to pixel offset x.
int gfx_text_hit(const struct ui_font *f, const char *s, int x);
// Draws s, shortened with an ellipsis to fit max_w.
int gfx_text_fit(struct gfx *g, int x, int y, const struct ui_font *f, const char *s, int max_w, uint32_t color);

// UTF-8: decodes one character, advancing *s; 0 at the end.
uint32_t utf8_next(const char **s);
int utf8_encode(uint32_t code, char *out); // returns bytes written (1..4)
int utf8_prev(const char *s, int pos);     // index of the character before pos
int utf8_next_pos(const char *s, int pos); // index of the character after pos
