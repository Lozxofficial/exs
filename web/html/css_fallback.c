// A stand-in for the CSS engine (ui/include/exs_css.h) while the real one
// (ui/src/css.c) is not in the tree: the default look of HTML elements that
// a browser's user-agent style sheet gives, inheritance, and the common
// presentational attributes (bgcolor, align, color, border, cellpadding,
// cellspacing, width), and the simplest style="" declarations (px lengths,
// colours, display, float, position, flex). Style sheets are not applied.
//
// The Makefile builds this file only when ui/src/css.c does not exist.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "exs_css.h"

struct css_engine {
    const struct css_dom *dom;
    int vw, vh;
};

struct css_engine *css_new(const struct css_dom *dom, int viewport_w, int viewport_h) {
    struct css_engine *e = calloc(1, sizeof(*e));
    e->dom = dom;
    e->vw = viewport_w;
    e->vh = viewport_h;
    return e;
}

void css_free(struct css_engine *css) { free(css); }

void css_set_viewport(struct css_engine *css, int w, int h) {
    css->vw = w;
    css->vh = h;
}

int css_add_sheet_text(struct css_engine *css, const char *text, size_t len) {
    (void)css;
    (void)text;
    (void)len;
    return 0;
}

void css_clear_computed(struct css_engine *css) { (void)css; }

float css_resolve(struct css_len l, float ref, float fallback) {
    if (l.kind != CSS_LEN) return fallback;
    return l.px + l.pct * ref / 100.0f;
}

static struct css_len px(float v) { return (struct css_len){v, 0, CSS_LEN}; }
static struct css_len pct(float v) { return (struct css_len){0, v, CSS_LEN}; }
static struct css_len autolen(void) { return (struct css_len){0, 0, CSS_LEN_AUTO}; }
static struct css_len nonelen(void) { return (struct css_len){0, 0, CSS_LEN_NONE}; }

static const struct {
    const char *name;
    uint32_t rgb;
} colors[] = {
    {"black", 0x000000}, {"white", 0xFFFFFF}, {"red", 0xFF0000}, {"green", 0x008000}, {"blue", 0x0000FF},
    {"yellow", 0xFFFF00}, {"gray", 0x808080}, {"grey", 0x808080}, {"silver", 0xC0C0C0}, {"maroon", 0x800000},
    {"navy", 0x000080}, {"purple", 0x800080}, {"teal", 0x008080}, {"olive", 0x808000}, {"lime", 0x00FF00},
    {"aqua", 0x00FFFF}, {"cyan", 0x00FFFF}, {"fuchsia", 0xFF00FF}, {"magenta", 0xFF00FF}, {"orange", 0xFFA500},
    {"lightgray", 0xD3D3D3}, {"lightgrey", 0xD3D3D3}, {"darkgray", 0xA9A9A9}, {"pink", 0xFFC0CB},
    {"brown", 0xA52A2A}, {"gold", 0xFFD700}, {"beige", 0xF5F5DC}, {"lightblue", 0xADD8E6},
    {"lightyellow", 0xFFFFE0}, {"darkblue", 0x00008B}, {"darkgreen", 0x006400}, {"darkred", 0x8B0000},
    {"whitesmoke", 0xF5F5F5}, {"ivory", 0xFFFFF0}, {"lavender", 0xE6E6FA}, {"coral", 0xFF7F50},
    {"tomato", 0xFF6347}, {"salmon", 0xFA8072}, {"khaki", 0xF0E68C}, {"violet", 0xEE82EE},
    {"indigo", 0x4B0082}, {"crimson", 0xDC143C}, {"steelblue", 0x4682B4}, {"skyblue", 0x87CEEB},
};

int css_parse_color(const char *text, uint32_t *out) {
    while (*text == ' ') text++;
    if (*text == '#') text++;
    size_t n = strlen(text);
    while (n && text[n - 1] == ' ') n--;
    int hex = n == 3 || n == 6;
    for (size_t i = 0; i < n && hex; i++) hex = isxdigit((unsigned char)text[i]);
    if (hex) {
        unsigned v = (unsigned)strtoul(text, 0, 16);
        if (n == 3) v = ((v & 0xF00) * 0x1100) | ((v & 0x0F0) * 0x110) | ((v & 0x00F) * 0x11);
        *out = 0xFF000000u | v;
        return 0;
    }
    if (!strcasecmp(text, "transparent")) {
        *out = 0;
        return 0;
    }
    for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); i++)
        if (!strcasecmp(text, colors[i].name)) {
            *out = 0xFF000000u | colors[i].rgb;
            return 0;
        }
    return -1;
}

