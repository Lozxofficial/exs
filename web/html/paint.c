// Painting a laid-out page onto an exsui canvas, and finding what is under
// the pointer. Boxes paint in CSS order, simplified: a box's background and
// borders, its block children, its floats, then its line content (inline box
// backgrounds, text, inline-blocks and images); positioned boxes go last,
// by z-index.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "exs_css.h"
#include "web_layout.h"

#define MAXI(a, b) ((a) > (b) ? (a) : (b))
#define MINI(a, b) ((a) < (b) ? (a) : (b))

struct painter {
    struct gfx *g;
    int sx, sy;       // scroll offset
    unsigned opacity; // 0-255, multiplied down the tree
    int vh;
};

static uint32_t fade(const struct painter *p, uint32_t c) {
    if (p->opacity >= 255) return c;
    unsigned a = (c >> 24) * p->opacity / 255;
    return (c & 0xFFFFFF) | (a << 24);
}

static void paint_box(struct painter *p, struct box *b);

static void draw_border_side(struct painter *p, int x, int y, int w, int h, int style, uint32_t color, int horizontal) {
    if (w <= 0 || h <= 0) return;
    color = fade(p, color);
    if (style == CSS_BORDER_DASHED || style == CSS_BORDER_DOTTED) {
        int thick = horizontal ? h : w;
        int dash = style == CSS_BORDER_DOTTED ? thick : MAXI(thick * 3, 4);
        int len = horizontal ? w : h;
        for (int k = 0; k < len; k += dash * 2) {
            int seg = MINI(dash, len - k);
            if (horizontal) gfx_fill(p->g, x + k, y, seg, h, color);
            else gfx_fill(p->g, x, y + k, w, seg, color);
        }
        return;
    }
    if (style == CSS_BORDER_DOUBLE && (horizontal ? h : w) >= 3) {
        int t = (horizontal ? h : w) / 3;
        if (horizontal) {
            gfx_fill(p->g, x, y, w, t, color);
            gfx_fill(p->g, x, y + h - t, w, t, color);
        } else {
            gfx_fill(p->g, x, y, t, h, color);
            gfx_fill(p->g, x + w - t, y, t, h, color);
        }
        return;
    }
    if (style == CSS_BORDER_INSET || style == CSS_BORDER_GROOVE) color = gfx_lighten(color, horizontal && y < 0 ? -40 : -40);
    gfx_fill(p->g, x, y, w, h, color);
}

static uint32_t border_color(const struct css_style *st, int side) {
    uint32_t c = st->border[side].color;
    int s = st->border[side].style;
    // inset/outset: darker on the top and left (inset) or bottom and right (outset)
    if (s == CSS_BORDER_INSET || s == CSS_BORDER_GROOVE)
        return (side == CSS_TOP || side == CSS_LEFT) ? gfx_lighten(c, -60) : gfx_lighten(c, 40);
    if (s == CSS_BORDER_OUTSET || s == CSS_BORDER_RIDGE)
        return (side == CSS_TOP || side == CSS_LEFT) ? gfx_lighten(c, 40) : gfx_lighten(c, -60);
    return c;
}

