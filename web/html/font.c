// Text for web pages: any font size from exsui's pre-rendered fonts, scaled
// with bilinear filtering, plus bold, italic (slanted) and monospace.
#include <math.h>
#include <string.h>
#include "exs_css.h"
#include "web_layout.h"

static const struct ui_glyph *glyph(const struct ui_font *f, uint32_t code) {
    int lo = 0, hi = f->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (f->glyphs[mid].code == code) return &f->glyphs[mid];
        if (f->glyphs[mid].code < code) lo = mid + 1;
        else hi = mid - 1;
    }
    return 0;
}

// characters the fonts lack, drawn as ones they have
static uint32_t substitute(uint32_t c) {
    switch (c) {
    case 0xA0: case 0x2002: case 0x2003: case 0x2009: case 0x202F: return ' ';
    case 0x2010: case 0x2011: case 0x2212: return '-';
    case 0x201A: return ',';
    case 0x201E: return '"';
    case 0x2032: return '\'';
    case 0x2033: return '"';
    case 0x2039: return '<';
    case 0x203A: return '>';
    case 0x2192: case 0x21D2: return 0x2192;
    case 0x25CF: return 0x2022;
    case 0x2714: return 0x2713;
    case 0x2716: case 0x2717: case 0x2718: return 0x2715;
    }
    return c;
}

static const struct ui_glyph *find(const struct ui_font *f, uint32_t c) {
    const struct ui_glyph *g = glyph(f, c);
    if (g) return g;
    g = glyph(f, substitute(c));
    return g ? g : glyph(f, '?');
}

void web_font(const struct css_style *st, struct web_font *out) {
    float size = st->font_size > 1 ? st->font_size : 16;
    int bold = st->font_weight >= 600;
    const struct ui_font *f;
    if (st->family == CSS_FAMILY_MONO) f = bold ? &ui_font_mono_bold : &ui_font_mono;
    else if (bold) f = size >= 17 ? &ui_font_large : &ui_font_bold;
    else f = size <= 12.5f ? &ui_font_small : &ui_font_regular;
    out->f = f;
    out->size = size;
    out->scale = size / (float)f->size;
    out->italic = st->italic;
    out->ascent = f->ascent * out->scale;
    out->descent = f->descent * out->scale;
    out->letter_spacing = st->letter_spacing;
    out->word_spacing = st->word_spacing;
    out->small_caps = st->small_caps;
}

static uint32_t next_char(const char **s, const char *end) {
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = *p++;
    if (c >= 0x80) {
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        c &= extra == 3 ? 0x07 : extra == 2 ? 0x0F : 0x1F;
        if (!extra) c = 0xFFFD;
        while (extra-- && (const char *)p < end && (*p & 0xC0) == 0x80) c = (c << 6) | (*p++ & 0x3F);
    }
    *s = (const char *)p;
    return c;
}

float web_char_width(const struct web_font *f, uint32_t c) {
    if (c == '\t') c = ' ';
    const struct ui_glyph *g = find(f->f, c);
    float w = g ? g->advance / 64.0f * f->scale : 0;
    w += f->letter_spacing;
    if (c == ' ') w += f->word_spacing;
    return w;
}

float web_text_width(const struct web_font *f, const char *s, int len) {
    const char *end = s + len;
    float w = 0;
    while (s < end) w += web_char_width(f, next_char(&s, end));
    return w;
}

static inline unsigned div255(unsigned x) { return (x + 1 + (x >> 8)) >> 8; }

// one glyph with its pen at x (pixels, fractional) and baseline at y
static void draw_glyph(struct gfx *g, const struct web_font *wf, const struct ui_glyph *gl, float x, int y,
                       uint32_t color) {
    if (!gl->w || !gl->h) return;
    const struct ui_font *f = wf->f;
    const uint8_t *bm = f->bitmap + gl->offset;
    float s = wf->scale;
    float left = x + gl->bx * s;
    float top = y - gl->by * s;
    int dx0 = (int)floorf(left), dy0 = (int)floorf(top);
    int dw = (int)ceilf(left + gl->w * s) - dx0 + 1, dh = (int)ceilf(top + gl->h * s) - dy0 + 1;
    float slant = wf->italic ? 0.21f : 0;
    int extra = wf->italic ? (int)ceilf(gl->by * s * slant) + 1 : 0;
    struct gfx_rect r;
    struct gfx_rect want = {dx0 + g->ox, dy0 + g->oy, dw + extra, dh};
    if (!gfx_rect_intersect(g->clip, want, &r)) return;
    unsigned ca = ALPHA(color);
    for (int py = r.y; py < r.y + r.h; py++) {
        float ly = (float)(py - g->oy) + 0.5f;                    // pixel centre, page units
        float sy = (ly - top) / s - 0.5f;                          // source row
        float shift = slant * ((float)y - ly);                     // italic: rows above the baseline move right
        int y0 = (int)floorf(sy);
        float fy = sy - (float)y0;
        if (y0 < -1 || y0 >= gl->h) continue;
        uint32_t *row = &g->px[(long)py * g->stride];
        for (int px = r.x; px < r.x + r.w; px++) {
            float lx = (float)(px - g->ox) + 0.5f - shift;
            float sx = (lx - left) / s - 0.5f;
            int x0 = (int)floorf(sx);
            if (x0 < -1 || x0 >= gl->w) continue;
            float fx = sx - (float)x0;
            float c00 = 0, c10 = 0, c01 = 0, c11 = 0;
            if (y0 >= 0) {
                if (x0 >= 0) c00 = bm[y0 * gl->w + x0];
                if (x0 + 1 < gl->w) c10 = bm[y0 * gl->w + x0 + 1];
            }
            if (y0 + 1 < gl->h) {
                if (x0 >= 0) c01 = bm[(y0 + 1) * gl->w + x0];
                if (x0 + 1 < gl->w) c11 = bm[(y0 + 1) * gl->w + x0 + 1];
            }
            float cov = (c00 * (1 - fx) + c10 * fx) * (1 - fy) + (c01 * (1 - fx) + c11 * fx) * fy;
            if (cov < 1) continue;
            unsigned a = div255(ca * (unsigned)(cov > 255 ? 255 : cov));
            row[px] = gfx_blend(row[px], color, a);
        }
    }
}

float web_draw_text(struct gfx *g, const struct web_font *f, float x, int y, const char *s, int len, uint32_t color) {
    const char *end = s + len;
    float start = x;
    while (s < end) {
        uint32_t c = next_char(&s, end);
        if (c == '\t') c = ' ';
        const struct ui_glyph *gl = find(f->f, c);
        if (gl && c != ' ') draw_glyph(g, f, gl, x, y, color);
        x += web_char_width(f, c);
    }
    return x - start;
}

int web_text_fit(const struct web_font *f, const char *s, int len, float max_w) {
    const char *p = s, *end = s + len;
    float w = 0;
    while (p < end) {
        const char *q = p;
        w += web_char_width(f, next_char(&q, end));
        if (w > max_w) break;
        p = q;
    }
    return (int)(p - s);
}