static void initial(struct css_style *s) {
    memset(s, 0, sizeof(*s));
    s->display = CSS_DISPLAY_INLINE;
    s->font_weight = 400;
    s->font_size = 16;
    s->line_height = 0;
    s->opacity = 1;
    s->color = 0xFF000000u;
    s->width = s->height = autolen();
    s->min_width = s->min_height = px(0);
    s->max_width = s->max_height = nonelen();
    for (int i = 0; i < 4; i++) {
        s->margin[i] = s->padding[i] = px(0);
        s->inset[i] = autolen();
        s->border[i].color = 0xFF000000u;
    }
    s->flex_shrink = 1;
    s->flex_basis = autolen();
    s->z_auto = 1;
}

void css_inherit(const struct css_style *parent, struct css_style *out) {
    initial(out);
    if (!parent) {
        out->line_height = 16 * 1.2f;
        return;
    }
    out->color = parent->color;
    out->font_size = parent->font_size;
    out->font_weight = parent->font_weight;
    out->italic = parent->italic;
    out->family = parent->family;
    out->line_height = parent->line_height;
    out->line_height_mul = parent->line_height_mul;
    out->text_align = parent->text_align;
    out->white_space = parent->white_space;
    out->list_style = parent->list_style;
    out->list_position = parent->list_position;
    out->text_transform = parent->text_transform;
    out->visibility = parent->visibility;
    out->letter_spacing = parent->letter_spacing;
    out->word_spacing = parent->word_spacing;
    out->text_indent = parent->text_indent;
    out->cursor = parent->cursor;
    out->border_collapse = parent->border_collapse;
    out->border_spacing = parent->border_spacing;
    out->decorations = parent->decorations;
    out->small_caps = parent->small_caps;
    out->vars = parent->vars;
}

static int is(const char *tag, const char *const *list) {
    for (int i = 0; list[i]; i++)
        if (!strcmp(tag, list[i])) return 1;
    return 0;
}

static void border(struct css_style *s, float w, uint8_t style, uint32_t color) {
    for (int i = 0; i < 4; i++) s->border[i] = (struct css_border){w, style, color};
}

static void vmargin(struct css_style *s, float em) {
    s->margin[CSS_TOP] = s->margin[CSS_BOTTOM] = px(em * s->font_size);
}

// the table element above a cell or row
static const void *table_of(const struct css_dom *dom, const void *el) {
    for (const void *p = dom->parent(el); p; p = dom->parent(p))
        if (!strcmp(dom->tag(p), "table")) return p;
    return 0;
}

// a length in px, %, em or a bare number; auto
static int parse_len(const char *v, float em, struct css_len *out) {
    while (*v == ' ') v++;
    if (!strncmp(v, "auto", 4)) {
        *out = autolen();
        return 0;
    }
    char *end;
    float n = strtof(v, &end);
    if (end == v) return -1;
    if (*end == '%') *out = pct(n);
    else if (!strncmp(end, "em", 2) || !strncmp(end, "rem", 3)) *out = px(n * em);
    else *out = px(n);
    return 0;
}