static void paint_background_and_borders(struct painter *p, const struct css_style *st, int x, int y, int w, int h,
                                         const int *bw, int open_left, int open_right) {
    int radius = (int)lroundf(st->border_radius);
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    uint32_t bg = st->background_color;
    int uniform = bw[0] == bw[1] && bw[1] == bw[2] && bw[2] == bw[3] && st->border[0].color == st->border[1].color &&
                  st->border[1].color == st->border[2].color && st->border[2].color == st->border[3].color &&
                  st->border[0].style == CSS_BORDER_SOLID;
    if (radius > 0 && open_left && open_right) {
        if (bw[0] && uniform) {
            gfx_round_fill(p->g, x, y, w, h, radius, fade(p, st->border[0].color));
            int t = bw[0];
            if (bg >> 24)
                gfx_round_fill(p->g, x + t, y + t, w - 2 * t, h - 2 * t, MAXI(0, radius - t), fade(p, bg));
            else
                gfx_round_fill(p->g, x + t, y + t, w - 2 * t, h - 2 * t, MAXI(0, radius - t), 0); // nothing
            return;
        }
        if (bg >> 24) gfx_round_fill(p->g, x, y, w, h, radius, fade(p, bg));
    } else if (bg >> 24) {
        gfx_fill(p->g, x, y, w, h, fade(p, bg));
    }
    if (bw[CSS_TOP])
        draw_border_side(p, x, y, w, bw[CSS_TOP], st->border[CSS_TOP].style, border_color(st, CSS_TOP), 1);
    if (bw[CSS_BOTTOM])
        draw_border_side(p, x, y + h - bw[CSS_BOTTOM], w, bw[CSS_BOTTOM], st->border[CSS_BOTTOM].style,
                         border_color(st, CSS_BOTTOM), 1);
    if (bw[CSS_LEFT] && open_left)
        draw_border_side(p, x, y + bw[CSS_TOP], bw[CSS_LEFT], h - bw[CSS_TOP] - bw[CSS_BOTTOM],
                         st->border[CSS_LEFT].style, border_color(st, CSS_LEFT), 0);
    if (bw[CSS_RIGHT] && open_right)
        draw_border_side(p, x + w - bw[CSS_RIGHT], y + bw[CSS_TOP], bw[CSS_RIGHT], h - bw[CSS_TOP] - bw[CSS_BOTTOM],
                         st->border[CSS_RIGHT].style, border_color(st, CSS_RIGHT), 0);
}

// --- images ---------------------------------------------------------------------------------

static void draw_image(struct painter *p, const struct web_image *img, int x, int y, int w, int h) {
    if (!img || w <= 0 || h <= 0 || img->w <= 0 || img->h <= 0) return;
    struct gfx *g = p->g;
    struct gfx_rect r;
    if (!gfx_rect_intersect(g->clip, (struct gfx_rect){x + g->ox, y + g->oy, w, h}, &r)) return;
    int ax = x + g->ox, ay = y + g->oy;
    for (int py = r.y; py < r.y + r.h; py++) {
        // bilinear when enlarging, nearest when shrinking (cheap and fine for pages)
        float fy = ((float)(py - ay) + 0.5f) * (float)img->h / (float)h - 0.5f;
        int y0 = (int)floorf(fy);
        float ty = fy - (float)y0;
        int y1 = MINI(y0 + 1, img->h - 1);
        y0 = MAXI(0, MINI(y0, img->h - 1));
        uint32_t *row = &g->px[(long)py * g->stride];
        for (int px = r.x; px < r.x + r.w; px++) {
            float fx = ((float)(px - ax) + 0.5f) * (float)img->w / (float)w - 0.5f;
            uint32_t c;
            if (w > img->w || h > img->h) {
                int x0 = (int)floorf(fx);
                float tx = fx - (float)x0;
                int x1 = MINI(x0 + 1, img->w - 1);
                x0 = MAXI(0, MINI(x0, img->w - 1));
                uint32_t a = img->px[y0 * img->w + x0], bb = img->px[y0 * img->w + x1];
                uint32_t cc = img->px[y1 * img->w + x0], d = img->px[y1 * img->w + x1];
                uint32_t out = 0;
                for (int sh = 0; sh < 32; sh += 8) {
                    float va = (float)((a >> sh) & 255), vb = (float)((bb >> sh) & 255);
                    float vc = (float)((cc >> sh) & 255), vd = (float)((d >> sh) & 255);
                    float v = (va * (1 - tx) + vb * tx) * (1 - ty) + (vc * (1 - tx) + vd * tx) * ty;
                    out |= (uint32_t)(v + 0.5f) << sh;
                }
                c = out;
            } else {
                int sx = MAXI(0, MINI((int)lroundf(fx), img->w - 1));
                int sy = MAXI(0, MINI((int)lroundf(fy), img->h - 1));
                c = img->px[sy * img->w + sx];
            }
            unsigned a = (c >> 24) * p->opacity / 255;
            if (a) row[px] = gfx_blend(row[px], c, a);
        }
    }
}

