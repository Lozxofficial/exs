// 2D drawing on 0xAARRGGBB pixel buffers.
#include "exs_gfx.h"
#include <string.h>

void gfx_init(struct gfx *g, uint32_t *px, int width, int height, int stride) {
    g->px = px;
    g->width = width;
    g->height = height;
    g->stride = stride;
    g->clip = (struct gfx_rect){0, 0, width, height};
    g->ox = g->oy = 0;
}

bool gfx_rect_intersect(struct gfx_rect a, struct gfx_rect b, struct gfx_rect *out) {
    int x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
    int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    if (x1 <= x0 || y1 <= y0) {
        *out = (struct gfx_rect){0, 0, 0, 0};
        return false;
    }
    *out = (struct gfx_rect){x0, y0, x1 - x0, y1 - y0};
    return true;
}

struct gfx_rect gfx_rect_union(struct gfx_rect a, struct gfx_rect b) {
    if (a.w <= 0 || a.h <= 0) return b;
    if (b.w <= 0 || b.h <= 0) return a;
    int x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y;
    int x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return (struct gfx_rect){x0, y0, x1 - x0, y1 - y0};
}

bool gfx_rect_contains(struct gfx_rect r, int x, int y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

struct gfx_rect gfx_push_clip(struct gfx *g, int x, int y, int w, int h) {
    struct gfx_rect old = g->clip, r = {x + g->ox, y + g->oy, w, h};
    gfx_rect_intersect(old, r, &g->clip);
    return old;
}

void gfx_set_clip(struct gfx *g, struct gfx_rect clip) { g->clip = clip; }

static inline unsigned div255(unsigned x) { return (x + 1 + (x >> 8)) >> 8; }

uint32_t gfx_blend(uint32_t dst, uint32_t src, unsigned a) {
    if (a >= 255) return src | 0xFF000000u;
    if (a == 0) return dst;
    unsigned ia = 255 - a;
    unsigned rb = (src & 0xFF00FF) * a + (dst & 0xFF00FF) * ia;
    unsigned g = (src & 0x00FF00) * a + (dst & 0x00FF00) * ia;
    // per-channel divide by 255 on both packed red/blue lanes
    rb = ((rb + 0x010001 + ((rb >> 8) & 0xFF00FF)) >> 8) & 0xFF00FF;
    g = ((g + 0x000100 + ((g >> 8) & 0x00FF00)) >> 8) & 0x00FF00;
    unsigned da = dst >> 24;
    unsigned oa = a + div255(da * ia);
    return (oa << 24) | rb | g;
}

uint32_t gfx_mix(uint32_t a, uint32_t b, unsigned t) {
    uint32_t c = gfx_blend(a, b, t);
    unsigned al = div255((a >> 24) * (255 - t) + (b >> 24) * t);
    return (c & 0xFFFFFF) | (al << 24);
}

uint32_t gfx_lighten(uint32_t c, int amount) {
    int r = (c >> 16) & 0xFF, gr = (c >> 8) & 0xFF, b = c & 0xFF;
    r += amount, gr += amount, b += amount;
    r = r < 0 ? 0 : r > 255 ? 255 : r;
    gr = gr < 0 ? 0 : gr > 255 ? 255 : gr;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    return (c & 0xFF000000u) | (r << 16) | (gr << 8) | b;
}

static inline void put(struct gfx *g, int x, int y, uint32_t color, unsigned alpha) {
    // x, y are absolute and already clipped
    uint32_t *p = &g->px[(long)y * g->stride + x];
    unsigned a = div255(ALPHA(color) * alpha);
    *p = gfx_blend(*p, color, a);
}

static inline bool clip_point(struct gfx *g, int x, int y) { return gfx_rect_contains(g->clip, x, y); }

// The visible part of a rectangle in absolute coordinates.
static bool clip_rect(struct gfx *g, int x, int y, int w, int h, struct gfx_rect *out) {
    return gfx_rect_intersect(g->clip, (struct gfx_rect){x + g->ox, y + g->oy, w, h}, out);
}

void gfx_clear(struct gfx *g, uint32_t color) {
    for (int y = g->clip.y; y < g->clip.y + g->clip.h; y++) {
        uint32_t *row = &g->px[(long)y * g->stride + g->clip.x];
        for (int x = 0; x < g->clip.w; x++) row[x] = color;
    }
}

void gfx_fill(struct gfx *g, int x, int y, int w, int h, uint32_t color) {
    struct gfx_rect r;
    if (!clip_rect(g, x, y, w, h, &r)) return;
    unsigned a = ALPHA(color);
    if (a == 0) return;
    for (int yy = r.y; yy < r.y + r.h; yy++) {
        uint32_t *row = &g->px[(long)yy * g->stride + r.x];
        if (a == 255)
            for (int xx = 0; xx < r.w; xx++) row[xx] = color;
        else
            for (int xx = 0; xx < r.w; xx++) row[xx] = gfx_blend(row[xx], color, a);
    }
}

void gfx_hline(struct gfx *g, int x, int y, int w, uint32_t color) { gfx_fill(g, x, y, w, 1, color); }
void gfx_vline(struct gfx *g, int x, int y, int h, uint32_t color) { gfx_fill(g, x, y, 1, h, color); }

void gfx_outline(struct gfx *g, int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    gfx_hline(g, x, y, w, color);
    if (h > 1) gfx_hline(g, x, y + h - 1, w, color);
    if (h > 2) {
        gfx_vline(g, x, y + 1, h - 2, color);
        if (w > 1) gfx_vline(g, x + w - 1, y + 1, h - 2, color);
    }
}

void gfx_line(struct gfx *g, int x0, int y0, int x1, int y1, uint32_t color) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        int ax = x0 + g->ox, ay = y0 + g->oy;
        if (clip_point(g, ax, ay)) put(g, ax, ay, color, 255);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) err += dy, x0 += sx;
        if (e2 <= dx) err += dx, y0 += sy;
    }
}