static void apply_decl(struct css_style *s, const char *prop, const char *v) {
    struct css_len l;
    uint32_t c;
    static const char *const sides[] = {"top", "right", "bottom", "left"};
    if (!strcmp(prop, "color") && !css_parse_color(v, &c)) s->color = c;
    else if ((!strcmp(prop, "background") || !strcmp(prop, "background-color")) && !css_parse_color(v, &c))
        s->background_color = c;
    else if (!strcmp(prop, "display")) {
        static const struct { const char *n; int d; } d[] = {
            {"none", CSS_DISPLAY_NONE}, {"block", CSS_DISPLAY_BLOCK}, {"inline-block", CSS_DISPLAY_INLINE_BLOCK},
            {"inline-flex", CSS_DISPLAY_INLINE_FLEX}, {"inline", CSS_DISPLAY_INLINE}, {"flex", CSS_DISPLAY_FLEX},
            {"table", CSS_DISPLAY_TABLE}, {"list-item", CSS_DISPLAY_LIST_ITEM}};
        for (size_t i = 0; i < sizeof(d) / sizeof(d[0]); i++)
            if (!strncmp(v, d[i].n, strlen(d[i].n))) {
                s->display = (uint8_t)d[i].d;
                break;
            }
    } else if (!strcmp(prop, "float")) s->float_ = !strcmp(v, "left") ? CSS_FLOAT_LEFT : !strcmp(v, "right") ? CSS_FLOAT_RIGHT : CSS_FLOAT_NONE;
    else if (!strcmp(prop, "clear")) s->clear = !strcmp(v, "left") ? CSS_CLEAR_LEFT : !strcmp(v, "right") ? CSS_CLEAR_RIGHT : !strcmp(v, "both") ? CSS_CLEAR_BOTH : CSS_CLEAR_NONE;
    else if (!strcmp(prop, "position"))
        s->position = !strcmp(v, "relative") ? CSS_POS_RELATIVE : !strcmp(v, "absolute") ? CSS_POS_ABSOLUTE : !strcmp(v, "fixed") ? CSS_POS_FIXED : CSS_POS_STATIC;
    else if (!strcmp(prop, "width") && !parse_len(v, s->font_size, &l)) s->width = l;
    else if (!strcmp(prop, "height") && !parse_len(v, s->font_size, &l)) s->height = l;
    else if (!strcmp(prop, "max-width") && !parse_len(v, s->font_size, &l)) s->max_width = l;
    else if (!strcmp(prop, "font-size") && !parse_len(v, s->font_size, &l)) s->font_size = l.px;
    else if (!strcmp(prop, "font-weight")) s->font_weight = !strcmp(v, "bold") ? 700 : !strcmp(v, "normal") ? 400 : (uint16_t)atoi(v);
    else if (!strcmp(prop, "font-style")) s->italic = !strcmp(v, "italic");
    else if (!strcmp(prop, "text-align")) s->text_align = !strcmp(v, "center") ? CSS_ALIGN_CENTER : !strcmp(v, "right") ? CSS_ALIGN_RIGHT : CSS_ALIGN_LEFT;
    else if (!strcmp(prop, "flex")) s->flex_grow = strtof(v, 0);
    else if (!strcmp(prop, "gap")) s->column_gap = s->row_gap = strtof(v, 0);
    else if (!strcmp(prop, "border-radius")) s->border_radius = strtof(v, 0);
    else if (!strcmp(prop, "justify-content")) s->justify_content = !strcmp(v, "center") ? CSS_FA_CENTER : !strcmp(v, "space-between") ? CSS_FA_SPACE_BETWEEN : CSS_FA_START;
    else if (!strcmp(prop, "align-items")) s->align_items = !strcmp(v, "center") ? CSS_FA_CENTER : CSS_FA_STRETCH;
    else if (!strcmp(prop, "border")) {
        float w = strtof(v, 0);
        const char *last = strrchr(v, ' ');
        c = 0xFF000000u;
        if (last) css_parse_color(last + 1, &c);
        border(s, w > 0 ? w : 1, strstr(v, "dashed") ? CSS_BORDER_DASHED : strstr(v, "dotted") ? CSS_BORDER_DOTTED : CSS_BORDER_SOLID, c);
    } else if (!strcmp(prop, "margin") || !strcmp(prop, "padding")) {
        struct css_len *box = !strcmp(prop, "margin") ? s->margin : s->padding;
        struct css_len vals[4];
        int n = 0;
        const char *p = v;
        while (n < 4 && *p) {
            if (parse_len(p, s->font_size, &vals[n])) break;
            n++;
            while (*p && *p != ' ') p++;
            while (*p == ' ') p++;
        }
        if (n == 1) vals[1] = vals[2] = vals[3] = vals[0];
        else if (n == 2) vals[2] = vals[0], vals[3] = vals[1];
        else if (n == 3) vals[3] = vals[1];
        if (n)
            for (int i = 0; i < 4; i++) box[i] = vals[i];
    } else {
        for (int i = 0; i < 4; i++)
            if (!strcmp(prop, sides[i]) && !parse_len(v, s->font_size, &l)) s->inset[i] = l;
    }
}