// --- form controls ------------------------------------------------------------------------------

static void draw_label(struct painter *p, const struct css_style *st, const char *text, int x, int y, int w, int h,
                       int center, uint32_t color) {
    if (!text || !*text) return;
    struct web_font f;
    web_font(st, &f);
    int len = (int)strlen(text);
    const char *nl = strchr(text, '\n');
    if (nl) len = (int)(nl - text);
    float tw = web_text_width(&f, text, len);
    float tx = center ? (float)x + ((float)w - tw) / 2 : (float)x + 4;
    int base = y + (h + (int)lroundf(f.ascent - f.descent)) / 2;
    struct gfx_rect old = gfx_push_clip(p->g, x, y, w, h);
    web_draw_text(p->g, &f, tx, base, text, len, fade(p, color));
    gfx_set_clip(p->g, old);
}

static void paint_control(struct painter *p, struct box *b, int x, int y, int w, int h) {
    html_node *n = b->node;
    const struct css_style *st = b->st;
    const char *tag = n ? n->tag : "";
    uint32_t text = st->color | 0xFF000000u;
    uint32_t line = fade(p, 0xFF8F8F9Du), face = fade(p, 0xFFFFFFFFu);
    int custom_border = b->border[0] || b->border[1] || b->border[2] || b->border[3];
    int custom_bg = (st->background_color >> 24) != 0;
    if (!strcmp(tag, "input")) {
        const char *type = html_attr_get(n, "type");
        if (type && (!strcmp(type, "checkbox") || !strcmp(type, "radio"))) {
            int round = !strcmp(type, "radio");
            int checked = html_attr_get(n, "checked") != 0;
            if (round) {
                gfx_circle_fill(p->g, x + w / 2, y + h / 2, w / 2, line);
                gfx_circle_fill(p->g, x + w / 2, y + h / 2, w / 2 - 1, checked ? fade(p, 0xFF3B82F6u) : face);
                if (checked) gfx_circle_fill(p->g, x + w / 2, y + h / 2, w / 5, face);
            } else {
                gfx_round_fill(p->g, x, y, w, h, 2, checked ? fade(p, 0xFF3B82F6u) : line);
                if (!checked) gfx_round_fill(p->g, x + 1, y + 1, w - 2, h - 2, 2, face);
                else {
                    gfx_line(p->g, x + 3, y + h / 2, x + w / 2 - 1, y + h - 4, face);
                    gfx_line(p->g, x + w / 2 - 1, y + h - 4, x + w - 3, y + 3, face);
                    gfx_line(p->g, x + 3, y + h / 2 + 1, x + w / 2 - 1, y + h - 3, face);
                    gfx_line(p->g, x + w / 2 - 1, y + h - 3, x + w - 3, y + 4, face);
                }
            }
            return;
        }
        int button = type && (!strcmp(type, "submit") || !strcmp(type, "button") || !strcmp(type, "reset"));
        if (button) {
            if (!custom_bg) gfx_round_gradient(p->g, x, y, w, h, 4, fade(p, 0xFFF7F7F9u), fade(p, 0xFFE3E4E8u));
            if (!custom_border) gfx_round_outline(p->g, x, y, w, h, 4, line);
            draw_label(p, st, b->label, x, y, w, h, 1, text);
            return;
        }
        if (!custom_bg) gfx_fill(p->g, x, y, w, h, face);
        if (!custom_border) gfx_outline(p->g, x, y, w, h, line);
        const char *ph = html_attr_get(n, "placeholder");
        if (b->label) draw_label(p, st, b->label, x, y, w, h, 0, text);
        else if (ph) draw_label(p, st, ph, x, y, w, h, 0, 0xFF8A8F98u);
        return;
    }
    if (!strcmp(tag, "select")) {
        if (!custom_bg) gfx_round_gradient(p->g, x, y, w, h, 3, fade(p, 0xFFFFFFFFu), fade(p, 0xFFF0F1F4u));
        if (!custom_border) gfx_round_outline(p->g, x, y, w, h, 3, line);
        draw_label(p, st, b->label, x, y, w - 20, h, 0, text);
        int ax = x + w - 14, ay = y + h / 2 - 2;
        for (int i = 0; i < 4; i++) gfx_hline(p->g, ax + i, ay + i, 8 - 2 * i, fade(p, text));
        return;
    }
    if (!strcmp(tag, "textarea")) {
        if (!custom_bg) gfx_fill(p->g, x, y, w, h, face);
        if (!custom_border) gfx_outline(p->g, x, y, w, h, line);
        if (b->label) {
            struct web_font f;
            web_font(st, &f);
            struct gfx_rect old = gfx_push_clip(p->g, x + 1, y + 1, w - 2, h - 2);
            int lh = (int)lroundf(f.ascent + f.descent);
            int base = y + 4 + (int)lroundf(f.ascent);
            for (const char *s = b->label; *s && base - lh < y + h;) {
                const char *e = strchr(s, '\n');
                int len = e ? (int)(e - s) : (int)strlen(s);
                web_draw_text(p->g, &f, (float)x + 4, base, s, len, fade(p, text));
                base += lh;
                s += len + (e ? 1 : 0);
            }
            gfx_set_clip(p->g, old);
        }
        return;
    }
    if (!strcmp(tag, "progress") || !strcmp(tag, "meter")) {
        const char *v = html_attr_get(n, "value"), *m = html_attr_get(n, "max");
        double value = v ? atof(v) : 0, max = m ? atof(m) : 1;
        if (max <= 0) max = 1;
        double frac = value / max;
        if (frac < 0) frac = 0;
        if (frac > 1) frac = 1;
        gfx_round_fill(p->g, x, y + 3, w, h - 6, (h - 6) / 2, fade(p, 0xFFE2E4E9u));
        if (frac > 0) gfx_round_fill(p->g, x, y + 3, (int)(w * frac), h - 6, (h - 6) / 2, fade(p, 0xFF3B82F6u));
        return;
    }
    // iframe, video, canvas, svg...: a placeholder frame
    if (!b->image) {
        if (!custom_border) gfx_outline(p->g, x, y, w, h, fade(p, 0xFFC8CBD2u));
    }
}

