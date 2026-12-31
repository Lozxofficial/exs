// CSS for exs: a style sheet parser, selector matching and the cascade.
//
// The engine knows nothing about how a document is stored. The program that
// owns the document (the HTML viewer) hands it a struct css_dom: callbacks
// over its own element pointers. The engine then computes one struct
// css_style per element, with every length the layout needs already in
// pixels (em, rem, vw, pt, calc() ...) except percentages, which stay
// percentages because only layout knows the containing block.
//
//   struct css_engine *css = css_new(&my_dom, 800, 600);
//   css_add_sheet_text(css, text_of_style_element, len);   // in document order
//   css_compute(css, html_el, NULL, &root_style);           // root: no parent
//   css_compute(css, body_el, &root_style, &body_style);    // then down the tree
//
// A built-in user-agent sheet (the usual HTML defaults: h1 sizes, margins of
// p and lists, b, i, a, pre, tables, hidden head/script/style ...) is always
// in force, as are presentational attributes such as bgcolor, align and
// width.
#pragma once
#include <stddef.h>
#include <stdint.h>

// Element state for :hover, :active, :focus, :visited and :checked
#define CSS_HOVER   0x01u
#define CSS_ACTIVE  0x02u
#define CSS_FOCUS   0x04u
#define CSS_VISITED 0x08u
#define CSS_CHECKED 0x10u

// The document, seen through the owner's callbacks. `el` is always an
// element (never a text node); every callback may return NULL.
struct css_dom {
    const char *(*tag)(const void *el);                     // lowercase tag name
    const char *(*attr)(const void *el, const char *name);  // value, or NULL when absent
    const void *(*parent)(const void *el);                  // parent element, NULL at the root
    const void *(*prev)(const void *el);                    // previous element sibling
    const void *(*next)(const void *el);                    // next element sibling
    int (*has_children)(const void *el);                    // elements or non-blank text (for :empty); may be NULL
    unsigned (*state)(const void *el);                      // CSS_HOVER | ...; may be NULL
};

enum css_display {
    CSS_DISPLAY_INLINE, CSS_DISPLAY_BLOCK, CSS_DISPLAY_INLINE_BLOCK, CSS_DISPLAY_LIST_ITEM,
    CSS_DISPLAY_NONE, CSS_DISPLAY_TABLE, CSS_DISPLAY_INLINE_TABLE, CSS_DISPLAY_TABLE_ROW,
    CSS_DISPLAY_TABLE_CELL, CSS_DISPLAY_TABLE_ROW_GROUP, CSS_DISPLAY_TABLE_HEADER_GROUP,
    CSS_DISPLAY_TABLE_FOOTER_GROUP, CSS_DISPLAY_TABLE_COLUMN, CSS_DISPLAY_TABLE_COLUMN_GROUP,
    CSS_DISPLAY_TABLE_CAPTION, CSS_DISPLAY_FLEX, CSS_DISPLAY_INLINE_FLEX, CSS_DISPLAY_GRID,
    CSS_DISPLAY_INLINE_GRID, CSS_DISPLAY_CONTENTS,
};
enum css_position { CSS_POS_STATIC, CSS_POS_RELATIVE, CSS_POS_ABSOLUTE, CSS_POS_FIXED, CSS_POS_STICKY };
enum css_float { CSS_FLOAT_NONE, CSS_FLOAT_LEFT, CSS_FLOAT_RIGHT };
enum css_clear { CSS_CLEAR_NONE, CSS_CLEAR_LEFT, CSS_CLEAR_RIGHT, CSS_CLEAR_BOTH };
enum css_visibility { CSS_VISIBLE, CSS_HIDDEN, CSS_COLLAPSE };
enum css_overflow { CSS_OVERFLOW_VISIBLE, CSS_OVERFLOW_HIDDEN, CSS_OVERFLOW_SCROLL, CSS_OVERFLOW_AUTO };
enum css_box_sizing { CSS_CONTENT_BOX, CSS_BORDER_BOX };
enum css_white_space { CSS_WS_NORMAL, CSS_WS_PRE, CSS_WS_NOWRAP, CSS_WS_PRE_WRAP, CSS_WS_PRE_LINE };
enum css_text_align { CSS_ALIGN_LEFT, CSS_ALIGN_RIGHT, CSS_ALIGN_CENTER, CSS_ALIGN_JUSTIFY };
enum css_text_transform { CSS_TT_NONE, CSS_TT_UPPERCASE, CSS_TT_LOWERCASE, CSS_TT_CAPITALIZE };
enum css_family { CSS_FAMILY_SANS, CSS_FAMILY_SERIF, CSS_FAMILY_MONO };
enum css_vertical_align {
    CSS_VA_BASELINE, CSS_VA_TOP, CSS_VA_MIDDLE, CSS_VA_BOTTOM, CSS_VA_SUB, CSS_VA_SUPER,
    CSS_VA_TEXT_TOP, CSS_VA_TEXT_BOTTOM,
};
enum css_list_style {
    CSS_LIST_DISC, CSS_LIST_CIRCLE, CSS_LIST_SQUARE, CSS_LIST_DECIMAL, CSS_LIST_DECIMAL_ZERO,
    CSS_LIST_LOWER_ALPHA, CSS_LIST_UPPER_ALPHA, CSS_LIST_LOWER_ROMAN, CSS_LIST_UPPER_ROMAN,
    CSS_LIST_NONE,
};
enum css_list_position { CSS_LIST_OUTSIDE, CSS_LIST_INSIDE };
enum css_border_style {
    CSS_BORDER_NONE, CSS_BORDER_HIDDEN, CSS_BORDER_SOLID, CSS_BORDER_DASHED, CSS_BORDER_DOTTED,
    CSS_BORDER_DOUBLE, CSS_BORDER_GROOVE, CSS_BORDER_RIDGE, CSS_BORDER_INSET, CSS_BORDER_OUTSET,
};
enum css_flex_direction { CSS_FLEX_ROW, CSS_FLEX_ROW_REVERSE, CSS_FLEX_COLUMN, CSS_FLEX_COLUMN_REVERSE };
enum css_flex_wrap { CSS_NOWRAP, CSS_WRAP, CSS_WRAP_REVERSE };
// justify-content and align-items share one set of values
enum css_flex_align {
    CSS_FA_NORMAL, CSS_FA_START, CSS_FA_END, CSS_FA_CENTER, CSS_FA_STRETCH, CSS_FA_BASELINE,
    CSS_FA_SPACE_BETWEEN, CSS_FA_SPACE_AROUND, CSS_FA_SPACE_EVENLY,
};
enum css_bg_repeat { CSS_REPEAT, CSS_REPEAT_X, CSS_REPEAT_Y, CSS_NO_REPEAT };
enum css_cursor { CSS_CURSOR_AUTO, CSS_CURSOR_DEFAULT, CSS_CURSOR_POINTER, CSS_CURSOR_TEXT };