void gfx_gradient(struct gfx *g, int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
    struct gfx_rect r;
    if (h <= 0 || !clip_rect(g, x, y, w, h, &r)) return;
    for (int yy = r.y; yy < r.y + r.h; yy++) {
        int t = h > 1 ? (yy - (y + g->oy)) * 255 / (h - 1) : 0;
        uint32_t c = gfx_mix(top, bottom, t);
        unsigned a = ALPHA(c);
        uint32_t *row = &g->px[(long)yy * g->stride + r.x];
        for (int xx = 0; xx < r.w; xx++) row[xx] = a == 255 ? c : gfx_blend(row[xx], c, a);
    }
}

// Coverage (0..255) of pixel (col, row) by a circle of radius r centred on
// the grid point (cx, cy), sampled 4x4.
static unsigned corner_cover(int col, int row, int cx, int cy, int r) {
    if (r <= 0) return 0;
    long rr = (long)r * r * 64, hits = 0;
    for (int sy = 0; sy < 4; sy++)
        for (int sx = 0; sx < 4; sx++) {
            long dx = col * 8L + sx * 2 + 1 - cx * 8L, dy = row * 8L + sy * 2 + 1 - cy * 8L;
            if (dx * dx + dy * dy <= rr) hits++;
        }
    return hits * 255 / 16;
}

static void round_shape(struct gfx *g, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom,
                        bool outline) {
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r < 0) r = 0;
    struct gfx_rect vis;
    if (!clip_rect(g, x, y, w, h, &vis)) return;
    int ax = x + g->ox, ay = y + g->oy;
    for (int yy = vis.y; yy < vis.y + vis.h; yy++) {
        int row = yy - ay;
        uint32_t color = top == bottom ? top : gfx_mix(top, bottom, h > 1 ? row * 255 / (h - 1) : 0);
        bool corner_row = row < r || row >= h - r;
        for (int xx = vis.x; xx < vis.x + vis.w; xx++) {
            int col = xx - ax;
            unsigned cover = 255;
            if (corner_row && (col < r || col >= w - r)) {
                int cx = col < r ? r : w - r, cy = row < r ? r : h - r;
                cover = corner_cover(col, row, cx, cy, r);
                if (outline) {
                    unsigned inner = corner_cover(col, row, cx, cy, r - 1);
                    cover = cover > inner ? cover - inner : 0;
                }
            } else if (outline && row != 0 && row != h - 1 && col != 0 && col != w - 1) {
                if (col > 0 && col < w - 1) xx = ax + w - 2; // skip the inside of the row
                continue;
            }
            if (cover) put(g, xx, yy, color, cover);
        }
    }
}