// --- list markers ------------------------------------------------------------------------------

static void roman(int n, char *out, int upper) {
    static const int v[] = {1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1};
    static const char *const s[] = {"m", "cm", "d", "cd", "c", "xc", "l", "xl", "x", "ix", "v", "iv", "i"};
    out[0] = 0;
    if (n <= 0 || n >= 4000) {
        snprintf(out, 16, "%d", n);
        return;
    }
    for (int i = 0; i < 13; i++)
        while (n >= v[i]) {
            strcat(out, s[i]);
            n -= v[i];
        }
    if (upper)
        for (char *c = out; *c; c++) *c = (char)(*c - 32);
}

static void paint_marker(struct painter *p, struct box *b) {
    const struct css_style *st = b->st;
    if (st->list_style == CSS_LIST_NONE || !b->has_baseline) return;
    struct web_font f;
    web_font(st, &f);
    uint32_t color = fade(p, st->color | 0xFF000000u);
    int cx = b->x + b->border[CSS_LEFT] + b->padding[CSS_LEFT];
    int base = b->baseline;
    if (st->list_style == CSS_LIST_DISC || st->list_style == CSS_LIST_CIRCLE || st->list_style == CSS_LIST_SQUARE) {
        int r = MAXI(2, (int)lroundf(f.size * 0.17f));
        int mx = cx - (int)lroundf(f.size * 0.75f), my = base - (int)lroundf(f.ascent * 0.38f);
        if (st->list_style == CSS_LIST_SQUARE) gfx_fill(p->g, mx - r, my - r, 2 * r, 2 * r, color);
        else {
            gfx_circle_fill(p->g, mx, my, r, color);
            if (st->list_style == CSS_LIST_CIRCLE && r > 1) gfx_circle_fill(p->g, mx, my, r - 1, fade(p, 0xFFFFFFFFu));
        }
        return;
    }
    char text[32];
    int n = b->list_index;
    switch (st->list_style) {
    case CSS_LIST_DECIMAL_ZERO: snprintf(text, sizeof(text), "%02d.", n); break;
    case CSS_LIST_LOWER_ALPHA:
    case CSS_LIST_UPPER_ALPHA:
        if (n >= 1 && n <= 26) snprintf(text, sizeof(text), "%c.", (st->list_style == CSS_LIST_LOWER_ALPHA ? 'a' : 'A') + n - 1);
        else snprintf(text, sizeof(text), "%d.", n);
        break;
    case CSS_LIST_LOWER_ROMAN:
    case CSS_LIST_UPPER_ROMAN: {
        char r[20];
        roman(n, r, st->list_style == CSS_LIST_UPPER_ROMAN);
        snprintf(text, sizeof(text), "%s.", r);
        break;
    }
    default: snprintf(text, sizeof(text), "%d.", n);
    }
    float tw = web_text_width(&f, text, (int)strlen(text));
    web_draw_text(p->g, &f, (float)cx - tw - f.size * 0.4f, base, text, (int)strlen(text), color);
}