// text-decoration lines (flags)
#define CSS_UNDERLINE    0x1
#define CSS_OVERLINE     0x2
#define CSS_LINE_THROUGH 0x4

// A length: `px` pixels plus `pct` percent of the reference (the containing
// block for widths, margins and padding). calc(100% - 2em) gives pct 100,
// px -32. AUTO and NONE (max-width: none) carry no value.
enum css_len_kind { CSS_LEN, CSS_LEN_AUTO, CSS_LEN_NONE };
struct css_len {
    float px, pct;
    uint8_t kind;
};

struct css_border {
    float width; // 0 when the style is none or hidden
    uint8_t style;
    uint32_t color;
};

// Custom properties (--name: value), inherited, newest first
struct css_var {
    const char *name, *value;
    const struct css_var *next;
};

// Index of the four sides in margin, padding, inset and border
enum { CSS_TOP, CSS_RIGHT, CSS_BOTTOM, CSS_LEFT };

// A computed style. Colours are 0xAARRGGBB, as in exs_gfx.h.
struct css_style {
    uint8_t display, position, float_, clear, visibility, overflow, box_sizing;
    uint8_t white_space, text_align, text_transform, family, italic, vertical_align;
    uint8_t list_style, list_position, decoration, decorations, cursor;
    uint8_t flex_direction, flex_wrap, justify_content, align_items, align_self;
    uint8_t bg_repeat, border_collapse, z_auto, small_caps;
    uint16_t font_weight;           // 100..900; 400 normal, 700 bold
    float font_size;                // px
    float line_height;              // px
    float line_height_mul;          // the number in line-height: 1.5 (0 when a length was given)
    float letter_spacing, word_spacing, opacity;
    struct css_len text_indent;
    uint32_t color, background_color;
    struct css_len width, height, min_width, min_height, max_width, max_height;
    struct css_len margin[4], padding[4], inset[4]; // inset: top right bottom left
    struct css_border border[4];
    float border_radius;
    int z_index;
    float flex_grow, flex_shrink, row_gap, column_gap;
    struct css_len flex_basis;
    int order;
    float border_spacing;
    const char *background_image;   // the url() text, or NULL
    const char *content;            // ::before / ::after text, or NULL
    const char *font_name;          // first family name as written ("Helvetica"), or NULL
    const struct css_var *vars;
};
// `decoration` is the element's own text-decoration-line; `decorations` adds
// the ones inherited from block ancestors, which is what text should show.

enum css_pseudo { CSS_BEFORE = 1, CSS_AFTER = 2 };

struct css_engine;

struct css_engine *css_new(const struct css_dom *dom, int viewport_w, int viewport_h);
void css_free(struct css_engine *css);
// Viewport size for vw/vh and @media; call again when the window is resized.
void css_set_viewport(struct css_engine *css, int w, int h);
// Adds a style sheet after the ones added before (later wins at equal
// specificity). Bad rules are skipped as browsers do. Returns the number of
// rules read.
int css_add_sheet_text(struct css_engine *css, const char *text, size_t len);

// The style of `el`. `parent` is its parent's computed style, NULL for the
// root element. Strings in the result live until css_clear_computed() or
// css_free().
void css_compute(struct css_engine *css, const void *el, const struct css_style *parent, struct css_style *out);
// The ::before / ::after box of `el` (whose own style is `el_style`).
// Returns 1 and fills `out` (with out->content set) when there is one, else 0.
int css_compute_pseudo(struct css_engine *css, const void *el, const struct css_style *el_style, int which,
                       struct css_style *out);
// The style of an anonymous box (text runs, anonymous blocks) inside an
// element styled `parent`: inherited properties copied, the rest initial.
void css_inherit(const struct css_style *parent, struct css_style *out);
// Frees the memory used by computed styles (custom property values and
// strings made by var()). Call before computing the whole tree again.
void css_clear_computed(struct css_engine *css);

// Helpers
// A length in pixels against a reference size (auto and none give `fallback`).
float css_resolve(struct css_len l, float ref, float fallback);
// Parses a CSS colour ("#abc", "red", "rgb(1 2 3 / 50%)", "hsl(...)").
// Returns 0 on success.
int css_parse_color(const char *text, uint32_t *out);