void gfx_round_fill(struct gfx *g, int x, int y, int w, int h, int r, uint32_t color) {
    round_shape(g, x, y, w, h, r, color, color, false);
}

void gfx_round_outline(struct gfx *g, int x, int y, int w, int h, int r, uint32_t color) {
    round_shape(g, x, y, w, h, r, color, color, true);
}

void gfx_round_gradient(struct gfx *g, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom) {
    round_shape(g, x, y, w, h, r, top, bottom, false);
}

void gfx_circle_fill(struct gfx *g, int cx, int cy, int r, uint32_t color) {
    gfx_round_fill(g, cx - r, cy - r, 2 * r, 2 * r, r, color);
}

void gfx_shadow(struct gfx *g, int x, int y, int w, int h, int radius, int spread, unsigned strength) {
    // concentric rounded outlines fading out
    for (int i = spread; i >= 1; i--) {
        unsigned a = strength * (spread - i + 1) * (spread - i + 1) / ((spread + 1) * (spread + 1));
        gfx_round_outline(g, x - i, y - i + spread / 3, w + 2 * i, h + 2 * i, radius + i, RGBA(0, 0, 0, a));
    }
}

void gfx_blit(struct gfx *g, int x, int y, const uint32_t *src, int w, int h, int stride, bool blend) {
    struct gfx_rect r;
    if (!clip_rect(g, x, y, w, h, &r)) return;
    int sx = r.x - (x + g->ox), sy = r.y - (y + g->oy);
    for (int yy = 0; yy < r.h; yy++) {
        uint32_t *d = &g->px[(long)(r.y + yy) * g->stride + r.x];
        const uint32_t *s = &src[(long)(sy + yy) * stride + sx];
        if (!blend) {
            memcpy(d, s, r.w * 4);
            continue;
        }
        for (int xx = 0; xx < r.w; xx++) {
            unsigned a = s[xx] >> 24;
            if (a == 255) d[xx] = s[xx];
            else if (a) d[xx] = gfx_blend(d[xx], s[xx], a);
        }
    }
}

void gfx_mask(struct gfx *g, int x, int y, const uint8_t *mask, int w, int h, uint32_t color) {
    struct gfx_rect r;
    if (!clip_rect(g, x, y, w, h, &r)) return;
    int sx = r.x - (x + g->ox), sy = r.y - (y + g->oy);
    for (int yy = 0; yy < r.h; yy++)
        for (int xx = 0; xx < r.w; xx++) {
            unsigned m = mask[(sy + yy) * w + sx + xx];
            if (m) put(g, r.x + xx, r.y + yy, color, m);
        }
}

// --- text ---------------------------------------------------------------------------

uint32_t utf8_next(const char **sp) {
    const unsigned char *s = (const unsigned char *)*sp;
    uint32_t c = *s;
    if (!c) return 0;
    int n = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    if (n) c &= 0x3F >> n;
    s++;
    for (int i = 0; i < n; i++) {
        if ((*s & 0xC0) != 0x80) {
            c = 0xFFFD; // malformed
            break;
        }
        c = (c << 6) | (*s++ & 0x3F);
    }
    *sp = (const char *)s;
    return c;
}

int utf8_encode(uint32_t c, char *o) {
    if (c < 0x80) {
        o[0] = c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = 0xC0 | (c >> 6), o[1] = 0x80 | (c & 0x3F);
        return 2;
    }
    if (c < 0x10000) {
        o[0] = 0xE0 | (c >> 12), o[1] = 0x80 | ((c >> 6) & 0x3F), o[2] = 0x80 | (c & 0x3F);
        return 3;
    }
    o[0] = 0xF0 | (c >> 18), o[1] = 0x80 | ((c >> 12) & 0x3F), o[2] = 0x80 | ((c >> 6) & 0x3F);
    o[3] = 0x80 | (c & 0x3F);
    return 4;
}

int utf8_prev(const char *s, int pos) {
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

int utf8_next_pos(const char *s, int pos) {
    if (!s[pos]) return pos;
    pos++;
    while (s[pos] && ((unsigned char)s[pos] & 0xC0) == 0x80) pos++;
    return pos;
}

static const struct ui_glyph *find_glyph(const struct ui_font *f, uint32_t code) {
    int lo = 0, hi = f->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (f->glyphs[mid].code == code) return &f->glyphs[mid];
        if (f->glyphs[mid].code < code) lo = mid + 1;
        else hi = mid - 1;
    }
    return code == '?' ? 0 : find_glyph(f, '?');
}