// --- text ---------------------------------------------------------------------------------------

static void paint_text(struct painter *p, struct frag *fr, const html_node *node) {
    const struct css_style *st = fr->st;
    if (st->visibility != CSS_VISIBLE) return;
    int top = fr->y, bottom = fr->y + fr->h;
    if (bottom < p->sy - 8 || top > p->sy + p->vh + 8) return;
    struct web_font f;
    web_font(st, &f);
    uint32_t color = fade(p, st->color);
    float x = fr->x;
    web_draw_text(p->g, &f, x, fr->baseline, fr->text, fr->len, color);
    unsigned deco = st->decorations | st->decoration;
    // text in an element with a decoration: also take its parent's (the engine propagates them to elements)
    if (node && node->type == HTML_TEXT && node->parent && node->parent->style)
        deco |= node->parent->style->decorations | node->parent->style->decoration;
    if (deco) {
        int thick = MAXI(1, (int)lroundf(f.size / 15.0f));
        int w = (int)lroundf(web_text_width(&f, fr->text, fr->len));
        int ix = (int)lroundf(x);
        if (deco & CSS_UNDERLINE) gfx_fill(p->g, ix, fr->baseline + MAXI(1, (int)lroundf(f.descent * 0.35f)), w, thick, color);
        if (deco & CSS_LINE_THROUGH) gfx_fill(p->g, ix, fr->baseline - (int)lroundf(f.ascent * 0.32f), w, thick, color);
        if (deco & CSS_OVERLINE) gfx_fill(p->g, ix, fr->y, w, thick, color);
    }
}

static void paint_inline_content(struct painter *p, struct box *b) {
    // inline element backgrounds and borders first, outermost first
    for (int i = 0; i < b->nfrags; i++) {
        struct frag *fr = &b->frags[i];
        if (fr->kind != FRAG_INLINE_BOX || fr->st->visibility != CSS_VISIBLE) continue;
        int bw[4];
        for (int s = 0; s < 4; s++) {
            int st = fr->st->border[s].style;
            bw[s] = st == CSS_BORDER_NONE || st == CSS_BORDER_HIDDEN ? 0 : (int)lroundf(fr->st->border[s].width);
        }
        if (!(fr->st->background_color >> 24) && !bw[0] && !bw[1] && !bw[2] && !bw[3]) continue;
        paint_background_and_borders(p, fr->st, (int)lroundf(fr->x), fr->y, fr->w, fr->h, bw, fr->open_left,
                                     fr->open_right);
    }
    for (int i = 0; i < b->nfrags; i++) {
        struct frag *fr = &b->frags[i];
        if (fr->kind == FRAG_TEXT) paint_text(p, fr, fr->node);
        else if (fr->kind == FRAG_ATOMIC && fr->box->st->position == CSS_POS_STATIC) paint_box(p, fr->box);
        else if (fr->kind == FRAG_ATOMIC && fr->box->st->position == CSS_POS_RELATIVE) paint_box(p, fr->box);
    }
}

