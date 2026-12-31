// Layout and painting of a styled HTML document (html.h + exs_css.h): the
// box tree, block and inline formatting (line breaking, floats, lists),
// tables, flex boxes, positioned boxes, replaced elements (images, form
// controls), and drawing it all onto an exsui canvas.
#pragma once
#include <stdint.h>
#include "exs_gfx.h"
#include "html.h"

struct css_style;

// rounding and max without libm's lroundf/fmaxf, which exs's libc lacks
static inline long wround(float v) { return (long)(v < 0 ? v - 0.5f : v + 0.5f); }
static inline float wmaxf(float a, float b) { return a > b ? a : b; }

// --- fonts (font.c) -------------------------------------------------------------------

struct web_font {
    const struct ui_font *f;
    float size, scale, ascent, descent;
    float letter_spacing, word_spacing;
    int italic, small_caps;
};
void web_font(const struct css_style *st, struct web_font *out);
float web_char_width(const struct web_font *f, uint32_t c);
float web_text_width(const struct web_font *f, const char *s, int len);
// Draws len bytes of UTF-8 with the baseline at y; returns the advance.
float web_draw_text(struct gfx *g, const struct web_font *f, float x, int y, const char *s, int len, uint32_t color);
// How many bytes of s fit in max_w pixels.
int web_text_fit(const struct web_font *f, const char *s, int len, float max_w);

// --- images -------------------------------------------------------------------------------

struct web_image {
    int w, h;
    uint32_t *px; // 0xAARRGGBB, w * h
};

// --- the box tree (layout.c) ----------------------------------------------------------------

enum box_kind {
    BOX_BLOCK,    // block container: block children, or inline content (items)
    BOX_TABLE,
    BOX_ROW,
    BOX_CELL,
    BOX_FLEX,
    BOX_REPLACED, // img, input, select, textarea, ...
};

enum item_kind { IT_TEXT, IT_START, IT_END, IT_BREAK, IT_ATOMIC, IT_FLOAT };

struct box;

// a piece of inline content, before line breaking
struct item {
    enum item_kind kind;
    const struct css_style *st;
    html_node *node;   // the text node, or the inline element
    char *text;        // IT_TEXT: white space already collapsed (owned)
    int len;
    struct css_style *own_st; // a ::before/::after style this item owns
    struct box *box;   // IT_ATOMIC, IT_FLOAT
};

// a positioned piece of a line (page coordinates)
enum frag_kind { FRAG_TEXT, FRAG_INLINE_BOX, FRAG_ATOMIC };
struct frag {
    enum frag_kind kind;
    float x;
    int y, w, h;       // text: y is the top of the glyph box (baseline - ascent)
    int baseline;
    const struct css_style *st;
    html_node *node;
    const char *text;  // FRAG_TEXT
    int len;
    int open_left, open_right; // FRAG_INLINE_BOX: draws its left/right edge
    struct box *box;           // FRAG_ATOMIC
};

struct box {
    enum box_kind kind;
    html_node *node;               // 0 for an anonymous box
    const struct css_style *st;    // the node's style, or anon_st
    struct css_style *anon_st;
    struct box *parent, *first, *last, *next;
    // geometry, page coordinates: the border box
    int x, y, w, h;
    int margin[4], border[4], padding[4];
    int collapsed_mt, collapsed_mb; // margins after collapsing through children
    int mt_absorbed;                // the parent took this box's top margin
    int baseline;                   // first line's baseline (lists, inline-block, tables)
    int has_baseline;
    // inline content
    struct item *items;
    int nitems, cap_items;
    struct frag *frags;
    int nfrags, cap_frags;
    // replaced content
    struct web_image *image;
    char *label;                   // text drawn in a form control, list marker text
    // tables
    int colspan, rowspan, col;
    // intrinsic widths (cached)
    int min_w, max_w, have_intrinsic;
    // list items
    int list_index;
    // positioning
    struct box *static_after;      // absolute boxes: the in-flow box before them
    int is_bfc;
    int last_space, column;        // white space state while building inline content
    int pseudo;                    // 1 ::before, 2 ::after: anon_st is a pseudo style
};

struct web_page;
// Loads a picture for <img src>; returns 0 if it can't (the page shows alt text).
// The picture stays the loader's: the page doesn't free it.
typedef struct web_image *(*web_image_fn)(const char *src, void *data);

struct web_page {
    html_document *doc;
    struct box *root;
    int width, height;         // the viewport
    int doc_width, doc_height; // the whole page
    uint32_t canvas_bg;        // the colour behind everything (html/body background)
    web_image_fn load_image;
    void *load_data;
    struct box **positioned;   // positioned boxes in tree order (painted last)
    int npositioned, cap_positioned;
};

// Builds the boxes and lays out doc (already styled) for a viewport
// width x height. load_image may be 0.
struct web_page *web_layout(html_document *doc, int width, int height, web_image_fn load_image, void *data);
void web_page_free(struct web_page *page);

// Draws the part of the page at scroll offset (sx, sy) into g (whose origin
// is the top left of the viewport).
void web_paint(struct web_page *page, struct gfx *g, int sx, int sy);

// The innermost node at page position (x, y): a text node or element, or 0.
html_node *web_hit(struct web_page *page, int x, int y);
// The nearest <a href> at or above n, or 0.
html_node *web_link_at(html_node *n);
// Where the element with this id (or <a name>) starts on the page, or -1.
int web_anchor_y(struct web_page *page, const char *id);