int gfx_line_height(const struct ui_font *f) { return f->ascent + f->descent; }

int gfx_char_width(const struct ui_font *f, uint32_t code) {
    const struct ui_glyph *gl = find_glyph(f, code);
    return gl ? (gl->advance + 32) / 64 : 0;
}

// Draws one glyph with the pen at x (1/64 px) and returns the new pen.
static int draw_glyph(struct gfx *g, int pen, int y, const struct ui_font *f, uint32_t code, uint32_t color) {
    const struct ui_glyph *gl = find_glyph(f, code);
    if (!gl) return pen;
    int gx = (pen + 32) / 64 + gl->bx + g->ox, gy = y - gl->by + g->oy;
    struct gfx_rect r;
    if (gl->w && gfx_rect_intersect(g->clip, (struct gfx_rect){gx, gy, gl->w, gl->h}, &r)) {
        const uint8_t *bm = f->bitmap + gl->offset;
        for (int yy = r.y; yy < r.y + r.h; yy++) {
            const uint8_t *src = bm + (yy - gy) * gl->w + (r.x - gx);
            uint32_t *d = &g->px[(long)yy * g->stride + r.x];
            for (int xx = 0; xx < r.w; xx++) {
                unsigned cov = src[xx];
                if (!cov) continue;
                unsigned a = div255(ALPHA(color) * cov);
                d[xx] = gfx_blend(d[xx], color, a);
            }
        }
    }
    return pen + gl->advance;
}

int gfx_text_n(struct gfx *g, int x, int y, const struct ui_font *f, const char *s, int bytes, uint32_t color) {
    int pen = x * 64;
    const char *end = bytes < 0 ? 0 : s + bytes;
    while (*s && (!end || s < end)) {
        uint32_t c = utf8_next(&s);
        if (c == '\t') c = ' ';
        pen = draw_glyph(g, pen, y, f, c, color);
    }
    return (pen + 32) / 64 - x;
}

int gfx_text(struct gfx *g, int x, int y, const struct ui_font *f, const char *s, uint32_t color) {
    return gfx_text_n(g, x, y, f, s, -1, color);
}

int gfx_char(struct gfx *g, int x, int y, const struct ui_font *f, uint32_t code, uint32_t color) {
    return (draw_glyph(g, x * 64, y, f, code, color) + 32) / 64 - x;
}

int gfx_text_width_n(const struct ui_font *f, const char *s, int bytes) {
    int pen = 0;
    const char *end = bytes < 0 ? 0 : s + bytes;
    while (*s && (!end || s < end)) {
        const struct ui_glyph *gl = find_glyph(f, utf8_next(&s));
        if (gl) pen += gl->advance;
    }
    return (pen + 32) / 64;
}

int gfx_text_width(const struct ui_font *f, const char *s) { return gfx_text_width_n(f, s, -1); }

int gfx_text_hit(const struct ui_font *f, const char *s, int x) {
    int pen = 0, i = 0;
    while (s[i]) {
        const char *p = s + i;
        const struct ui_glyph *gl = find_glyph(f, utf8_next(&p));
        int adv = gl ? gl->advance : 0;
        if (pen + adv / 2 >= x * 64) return i;
        pen += adv;
        i = p - s;
    }
    return i;
}

int gfx_text_fit(struct gfx *g, int x, int y, const struct ui_font *f, const char *s, int max_w, uint32_t color) {
    if (gfx_text_width(f, s) <= max_w) return gfx_text(g, x, y, f, s, color);
    int ell = gfx_text_width(f, "\xE2\x80\xA6"); // …
    int pen = 0, i = 0;
    while (s[i]) {
        const char *p = s + i;
        const struct ui_glyph *gl = find_glyph(f, utf8_next(&p));
        int adv = gl ? gl->advance : 0;
        if ((pen + adv + 32) / 64 + ell > max_w) break;
        pen += adv;
        i = p - s;
    }
    int w = gfx_text_n(g, x, y, f, s, i, color);
    return w + gfx_text(g, x + w, y, f, "\xE2\x80\xA6", color);
}