static void paint_box(struct painter *p, struct box *b) {
    const struct css_style *st = b->st;
    unsigned saved_opacity = p->opacity;
    if (st->opacity < 1.0f) p->opacity = (unsigned)(p->opacity * (st->opacity < 0 ? 0 : st->opacity));
    if (p->opacity == 0) {
        p->opacity = saved_opacity;
        return;
    }
    int visible = st->visibility == CSS_VISIBLE;
    if (visible && b->kind != BOX_ROW) {
        int is_root = b->node && b->node->parent && b->node->parent->type == HTML_DOCUMENT;
        if (!is_root) paint_background_and_borders(p, st, b->x, b->y, b->w, b->h, b->border, 1, 1);
    } else if (visible && b->kind == BOX_ROW && (st->background_color >> 24)) {
        gfx_fill(p->g, b->x, b->y, b->w, b->h, fade(p, st->background_color));
    }
    if (b->kind == BOX_REPLACED) {
        if (visible) {
            int x = b->x + b->border[CSS_LEFT] + b->padding[CSS_LEFT];
            int y = b->y + b->border[CSS_TOP] + b->padding[CSS_TOP];
            int w = b->w - b->border[CSS_LEFT] - b->border[CSS_RIGHT] - b->padding[CSS_LEFT] - b->padding[CSS_RIGHT];
            int h = b->h - b->border[CSS_TOP] - b->border[CSS_BOTTOM] - b->padding[CSS_TOP] - b->padding[CSS_BOTTOM];
            if (b->image) draw_image(p, b->image, x, y, w, h);
            else paint_control(p, b, x, y, w, h);
        }
        p->opacity = saved_opacity;
        return;
    }
    if (visible && st->display == CSS_DISPLAY_LIST_ITEM) paint_marker(p, b);
    struct gfx_rect old = p->g->clip;
    if (st->overflow != CSS_OVERFLOW_VISIBLE)
        gfx_push_clip(p->g, b->x + b->border[CSS_LEFT], b->y + b->border[CSS_TOP],
                      b->w - b->border[CSS_LEFT] - b->border[CSS_RIGHT], b->h - b->border[CSS_TOP] - b->border[CSS_BOTTOM]);
    for (struct box *c = b->first; c; c = c->next) paint_box(p, c);
    for (int i = 0; i < b->nitems; i++)
        if (b->items[i].kind == IT_FLOAT) paint_box(p, b->items[i].box);
    paint_inline_content(p, b);
    gfx_set_clip(p->g, old);
    p->opacity = saved_opacity;
}

static int cmp_z(const void *a, const void *b) {
    const struct box *x = *(struct box *const *)a, *y = *(struct box *const *)b;
    return x->st->z_index - y->st->z_index;
}

void web_paint(struct web_page *page, struct gfx *g, int sx, int sy) {
    struct painter p = {g, sx, sy, 255, page->height};
    int ox = g->ox, oy = g->oy;
    gfx_fill(g, 0, 0, page->width, page->height, page->canvas_bg | 0xFF000000u);
    if (!page->root) return;
    g->ox = ox - sx;
    g->oy = oy - sy;
    // negative z-index positioned boxes, the flow, then the rest by z-index
    struct box **pos = malloc(sizeof(struct box *) * (size_t)(page->npositioned + 1));
    if (page->npositioned) memcpy(pos, page->positioned, sizeof(struct box *) * (size_t)page->npositioned);
    // a stable sort: insertion
    for (int i = 1; i < page->npositioned; i++)
        for (int j = i; j > 0 && cmp_z(&pos[j - 1], &pos[j]) > 0; j--) {
            struct box *t = pos[j];
            pos[j] = pos[j - 1];
            pos[j - 1] = t;
        }
    int i = 0;
    for (; i < page->npositioned && pos[i]->st->z_index < 0; i++) {
        int fixed = pos[i]->st->position == CSS_POS_FIXED;
        g->ox = ox - (fixed ? 0 : sx);
        g->oy = oy - (fixed ? 0 : sy);
        paint_box(&p, pos[i]);
    }
    g->ox = ox - sx;
    g->oy = oy - sy;
    paint_box(&p, page->root);
    for (; i < page->npositioned; i++) {
        int fixed = pos[i]->st->position == CSS_POS_FIXED;
        g->ox = ox - (fixed ? 0 : sx);
        g->oy = oy - (fixed ? 0 : sy);
        paint_box(&p, pos[i]);
    }
    free(pos);
    g->ox = ox;
    g->oy = oy;
}