static void apply_style_attr(struct css_style *s, const char *text) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", text);
    for (char *decl = strtok(buf, ";"); decl; decl = strtok(0, ";")) {
        char *colon = strchr(decl, ':');
        if (!colon) continue;
        *colon = 0;
        char *prop = decl, *v = colon + 1;
        while (*prop == ' ' || *prop == '\n') prop++;
        for (char *e = prop + strlen(prop); e > prop && (e[-1] == ' ' || e[-1] == '\n');) *--e = 0;
        while (*v == ' ') v++;
        for (char *e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\n');) *--e = 0;
        for (char *c = prop; *c; c++) *c = (char)tolower((unsigned char)*c);
        apply_decl(s, prop, v);
    }
}

void css_compute(struct css_engine *css, const void *el, const struct css_style *parent, struct css_style *s) {
    const struct css_dom *dom = css->dom;
    const char *tag = dom->tag(el);
    css_inherit(parent, s);
    static const char *const blocks[] = {
        "html", "body", "div", "p", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "dl", "dt", "dd", "pre",
        "blockquote", "address", "article", "aside", "footer", "header", "main", "nav", "section", "figure",
        "figcaption", "form", "fieldset", "hr", "center", "details", "summary", "menu", "dir", "listing",
        "plaintext", "xmp", "legend", "hgroup", "optgroup", "search", 0};
    static const char *const hidden[] = {"head", "script", "style", "title", "meta", "link", "base",
                                         "template", "noscript", "datalist", "param", "area", "map", 0};
    if (is(tag, hidden)) s->display = CSS_DISPLAY_NONE;
    else if (is(tag, blocks)) s->display = CSS_DISPLAY_BLOCK;
    else if (!strcmp(tag, "li")) s->display = CSS_DISPLAY_LIST_ITEM;
    else if (!strcmp(tag, "table")) s->display = CSS_DISPLAY_TABLE;
    else if (!strcmp(tag, "tr")) s->display = CSS_DISPLAY_TABLE_ROW;
    else if (!strcmp(tag, "td") || !strcmp(tag, "th")) s->display = CSS_DISPLAY_TABLE_CELL;
    else if (!strcmp(tag, "tbody")) s->display = CSS_DISPLAY_TABLE_ROW_GROUP;
    else if (!strcmp(tag, "thead")) s->display = CSS_DISPLAY_TABLE_HEADER_GROUP;
    else if (!strcmp(tag, "tfoot")) s->display = CSS_DISPLAY_TABLE_FOOTER_GROUP;
    else if (!strcmp(tag, "caption")) s->display = CSS_DISPLAY_TABLE_CAPTION;
    else if (!strcmp(tag, "col")) s->display = CSS_DISPLAY_TABLE_COLUMN;
    else if (!strcmp(tag, "colgroup")) s->display = CSS_DISPLAY_TABLE_COLUMN_GROUP;
    else if (!strcmp(tag, "button") || !strcmp(tag, "img") || !strcmp(tag, "input") || !strcmp(tag, "select") ||
             !strcmp(tag, "textarea"))
        s->display = CSS_DISPLAY_INLINE_BLOCK;
    if (!strcmp(tag, "body")) {
        for (int i = 0; i < 4; i++) s->margin[i] = px(8);
    }
    if (tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6' && !tag[2]) {
        static const float size[] = {2, 1.5f, 1.17f, 1, 0.83f, 0.67f}, gap[] = {0.67f, 0.83f, 1, 1.33f, 1.67f, 2.33f};
        int k = tag[1] - '1';
        s->font_size *= size[k];
        s->font_weight = 700;
        vmargin(s, gap[k]);
    }
    if (!strcmp(tag, "p") || !strcmp(tag, "dl") || !strcmp(tag, "figure") || !strcmp(tag, "pre") ||
        !strcmp(tag, "blockquote") || !strcmp(tag, "form") || !strcmp(tag, "listing") || !strcmp(tag, "xmp"))
        vmargin(s, 1);
    if (!strcmp(tag, "form")) vmargin(s, 0);
    if (!strcmp(tag, "blockquote") || !strcmp(tag, "figure"))
        s->margin[CSS_LEFT] = s->margin[CSS_RIGHT] = px(40);
    if (!strcmp(tag, "dd")) s->margin[CSS_LEFT] = px(40);
    if (!strcmp(tag, "ul") || !strcmp(tag, "ol") || !strcmp(tag, "menu") || !strcmp(tag, "dir")) {
        int nested = 0;
        for (const void *p = dom->parent(el); p; p = dom->parent(p))
            if (!strcmp(dom->tag(p), "ul") || !strcmp(dom->tag(p), "ol")) nested++;
        if (!nested) vmargin(s, 1);
        s->padding[CSS_LEFT] = px(40);
        s->list_style = !strcmp(tag, "ol") ? CSS_LIST_DECIMAL : nested == 0 ? CSS_LIST_DISC : nested == 1 ? CSS_LIST_CIRCLE : CSS_LIST_SQUARE;
        const char *type = dom->attr(el, "type");
        if (type && !strcmp(tag, "ol")) {
            if (!strcmp(type, "a")) s->list_style = CSS_LIST_LOWER_ALPHA;
            else if (!strcmp(type, "A")) s->list_style = CSS_LIST_UPPER_ALPHA;
            else if (!strcmp(type, "i")) s->list_style = CSS_LIST_LOWER_ROMAN;
            else if (!strcmp(type, "I")) s->list_style = CSS_LIST_UPPER_ROMAN;
        }
    }
    static const char *const bold[] = {"b", "strong", "th", "dt", "legend", "summary", 0};
    static const char *const italic[] = {"i", "em", "cite", "var", "dfn", "address", 0};
    static const char *const mono[] = {"pre", "code", "tt", "kbd", "samp", "listing", "xmp", "plaintext", 0};
    if (is(tag, bold)) s->font_weight = 700;
    if (is(tag, italic)) s->italic = 1;
    if (is(tag, mono)) {
        s->family = CSS_FAMILY_MONO;
        if (parent && parent->family != CSS_FAMILY_MONO) s->font_size = s->font_size * 13.0f / 16.0f;
    }
    if (!strcmp(tag, "pre") || !strcmp(tag, "listing") || !strcmp(tag, "xmp") || !strcmp(tag, "plaintext"))
        s->white_space = CSS_WS_PRE;
    if (!strcmp(tag, "textarea")) s->white_space = CSS_WS_PRE_WRAP;
    if (!strcmp(tag, "nobr")) s->white_space = CSS_WS_NOWRAP;
    if (!strcmp(tag, "center")) s->text_align = CSS_ALIGN_CENTER;
    if (!strcmp(tag, "th")) s->text_align = CSS_ALIGN_CENTER;
    if (!strcmp(tag, "small") || !strcmp(tag, "sub") || !strcmp(tag, "sup")) s->font_size *= 0.83f;
    if (!strcmp(tag, "big")) s->font_size *= 1.2f;
    if (!strcmp(tag, "sub")) s->vertical_align = CSS_VA_SUB;
    if (!strcmp(tag, "sup")) s->vertical_align = CSS_VA_SUPER;
    if (!strcmp(tag, "u") || !strcmp(tag, "ins")) s->decoration = CSS_UNDERLINE;
    if (!strcmp(tag, "s") || !strcmp(tag, "del") || !strcmp(tag, "strike")) s->decoration = CSS_LINE_THROUGH;
    if (!strcmp(tag, "mark")) s->background_color = 0xFFFFFF00u;
    if (!strcmp(tag, "a") && dom->attr(el, "href")) {
        s->color = (dom->state && (dom->state(el) & CSS_VISITED)) ? 0xFF551A8Bu : 0xFF0000EEu;
        s->decoration = CSS_UNDERLINE;
        s->cursor = CSS_CURSOR_POINTER;
    }
    if (!strcmp(tag, "hr")) {
        border(s, 1, CSS_BORDER_INSET, 0xFFC0C0C0u);
        s->margin[CSS_TOP] = s->margin[CSS_BOTTOM] = px(8);
        s->margin[CSS_LEFT] = s->margin[CSS_RIGHT] = autolen();
    }
    if (!strcmp(tag, "fieldset")) {
        border(s, 2, CSS_BORDER_GROOVE, 0xFFC0C0C0u);
        for (int i = 0; i < 4; i++) s->padding[i] = px(i % 2 ? 12 : 6);
        s->margin[CSS_LEFT] = s->margin[CSS_RIGHT] = px(2);
    }
    if (!strcmp(tag, "button")) {
        border(s, 1, CSS_BORDER_SOLID, 0xFF8F8F9Du);
        s->background_color = 0xFFEFEFF2u;
        s->padding[CSS_TOP] = s->padding[CSS_BOTTOM] = px(2);
        s->padding[CSS_LEFT] = s->padding[CSS_RIGHT] = px(8);
        s->border_radius = 3;
        s->font_size = 13.33f;
    }
    if (!strcmp(tag, "input") || !strcmp(tag, "select") || !strcmp(tag, "textarea")) s->font_size = 13.33f;
    if (!strcmp(tag, "table")) {
        s->border_spacing = 2;
        s->border_collapse = 0;
        s->text_align = CSS_ALIGN_LEFT;
    }
    if (!strcmp(tag, "td") || !strcmp(tag, "th")) {
        for (int i = 0; i < 4; i++) s->padding[i] = px(1);
        s->vertical_align = CSS_VA_MIDDLE;
    }
    if (!strcmp(tag, "caption")) s->text_align = CSS_ALIGN_CENTER;
    // presentational attributes
    uint32_t c;
    const char *v;
    if ((v = dom->attr(el, "bgcolor")) && !css_parse_color(v, &c)) s->background_color = c;
    if (!strcmp(tag, "font") && (v = dom->attr(el, "color")) && !css_parse_color(v, &c)) s->color = c;
    if (!strcmp(tag, "body") && (v = dom->attr(el, "text")) && !css_parse_color(v, &c)) s->color = c;
    if ((v = dom->attr(el, "align")) && strcmp(tag, "img") && strcmp(tag, "table")) {
        if (!strcasecmp(v, "center") || !strcasecmp(v, "middle")) s->text_align = CSS_ALIGN_CENTER;
        else if (!strcasecmp(v, "right")) s->text_align = CSS_ALIGN_RIGHT;
        else if (!strcasecmp(v, "justify")) s->text_align = CSS_ALIGN_JUSTIFY;
    }
    if (!strcmp(tag, "img") && (v = dom->attr(el, "align"))) {
        if (!strcasecmp(v, "left")) s->float_ = CSS_FLOAT_LEFT;
        else if (!strcasecmp(v, "right")) s->float_ = CSS_FLOAT_RIGHT;
        else if (!strcasecmp(v, "middle")) s->vertical_align = CSS_VA_MIDDLE;
    }
    if (!strcmp(tag, "table") && (v = dom->attr(el, "align"))) {
        if (!strcasecmp(v, "left")) s->float_ = CSS_FLOAT_LEFT;
        else if (!strcasecmp(v, "right")) s->float_ = CSS_FLOAT_RIGHT;
    }
    if ((v = dom->attr(el, "valign"))) {
        if (!strcasecmp(v, "top")) s->vertical_align = CSS_VA_TOP;
        else if (!strcasecmp(v, "bottom")) s->vertical_align = CSS_VA_BOTTOM;
        else if (!strcasecmp(v, "middle")) s->vertical_align = CSS_VA_MIDDLE;
    }
    if ((v = dom->attr(el, "width")) && (!strcmp(tag, "table") || !strcmp(tag, "td") || !strcmp(tag, "th") || !strcmp(tag, "hr"))) {
        float n = (float)atof(v);
        if (n > 0) s->width = strchr(v, '%') ? pct(n) : px(n);
    }
    if (!strcmp(tag, "table")) {
        if ((v = dom->attr(el, "border")) && atoi(v) > 0) border(s, (float)atoi(v), CSS_BORDER_OUTSET, 0xFF808080u);
        if ((v = dom->attr(el, "cellspacing"))) s->border_spacing = (float)atoi(v);
    }
    if (!strcmp(tag, "td") || !strcmp(tag, "th")) {
        const void *t = table_of(dom, el);
        if (t && (v = dom->attr(t, "border")) && atoi(v) > 0) border(s, 1, CSS_BORDER_INSET, 0xFF808080u);
        if (t && (v = dom->attr(t, "cellpadding")))
            for (int i = 0; i < 4; i++) s->padding[i] = px((float)atoi(v));
        if (dom->attr(el, "nowrap")) s->white_space = CSS_WS_NOWRAP;
    }
    if ((v = dom->attr(el, "style"))) apply_style_attr(s, v);
    if (s->line_height <= 0 || !parent || s->font_size != parent->font_size) s->line_height = s->font_size * 1.2f;
    s->decorations = (parent ? parent->decorations : 0) | s->decoration;
}

int css_compute_pseudo(struct css_engine *css, const void *el, const struct css_style *el_style, int which,
                       struct css_style *out) {
    (void)css;
    (void)el;
    (void)el_style;
    (void)which;
    (void)out;
    return 0;
}