// --- hit testing ----------------------------------------------------------------------------------

static int inside(int x, int y, int bx, int by, int bw, int bh) { return x >= bx && y >= by && x < bx + bw && y < by + bh; }

static html_node *hit_box(struct box *b, int x, int y) {
    if (b->st->visibility != CSS_VISIBLE && 0) return 0;
    for (int i = 0; i < b->nfrags; i++) {
        struct frag *f = &b->frags[i];
        if (f->kind == FRAG_ATOMIC) {
            html_node *n = hit_box(f->box, x, y);
            if (n) return n;
        } else if (f->kind == FRAG_TEXT && inside(x, y, (int)f->x, f->y, f->w, f->h)) {
            return f->node;
        }
    }
    for (int i = b->nfrags - 1; i >= 0; i--) {
        struct frag *f = &b->frags[i];
        if (f->kind == FRAG_INLINE_BOX && inside(x, y, (int)f->x, f->y, f->w, f->h)) return f->node;
    }
    for (int i = 0; i < b->nitems; i++)
        if (b->items[i].kind == IT_FLOAT) {
            html_node *n = hit_box(b->items[i].box, x, y);
            if (n) return n;
        }
    for (struct box *c = b->first; c; c = c->next) {
        html_node *n = hit_box(c, x, y);
        if (n) return n;
    }
    if (inside(x, y, b->x, b->y, b->w, b->h)) {
        for (struct box *a = b; a; a = a->parent)
            if (a->node) return a->node;
    }
    return 0;
}

html_node *web_hit(struct web_page *page, int x, int y) {
    for (int i = page->npositioned - 1; i >= 0; i--) {
        html_node *n = hit_box(page->positioned[i], x, y);
        if (n) return n;
    }
    return page->root ? hit_box(page->root, x, y) : 0;
}

html_node *web_link_at(html_node *n) {
    for (; n; n = n->parent)
        if (n->type == HTML_ELEMENT && !strcmp(n->tag, "a") && html_attr_get(n, "href")) return n;
    return 0;
}

static int is_inside(const html_node *n, const html_node *ancestor) {
    for (; n; n = n->parent)
        if (n == ancestor) return 1;
    return 0;
}

static int find_y(struct box *b, const html_node *el) {
    if (b->node == el) return b->y;
    for (int i = 0; i < b->nfrags; i++) {
        struct frag *f = &b->frags[i];
        if (f->kind == FRAG_ATOMIC) {
            int y = find_y(f->box, el);
            if (y >= 0) return y;
        } else if (is_inside(f->node, el)) {
            return f->y;
        }
    }
    for (struct box *c = b->first; c; c = c->next) {
        int y = find_y(c, el);
        if (y >= 0) return y;
    }
    for (int i = 0; i < b->nitems; i++)
        if (b->items[i].kind == IT_FLOAT) {
            int y = find_y(b->items[i].box, el);
            if (y >= 0) return y;
        }
    return -1;
}

int web_anchor_y(struct web_page *page, const char *id) {
    html_node *root = page->doc->root, *el = 0;
    for (html_node *n = root; n && !el; n = html_next(n, root)) {
        if (n->type != HTML_ELEMENT) continue;
        const char *v = html_attr_get(n, "id");
        if (v && !strcmp(v, id)) el = n;
        v = html_attr_get(n, "name");
        if (!el && v && !strcmp(n->tag, "a") && !strcmp(v, id)) el = n;
    }
    if (!el || !page->root) return -1;
    int y = find_y(page->root, el);
    // an empty <a name> has no box: take what follows it
    for (html_node *n = el; y < 0 && n; n = html_next(n, root)) {
        if (n == el) continue;
        y = find_y(page->root, n);
    }
    return y;
}
