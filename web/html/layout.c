// Layout: from a styled document to boxes with page coordinates.
//
// The box tree follows CSS 2: block containers hold either block-level
// children or inline content (a list of items: text runs, inline element
// starts and ends, line breaks, atomic inlines such as images and
// inline-blocks, and floats), with anonymous blocks wrapped around inline
// content that sits beside blocks. Tables become TABLE > ROW > CELL (row
// groups are flattened), flex containers lay out their children as items.
// Absolutely positioned and fixed boxes are kept aside and laid out last,
// against their containing block.
//
// What it does: margin collapsing (siblings, parent and first/last child,
// empty blocks), auto margins, min/max sizes, box-sizing, floats with clear
// and line boxes that flow around them, line breaking with white-space,
// text-align, text-indent, vertical-align, inline boxes with padding and
// borders, list markers, tables with colspan/rowspan and auto column widths,
// flex rows and columns with grow/shrink/wrap/justify/align, relative,
// absolute and fixed positioning, overflow clipping (in paint.c).
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "exs_css.h"
#include "html_internal.h"
#include "web_layout.h"

#define MAXI(a, b) ((a) > (b) ? (a) : (b))
#define MINI(a, b) ((a) < (b) ? (a) : (b))

struct flt {
    int x, y, w, h; // margin box
    int right;
};

// a block formatting context: the floats in it
struct bfc {
    struct flt *f;
    int n, cap;
};

static int len_px(struct css_len l, float ref) { return (int)lroundf(css_resolve(l, ref, 0)); }
static int is_auto(struct css_len l) { return l.kind == CSS_LEN_AUTO; }
static int border_w(const struct css_style *st, int side) {
    const struct css_border *b = &st->border[side];
    if (b->style == CSS_BORDER_NONE || b->style == CSS_BORDER_HIDDEN) return 0;
    return (int)lroundf(b->width);
}

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// --- boxes ------------------------------------------------------------------------------

static struct box *new_box(enum box_kind kind, html_node *node, const struct css_style *st) {
    struct box *b = calloc(1, sizeof(*b));
    b->kind = kind;
    b->node = node;
    b->st = st;
    b->last_space = 1;
    return b;
}

static struct box *anon_box(enum box_kind kind, const struct css_style *parent_st) {
    struct box *b = new_box(kind, 0, 0);
    b->anon_st = malloc(sizeof(struct css_style));
    css_inherit(parent_st, b->anon_st);
    b->anon_st->display = kind == BOX_CELL  ? CSS_DISPLAY_TABLE_CELL
                          : kind == BOX_ROW ? CSS_DISPLAY_TABLE_ROW
                                            : CSS_DISPLAY_BLOCK;
    b->st = b->anon_st;
    return b;
}

static void add_child(struct box *parent, struct box *child) {
    child->parent = parent;
    if (parent->last) parent->last->next = child;
    else parent->first = child;
    parent->last = child;
}

static struct item *add_item(struct box *b, enum item_kind kind, const struct css_style *st, html_node *node) {
    if (b->nitems == b->cap_items) {
        b->cap_items = b->cap_items ? b->cap_items * 2 : 8;
        b->items = realloc(b->items, sizeof(struct item) * (size_t)b->cap_items);
    }
    struct item *it = &b->items[b->nitems++];
    memset(it, 0, sizeof(*it));
    it->kind = kind;
    it->st = st;
    it->node = node;
    return it;
}

static struct frag *add_frag(struct box *b) {
    if (b->nfrags == b->cap_frags) {
        b->cap_frags = b->cap_frags ? b->cap_frags * 2 : 8;
        b->frags = realloc(b->frags, sizeof(struct frag) * (size_t)b->cap_frags);
    }
    struct frag *f = &b->frags[b->nfrags++];
    memset(f, 0, sizeof(*f));
    return f;
}

static void free_box(struct box *b) {
    if (!b) return;
    struct box *c = b->first;
    while (c) {
        struct box *n = c->next;
        free_box(c);
        c = n;
    }
    for (int i = 0; i < b->nitems; i++) {
        free(b->items[i].text);
        free(b->items[i].own_st);
        if (b->items[i].kind == IT_ATOMIC || b->items[i].kind == IT_FLOAT) free_box(b->items[i].box);
    }
    free(b->items);
    free(b->frags);
    free(b->anon_st);
    free(b->label); // pictures belong to whoever loaded them (web_image_fn)
    free(b);
}

static int has_inline(const struct box *b) { return b->nitems > 0; }

static int in_flow(const struct box *b) {
    return b->st->float_ == CSS_FLOAT_NONE && b->st->position != CSS_POS_ABSOLUTE &&
           b->st->position != CSS_POS_FIXED;
}

// --- building the box tree -------------------------------------------------------------------

struct builder {
    struct web_page *page;
    struct css_engine *css;
};

static void build_children(struct builder *bd, struct box *container, html_node *el, int blockify);

// where inline content added to container goes: container itself while it has
// no block children, else an anonymous block after them
static struct box *inline_target(struct box *container) {
    if (container->kind == BOX_FLEX || container->kind == BOX_TABLE || container->kind == BOX_ROW) {
        // text in a flex container or a table becomes an anonymous item or cell
        if (container->last && !container->last->node && !container->last->pseudo &&
            container->last->kind == (container->kind == BOX_ROW ? BOX_CELL : BOX_BLOCK))
            return container->last;
        struct box *a = anon_box(container->kind == BOX_ROW ? BOX_CELL : BOX_BLOCK, container->st);
        add_child(container, a);
        return a;
    }
    if (!container->first) return container;
    struct box *last = container->last;
    if (!last->node && last->kind == BOX_BLOCK && !last->pseudo && !last->first) return last;
    struct box *a = anon_box(BOX_BLOCK, container->st);
    add_child(container, a);
    return a;
}

// adds a block-level child, first moving inline content already there into an anonymous block
static void add_block(struct box *container, struct box *child) {
    if (container->kind == BOX_BLOCK || container->kind == BOX_CELL) {
        if (has_inline(container) && !container->first) {
            struct box *a = anon_box(BOX_BLOCK, container->st);
            a->items = container->items;
            a->nitems = container->nitems;
            a->cap_items = container->cap_items;
            a->last_space = container->last_space;
            container->items = 0;
            container->nitems = container->cap_items = 0;
            add_child(container, a);
        }
    }
    add_child(container, child);
}

static void add_text(struct box *container, const char *s, size_t n, const struct css_style *st, html_node *node,
                     struct css_style *own) {
    struct box *t = inline_target(container);
    int ws = st->white_space;
    int collapse = ws == CSS_WS_NORMAL || ws == CSS_WS_NOWRAP || ws == CSS_WS_PRE_LINE;
    int keep_newlines = ws == CSS_WS_PRE || ws == CSS_WS_PRE_WRAP || ws == CSS_WS_PRE_LINE;
    char *buf = malloc(n * 8 + 1);
    size_t o = 0;
    int cap_next = t->last_space; // for text-transform: capitalize
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\r') continue;
        if (c == '\n' && keep_newlines) {
            if (o) {
                struct item *it = add_item(t, IT_TEXT, st, node);
                it->text = html_strndup(buf, o);
                it->len = (int)o;
                o = 0;
            }
            add_item(t, IT_BREAK, st, node);
            t->last_space = 1;
            t->column = 0;
            continue;
        }
        if (is_space(c) && collapse) {
            if (!t->last_space) buf[o++] = ' ';
            t->last_space = 1;
            cap_next = 1;
            continue;
        }
        if (c == '\t') {
            int spaces = 8 - t->column % 8;
            for (int k = 0; k < spaces; k++) buf[o++] = ' ';
            t->column += spaces;
            t->last_space = 0;
            continue;
        }
        if (st->text_transform == CSS_TT_UPPERCASE && c >= 'a' && c <= 'z') c = (char)(c - 32);
        else if (st->text_transform == CSS_TT_LOWERCASE && c >= 'A' && c <= 'Z') c = (char)(c + 32);
        else if (st->text_transform == CSS_TT_CAPITALIZE && cap_next && c >= 'a' && c <= 'z') c = (char)(c - 32);
        cap_next = is_space(c);
        buf[o++] = c;
        if (((unsigned char)c & 0xC0) != 0x80) t->column++;
        t->last_space = c == ' ' && !collapse ? 0 : 0;
    }
    if (o) {
        struct item *it = add_item(t, IT_TEXT, st, node);
        it->text = html_strndup(buf, o);
        it->len = (int)o;
        it->own_st = own;
        own = 0;
    }
    free(buf);
    free(own);
}

static int tag_is(const html_node *n, const char *t) { return n && n->type == HTML_ELEMENT && !strcmp(n->tag, t); }

static int span_attr(const html_node *n, const char *name) {
    const char *v = html_attr_get(n, name);
    int k = v ? atoi(v) : 1;
    return k < 1 ? 1 : k > 1000 ? 1000 : k;
}

static void add_pseudo(struct builder *bd, struct box *container, html_node *el, int which) {
    struct css_style tmp;
    if (!css_compute_pseudo(bd->css, el, el->style, which, &tmp)) return;
    if (tmp.display == CSS_DISPLAY_NONE) return;
    const char *content = tmp.content ? tmp.content : "";
    if (tmp.display != CSS_DISPLAY_INLINE || tmp.clear != CSS_CLEAR_NONE) {
        // a block ::after (clearfix) or ::before
        struct box *b = new_box(BOX_BLOCK, 0, 0);
        b->anon_st = malloc(sizeof(tmp));
        *b->anon_st = tmp;
        b->st = b->anon_st;
        b->pseudo = which;
        if (*content) add_text(b, content, strlen(content), b->st, el, 0);
        if (tmp.float_ != CSS_FLOAT_NONE) {
            b->is_bfc = 1;
            struct item *it = add_item(inline_target(container), IT_FLOAT, b->st, el);
            it->box = b;
            b->parent = container;
        } else {
            add_block(container, b);
        }
        return;
    }
    if (!*content) return;
    struct css_style *own = malloc(sizeof(tmp));
    *own = tmp;
    // an inline pseudo element: its text, wrapped in start/end so its background shows
    struct box *t = inline_target(container);
    add_item(t, IT_START, own, el);
    add_text(container, content, strlen(content), own, el, 0);
    struct item *end = add_item(inline_target(container), IT_END, own, el);
    end->own_st = own;
}

static struct web_image *load_img(struct builder *bd, const char *src) {
    if (!src || !*src || !bd->page->load_image) return 0;
    return bd->page->load_image(src, bd->page->load_data);
}

static int is_replaced(const html_node *n) {
    static const char *const r[] = {"img", "input", "select", "textarea", "iframe", "video", "canvas", "svg",
                                    "object", "embed", "audio", "meter", "progress", 0};
    for (int i = 0; r[i]; i++)
        if (!strcmp(n->tag, r[i])) return 1;
    return 0;
}

static struct box *make_box(struct builder *bd, html_node *el, int display) {
    const struct css_style *st = el->style;
    enum box_kind kind = BOX_BLOCK;
    switch (display) {
    case CSS_DISPLAY_TABLE:
    case CSS_DISPLAY_INLINE_TABLE: kind = BOX_TABLE; break;
    case CSS_DISPLAY_FLEX:
    case CSS_DISPLAY_INLINE_FLEX: kind = BOX_FLEX; break;
    case CSS_DISPLAY_TABLE_ROW: kind = BOX_ROW; break;
    case CSS_DISPLAY_TABLE_CELL: kind = BOX_CELL; break;
    default: kind = BOX_BLOCK;
    }
    struct box *b = new_box(kind, el, st);
    if (kind == BOX_CELL) {
        b->colspan = span_attr(el, "colspan");
        b->rowspan = span_attr(el, "rowspan");
    }
    (void)bd;
    return b;
}

static void build_replaced(struct builder *bd, struct box *b, html_node *el) {
    b->kind = BOX_REPLACED;
    if (!strcmp(el->tag, "img")) {
        b->image = load_img(bd, html_attr_get(el, "src"));
    } else if (!strcmp(el->tag, "input")) {
        const char *type = html_attr_get(el, "type");
        const char *value = html_attr_get(el, "value");
        if (type && (!strcmp(type, "submit") || !strcmp(type, "button") || !strcmp(type, "reset")))
            b->label = html_strdup(value ? value : !strcmp(type, "reset") ? "Reset" : !strcmp(type, "submit") ? "Submit" : "");
        else if (type && (!strcmp(type, "checkbox") || !strcmp(type, "radio")))
            b->label = 0;
        else if (value && *value)
            b->label = html_strdup(type && !strcmp(type, "password") ? "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2" : value);
    } else if (!strcmp(el->tag, "select")) {
        html_node *chosen = 0;
        for (html_node *n = el; n; n = html_next(n, el))
            if (tag_is(n, "option") && (!chosen || html_attr_get(n, "selected"))) {
                if (!chosen || html_attr_get(n, "selected")) chosen = n;
                if (html_attr_get(n, "selected")) break;
            }
        b->label = chosen ? html_text_content(chosen) : html_strdup("");
    } else if (!strcmp(el->tag, "textarea")) {
        b->label = html_text_content(el);
    }
}

static int list_index(html_node *li) {
    const char *v = html_attr_get(li, "value");
    if (v) return atoi(v);
    html_node *list = li->parent;
    int start = 1;
    const char *s = list ? html_attr_get(list, "start") : 0;
    if (s) start = atoi(s);
    int k = 0;
    for (html_node *n = list ? list->first_child : 0; n && n != li; n = n->next) {
        if (n->type != HTML_ELEMENT || !n->style || n->style->display != CSS_DISPLAY_LIST_ITEM) continue;
        const char *nv = html_attr_get(n, "value");
        if (nv) {
            start = atoi(nv) + 1;
            k = 0;
        } else {
            k++;
        }
    }
    return start + k;
}

// absolutely positioned and fixed boxes are laid out last (layout_positioned)
static void add_positioned(struct builder *bd, struct box *container, struct box *b) {
    b->parent = container;
    b->static_after = container->last;
    b->is_bfc = 1;
    struct web_page *pg = bd->page;
    if (pg->npositioned == pg->cap_positioned) {
        pg->cap_positioned = pg->cap_positioned ? pg->cap_positioned * 2 : 8;
        pg->positioned = realloc(pg->positioned, sizeof(struct box *) * (size_t)pg->cap_positioned);
    }
    pg->positioned[pg->npositioned++] = b;
}

static void build_node(struct builder *bd, struct box *container, html_node *n, int blockify) {
    if (n->type == HTML_TEXT) {
        add_text(container, n->text, strlen(n->text), n->style, n, 0);
        return;
    }
    if (n->type != HTML_ELEMENT || !n->style) return;
    const struct css_style *st = n->style;
    int display = st->display;
    if (display == CSS_DISPLAY_NONE) return;
    if (tag_is(n, "input")) {
        const char *type = html_attr_get(n, "type");
        if (type && !strcmp(type, "hidden")) return;
    }
    if (display == CSS_DISPLAY_CONTENTS) {
        build_children(bd, container, n, blockify);
        return;
    }
    if (tag_is(n, "br")) {
        add_item(inline_target(container), IT_BREAK, st, n);
        inline_target(container)->last_space = 1;
        return;
    }
    int positioned = st->position == CSS_POS_ABSOLUTE || st->position == CSS_POS_FIXED;
    int floating = !positioned && st->float_ != CSS_FLOAT_NONE;
    if (blockify || positioned || floating) {
        // flex items, floats and positioned boxes are blocks whatever their display
        if (display == CSS_DISPLAY_INLINE || display == CSS_DISPLAY_INLINE_BLOCK) display = CSS_DISPLAY_BLOCK;
        else if (display == CSS_DISPLAY_INLINE_TABLE) display = CSS_DISPLAY_TABLE;
        else if (display == CSS_DISPLAY_INLINE_FLEX) display = CSS_DISPLAY_FLEX;
    }
    int replaced = is_replaced(n);
    if (tag_is(n, "img") && !replaced) replaced = 1;
    if (display == CSS_DISPLAY_INLINE && !replaced) {
        struct box *t = inline_target(container);
        add_item(t, IT_START, st, n);
        add_pseudo(bd, container, n, CSS_BEFORE);
        build_children(bd, container, n, 0);
        add_pseudo(bd, container, n, CSS_AFTER);
        add_item(inline_target(container), IT_END, st, n);
        return;
    }
    if (replaced && tag_is(n, "img")) {
        struct web_image *img = load_img(bd, html_attr_get(n, "src"));
        if (!img) {
            // no picture: its alt text in its place, unless it was given a size
            const char *alt = html_attr_get(n, "alt");
            if (alt && *alt && !html_attr_get(n, "width") && is_auto(st->width)) {
                add_text(container, alt, strlen(alt), st, n, 0);
                return;
            }
        }
        struct box *b = new_box(BOX_REPLACED, n, st);
        b->image = img;
        if (display == CSS_DISPLAY_INLINE) display = CSS_DISPLAY_INLINE_BLOCK;
        if (positioned) {
            add_positioned(bd, container, b);
            return;
        }
        if (floating) {
            struct item *it = add_item(inline_target(container), IT_FLOAT, st, n);
            it->box = b;
            b->parent = container;
            b->is_bfc = 1;
        } else if (display == CSS_DISPLAY_INLINE_BLOCK) {
            struct item *it = add_item(inline_target(container), IT_ATOMIC, st, n);
            it->box = b;
            b->parent = container;
            inline_target(container)->last_space = 0;
        } else {
            add_block(container, b);
        }
        return;
    }
    if (container->kind == BOX_TABLE &&
        (display == CSS_DISPLAY_TABLE_ROW_GROUP || display == CSS_DISPLAY_TABLE_HEADER_GROUP ||
         display == CSS_DISPLAY_TABLE_FOOTER_GROUP)) {
        // row groups (tbody, thead, tfoot): their rows join the table
        build_children(bd, container, n, 0);
        return;
    }
    if (display == CSS_DISPLAY_TABLE_COLUMN || display == CSS_DISPLAY_TABLE_COLUMN_GROUP) return;
    struct box *b = make_box(bd, n, display);
    if (replaced) build_replaced(bd, b, n);
    if (display == CSS_DISPLAY_LIST_ITEM) b->list_index = list_index(n);
    if (b->kind != BOX_REPLACED) {
        if (b->kind == BOX_TABLE || b->kind == BOX_ROW) {
            build_children(bd, b, n, 0);
        } else {
            add_pseudo(bd, b, n, CSS_BEFORE);
            build_children(bd, b, n, b->kind == BOX_FLEX);
            add_pseudo(bd, b, n, CSS_AFTER);
        }
    }
    if (positioned) {
        add_positioned(bd, container, b);
        return;
    }
    if (floating) {
        b->is_bfc = 1;
        struct item *it = add_item(inline_target(container), IT_FLOAT, st, n);
        it->box = b;
        b->parent = container;
        return;
    }
    int inline_level = display == CSS_DISPLAY_INLINE_BLOCK || display == CSS_DISPLAY_INLINE_TABLE ||
                       display == CSS_DISPLAY_INLINE_FLEX || display == CSS_DISPLAY_INLINE_GRID ||
                       (display == CSS_DISPLAY_INLINE && replaced);
    if (inline_level && container->kind != BOX_FLEX) {
        b->is_bfc = 1;
        struct box *t = inline_target(container);
        struct item *it = add_item(t, IT_ATOMIC, st, n);
        it->box = b;
        b->parent = container;
        t->last_space = 0;
        return;
    }
    // block-level: in a table, rows and cells go where they belong
    if (container->kind == BOX_TABLE) {
        if (b->kind == BOX_CELL) {
            struct box *row = container->last && container->last->kind == BOX_ROW && !container->last->node
                                  ? container->last
                                  : 0;
            if (!row) {
                row = anon_box(BOX_ROW, container->st);
                add_child(container, row);
            }
            add_child(row, b);
            return;
        }
        if (b->kind != BOX_ROW && display != CSS_DISPLAY_TABLE_CAPTION && !b->node) {
            add_child(container, b);
            return;
        }
        if (b->kind != BOX_ROW && display != CSS_DISPLAY_TABLE_CAPTION) {
            // row groups (tbody, thead, tfoot): their rows join the table
            if (display == CSS_DISPLAY_TABLE_ROW_GROUP || display == CSS_DISPLAY_TABLE_HEADER_GROUP ||
                display == CSS_DISPLAY_TABLE_FOOTER_GROUP || display == CSS_DISPLAY_TABLE_COLUMN ||
                display == CSS_DISPLAY_TABLE_COLUMN_GROUP) {
                struct box *c = b->first;
                while (c) {
                    struct box *next = c->next;
                    c->next = 0;
                    if (c->kind == BOX_ROW) add_child(container, c);
                    else free_box(c);
                    c = next;
                }
                b->first = b->last = 0;
                free_box(b);
                return;
            }
            // anything else in a table goes in a cell of its own row
            struct box *row = anon_box(BOX_ROW, container->st);
            struct box *cell = anon_box(BOX_CELL, container->st);
            cell->colspan = cell->rowspan = 1;
            add_child(container, row);
            add_child(row, cell);
            add_block(cell, b);
            return;
        }
    } else if (container->kind == BOX_ROW) {
        if (b->kind != BOX_CELL) {
            struct box *cell = inline_target(container); // an anonymous cell
            cell->colspan = cell->rowspan = 1;
            add_block(cell, b);
            return;
        }
        add_child(container, b);
        return;
    } else if (b->kind == BOX_CELL || b->kind == BOX_ROW) {
        // table parts outside a table are laid out as blocks
        b->kind = BOX_BLOCK;
    }
    add_block(container, b);
}

static void build_children(struct builder *bd, struct box *container, html_node *el, int blockify) {
    for (html_node *c = el->first_child; c; c = c->next) {
        if (c->type == HTML_TEXT && (container->kind == BOX_TABLE || container->kind == BOX_ROW ||
                                     container->kind == BOX_FLEX || blockify)) {
            // white space between table parts or flex items makes no box
            const char *t = c->text;
            while (*t && is_space(*t)) t++;
            if (!*t) continue;
        }
        if (blockify && c->type == HTML_TEXT) {
            struct box *a = anon_box(BOX_BLOCK, container->st);
            add_child(container, a);
            add_text(a, c->text, strlen(c->text), c->style, c, 0);
            continue;
        }
        build_node(bd, container, c, blockify);
    }
    if (container->kind == BOX_ROW || container->kind == BOX_TABLE) {
        for (struct box *c = container->first; c; c = c->next)
            if (c->kind == BOX_CELL && !c->colspan) c->colspan = c->rowspan = 1;
    }
}

// --- floats ---------------------------------------------------------------------------------

// the space left free by floats between y and y + h, within [*l, *r)
static void float_space(const struct bfc *bfc, int y, int h, int *l, int *r) {
    if (h < 1) h = 1;
    for (int i = 0; i < bfc->n; i++) {
        const struct flt *f = &bfc->f[i];
        if (f->y >= y + h || f->y + f->h <= y) continue;
        if (f->right) *r = MINI(*r, f->x);
        else *l = MAXI(*l, f->x + f->w);
    }
}

static int float_bottom(const struct bfc *bfc, int which) {
    int b = INT32_MIN;
    for (int i = 0; i < bfc->n; i++) {
        const struct flt *f = &bfc->f[i];
        if (which == 3 || (which == 1 && !f->right) || (which == 2 && f->right)) b = MAXI(b, f->y + f->h);
    }
    return b;
}

// the lowest float bottom below y, to try placing something there next
static int next_float_edge(const struct bfc *bfc, int y) {
    int best = INT32_MAX;
    for (int i = 0; i < bfc->n; i++) {
        int b = bfc->f[i].y + bfc->f[i].h;
        if (b > y && b < best) best = b;
    }
    return best == INT32_MAX ? y + 1 : best;
}

static void add_float(struct bfc *bfc, int x, int y, int w, int h, int right) {
    if (bfc->n == bfc->cap) {
        bfc->cap = bfc->cap ? bfc->cap * 2 : 4;
        bfc->f = realloc(bfc->f, sizeof(struct flt) * (size_t)bfc->cap);
    }
    bfc->f[bfc->n++] = (struct flt){x, y, w, h, right};
}

// --- intrinsic widths -----------------------------------------------------------------------

static void layout_box(struct box *b, struct bfc *bfc, int cb_x, int cb_w, int cb_h, int y, int shrink);
static void intrinsic(struct box *b, int *mn, int *mx);

// padding + border (+ margins when with_margins) on the left and right, the parts that don't depend on the width
static int h_edges(const struct box *b, int with_margins) {
    const struct css_style *st = b->st;
    int e = border_w(st, CSS_LEFT) + border_w(st, CSS_RIGHT) + (int)lroundf(st->padding[CSS_LEFT].px) +
            (int)lroundf(st->padding[CSS_RIGHT].px);
    if (with_margins) {
        if (st->margin[CSS_LEFT].kind == CSS_LEN) e += (int)lroundf(st->margin[CSS_LEFT].px);
        if (st->margin[CSS_RIGHT].kind == CSS_LEN) e += (int)lroundf(st->margin[CSS_RIGHT].px);
    }
    return e;
}

static void outer_intrinsic(struct box *b, int *mn, int *mx) {
    intrinsic(b, mn, mx);
    int e = h_edges(b, 1);
    *mn += e;
    *mx += e;
}

static int fixed_width(const struct box *b, int *w) {
    const struct css_style *st = b->st;
    if (st->width.kind != CSS_LEN || st->width.pct != 0) return 0;
    int v = (int)lroundf(st->width.px);
    if (st->box_sizing == CSS_BORDER_BOX) v -= h_edges(b, 0);
    *w = v < 0 ? 0 : v;
    return 1;
}

static void replaced_size(struct box *b, int cb_w, int *w, int *h);
static void table_columns(struct box *t, int **mins, int **maxs, int *ncols);

static void inline_intrinsic(struct box *b, int *mn, int *mx) {
    float line = 0, word = 0, best_line = 0, best_word = 0;
    for (int i = 0; i < b->nitems; i++) {
        struct item *it = &b->items[i];
        switch (it->kind) {
        case IT_TEXT: {
            struct web_font f;
            web_font(it->st, &f);
            int nowrap = it->st->white_space == CSS_WS_NOWRAP || it->st->white_space == CSS_WS_PRE;
            const char *s = it->text;
            int len = it->len;
            int start = 0;
            for (int k = 0; k <= len; k++) {
                if (k == len || (!nowrap && s[k] == ' ')) {
                    float ww = web_text_width(&f, s + start, k - start);
                    word += ww;
                    line += ww;
                    if (k < len) {
                        float sp = web_char_width(&f, ' ');
                        line += sp;
                        best_word = fmaxf(best_word, word);
                        word = 0;
                    }
                    start = k + 1;
                }
            }
            break;
        }
        case IT_START:
        case IT_END: {
            const struct css_style *st = it->st;
            int side = it->kind == IT_START ? CSS_LEFT : CSS_RIGHT;
            float e = border_w(st, side) + st->padding[side].px + (st->margin[side].kind == CSS_LEN ? st->margin[side].px : 0);
            line += e;
            word += e;
            break;
        }
        case IT_BREAK:
            best_line = fmaxf(best_line, line);
            best_word = fmaxf(best_word, word);
            line = word = 0;
            break;
        case IT_ATOMIC:
        case IT_FLOAT: {
            int amn, amx;
            outer_intrinsic(it->box, &amn, &amx);
            if (it->kind == IT_FLOAT) {
                best_word = fmaxf(best_word, (float)amn);
                line += (float)amx;
            } else {
                best_word = fmaxf(best_word, fmaxf(word, 0) + 0);
                best_word = fmaxf(best_word, (float)amn);
                word = 0;
                line += (float)amx;
            }
            break;
        }
        }
    }
    best_line = fmaxf(best_line, line);
    best_word = fmaxf(best_word, word);
    *mn = (int)ceilf(best_word);
    *mx = (int)ceilf(best_line);
}

static void intrinsic(struct box *b, int *mn, int *mx) {
    if (b->have_intrinsic) {
        *mn = b->min_w;
        *mx = b->max_w;
        return;
    }
    int lo = 0, hi = 0, fw;
    if (b->kind == BOX_REPLACED) {
        int w, h;
        replaced_size(b, 0, &w, &h);
        lo = hi = w;
    } else if (fixed_width(b, &fw)) {
        lo = hi = fw;
    } else if (b->kind == BOX_TABLE) {
        int *mins, *maxs, n;
        table_columns(b, &mins, &maxs, &n);
        int sp = b->st->border_collapse ? 0 : (int)lroundf(b->st->border_spacing);
        lo = hi = sp * (n + 1);
        for (int i = 0; i < n; i++) {
            lo += mins[i];
            hi += maxs[i];
        }
        free(mins);
        free(maxs);
        for (struct box *c = b->first; c; c = c->next)
            if (c->kind != BOX_ROW) {
                int a, z;
                outer_intrinsic(c, &a, &z);
                lo = MAXI(lo, a);
                hi = MAXI(hi, a);
            }
    } else if (b->kind == BOX_FLEX) {
        int row = b->st->flex_direction == CSS_FLEX_ROW || b->st->flex_direction == CSS_FLEX_ROW_REVERSE;
        int gap = (int)lroundf(b->st->column_gap), k = 0;
        for (struct box *c = b->first; c; c = c->next, k++) {
            int a, z;
            outer_intrinsic(c, &a, &z);
            if (row) {
                lo = b->st->flex_wrap == CSS_NOWRAP ? lo + a + (k ? gap : 0) : MAXI(lo, a);
                hi += z + (k ? gap : 0);
            } else {
                lo = MAXI(lo, a);
                hi = MAXI(hi, z);
            }
        }
    } else if (b->first) {
        for (struct box *c = b->first; c; c = c->next) {
            int a, z;
            outer_intrinsic(c, &a, &z);
            lo = MAXI(lo, a);
            hi = MAXI(hi, z);
        }
    } else {
        inline_intrinsic(b, &lo, &hi);
    }
    // min-width and max-width in pixels bound the result
    const struct css_style *st = b->st;
    if (st->max_width.kind == CSS_LEN && st->max_width.pct == 0) {
        int m = (int)st->max_width.px - (st->box_sizing == CSS_BORDER_BOX ? h_edges(b, 0) : 0);
        hi = MINI(hi, m);
        lo = MINI(lo, m);
    }
    if (st->min_width.kind == CSS_LEN && st->min_width.pct == 0) {
        int m = (int)st->min_width.px - (st->box_sizing == CSS_BORDER_BOX ? h_edges(b, 0) : 0);
        hi = MAXI(hi, m);
        lo = MAXI(lo, m);
    }
    if (hi < lo) hi = lo;
    b->min_w = lo;
    b->max_w = hi;
    b->have_intrinsic = 1;
    *mn = lo;
    *mx = hi;
}

// --- moving boxes -------------------------------------------------------------------------

static void shift_box(struct box *b, int dx, int dy) {
    if (!dx && !dy) return;
    b->x += dx;
    b->y += dy;
    b->baseline += dy;
    for (int i = 0; i < b->nfrags; i++) {
        b->frags[i].x += (float)dx;
        b->frags[i].y += dy;
        b->frags[i].baseline += dy;
    }
    for (int i = 0; i < b->nitems; i++)
        if (b->items[i].kind == IT_ATOMIC || b->items[i].kind == IT_FLOAT) shift_box(b->items[i].box, dx, dy);
    for (struct box *c = b->first; c; c = c->next) shift_box(c, dx, dy);
}

// --- resolving the box model ------------------------------------------------------------------

static void resolve_edges(struct box *b, int cb_w) {
    const struct css_style *st = b->st;
    for (int s = 0; s < 4; s++) {
        b->margin[s] = is_auto(st->margin[s]) ? 0 : len_px(st->margin[s], (float)cb_w);
        b->padding[s] = MAXI(0, len_px(st->padding[s], (float)cb_w));
        b->border[s] = border_w(st, s);
    }
    if (b->kind == BOX_ROW) {
        memset(b->margin, 0, sizeof(b->margin));
        memset(b->padding, 0, sizeof(b->padding));
    }
    if (b->kind == BOX_CELL) memset(b->margin, 0, sizeof(b->margin));
}

static int establishes_bfc(const struct box *b) {
    const struct css_style *st = b->st;
    return b->is_bfc || b->kind != BOX_BLOCK || st->overflow != CSS_OVERFLOW_VISIBLE ||
           st->display == CSS_DISPLAY_INLINE_BLOCK || st->display == CSS_DISPLAY_TABLE_CELL ||
           st->display == CSS_DISPLAY_TABLE_CAPTION || (b->node && b->node->parent && b->node->parent->type == HTML_DOCUMENT);
}

static int combine_margins(int a, int b) {
    if (a >= 0 && b >= 0) return MAXI(a, b);
    if (a < 0 && b < 0) return MINI(a, b);
    return a + b;
}

static struct box *first_in_flow(struct box *b) {
    for (struct box *c = b->first; c; c = c->next)
        if (in_flow(c)) return c;
    return 0;
}

// resolves b's margins against cb_w and its top margin collapsed with its first child's
static void prepare_margins(struct box *b, int cb_w) {
    resolve_edges(b, cb_w);
    b->collapsed_mt = b->margin[CSS_TOP];
    b->collapsed_mb = b->margin[CSS_BOTTOM];
    if (b->kind != BOX_BLOCK || establishes_bfc(b) || b->border[CSS_TOP] || b->padding[CSS_TOP] || has_inline(b))
        return;
    struct box *c = first_in_flow(b);
    if (!c || c != b->first || (c->kind != BOX_BLOCK && c->kind != BOX_TABLE && c->kind != BOX_FLEX)) return;
    int w = cb_w - b->margin[CSS_LEFT] - b->margin[CSS_RIGHT] - b->border[CSS_LEFT] - b->border[CSS_RIGHT] -
            b->padding[CSS_LEFT] - b->padding[CSS_RIGHT];
    if (!is_auto(b->st->width)) w = len_px(b->st->width, (float)cb_w);
    prepare_margins(c, w);
    c->mt_absorbed = 1;
    b->collapsed_mt = combine_margins(b->margin[CSS_TOP], c->collapsed_mt);
}

// a block with nothing in it, whose margins collapse through it
static int is_empty_block(const struct box *b) {
    return b->kind == BOX_BLOCK && b->h == 0 && !b->first && !b->nfrags && !establishes_bfc(b) &&
           is_auto(b->st->height) && css_resolve(b->st->min_height, 0, 0) <= 0;
}

// --- inline layout ------------------------------------------------------------------------------

struct line {
    struct box *b;
    struct bfc *bfc;
    int left0, right0;   // the content box's edges
    int top;             // top of the current line
    int l, r;            // this line's room (after floats)
    float x;             // pen, page coordinates
    int first_frag;      // the first of this line's fragments in b->frags
    int has_content;
    int forced;          // ended by <br> or a newline
    int line_no;
    int indent;
    // open inline elements, and where on this line they started
    struct open_inline {
        struct item *it;
        float start;
    } open[64];
    int nopen;
    struct item *pending_floats[32];
    int npending;
    int strut_asc, strut_desc;
};

static void half_leading(const struct css_style *st, const struct web_font *f, float *asc, float *desc) {
    float lh = st->line_height > 0 ? st->line_height : f->size * 1.2f;
    float content = f->ascent + f->descent;
    float lead = (lh - content) / 2;
    *asc = f->ascent + lead;
    *desc = f->descent + lead;
}

static void line_room(struct line *ln) {
    ln->l = ln->left0;
    ln->r = ln->right0;
    float_space(ln->bfc, ln->top, ln->strut_asc + ln->strut_desc, &ln->l, &ln->r);
    ln->x = (float)ln->l + (ln->line_no == 0 ? (float)ln->indent : 0);
}

static void place_float(struct line *ln, struct box *f, int y);

static void start_line(struct line *ln) {
    ln->first_frag = ln->b->nfrags;
    ln->has_content = 0;
    ln->forced = 0;
    line_room(ln);
    // inline elements still open continue on this line
    for (int i = 0; i < ln->nopen; i++) ln->open[i].start = ln->x;
}

static void emit_inline_box(struct line *ln, struct open_inline *o, float end, int open_left, int open_right) {
    struct frag *f = add_frag(ln->b);
    f->kind = FRAG_INLINE_BOX;
    f->st = o->it->st;
    f->node = o->it->node;
    f->x = o->start;
    f->w = (int)lroundf(end - o->start);
    f->open_left = open_left;
    f->open_right = open_right;
}

static void trim_trailing_space(struct line *ln) {
    for (int i = ln->b->nfrags - 1; i >= ln->first_frag; i--) {
        struct frag *f = &ln->b->frags[i];
        if (f->kind == FRAG_INLINE_BOX) continue;
        if (f->kind != FRAG_TEXT) return;
        int ws = f->st->white_space;
        if (ws == CSS_WS_PRE || ws == CSS_WS_PRE_WRAP) return;
        int len = f->len;
        while (len > 0 && f->text[len - 1] == ' ') len--;
        if (len == f->len) return;
        struct web_font font;
        web_font(f->st, &font);
        float cut = web_text_width(&font, f->text + len, f->len - len);
        f->len = len;
        f->w = (int)lroundf(web_text_width(&font, f->text, len));
        if (i == ln->b->nfrags - 1 || 1) ln->x -= cut;
        if (len) return;
    }
}

// how far sub and sup (on the text or the inline elements around it) move text down
static float text_shift(const struct frag *f) {
    float shift = 0;
    const html_node *n = f->node;
    if (n && n->type == HTML_TEXT) n = n->parent;
    for (; n && n->type == HTML_ELEMENT && n->style && n->style->display == CSS_DISPLAY_INLINE; n = n->parent) {
        const struct css_style *st = n->style;
        if (st->vertical_align == CSS_VA_SUB) shift += st->font_size * 0.25f;
        else if (st->vertical_align == CSS_VA_SUPER) shift -= st->font_size * 0.4f;
    }
    if (f->st->vertical_align == CSS_VA_SUB) shift += f->st->font_size * 0.25f;
    else if (f->st->vertical_align == CSS_VA_SUPER) shift -= f->st->font_size * 0.4f;
    return shift;
}

static void end_line(struct line *ln, int last) {
    struct box *b = ln->b;
    trim_trailing_space(ln);
    // inline boxes still open end at the line's end and go on to the next
    for (int i = 0; i < ln->nopen; i++) {
        struct open_inline *o = &ln->open[i];
        int started_here = 0;
        for (int k = ln->first_frag; k < b->nfrags; k++)
            if (b->frags[k].kind == FRAG_INLINE_BOX && b->frags[k].node == o->it->node) started_here = 1;
        (void)started_here;
        emit_inline_box(ln, o, ln->x, o->it->kind == IT_START && o->start > (float)ln->l + 0.5f, 0);
    }
    if (!ln->has_content) {
        b->nfrags = ln->first_frag;
        if (ln->forced) {
            ln->top += ln->strut_asc + ln->strut_desc;
        }
        ln->line_no += ln->forced;
        return;
    }
    // the line's height: the strut, and every piece's ascent and descent around the baseline
    float asc = (float)ln->strut_asc, desc = (float)ln->strut_desc;
    for (int i = ln->first_frag; i < b->nfrags; i++) {
        struct frag *f = &b->frags[i];
        if (f->kind == FRAG_TEXT) {
            struct web_font font;
            web_font(f->st, &font);
            float a, d;
            half_leading(f->st, &font, &a, &d);
            float shift = text_shift(f);
            asc = fmaxf(asc, a - shift);
            desc = fmaxf(desc, d + shift);
        } else if (f->kind == FRAG_ATOMIC) {
            struct box *ab = f->box;
            float h = (float)(ab->h + ab->margin[CSS_TOP] + ab->margin[CSS_BOTTOM]);
            int va = ab->st->vertical_align;
            if (va == CSS_VA_MIDDLE) {
                float mid = (float)ln->strut_asc * 0.35f;
                asc = fmaxf(asc, h / 2 + mid);
                desc = fmaxf(desc, h / 2 - mid);
            } else if (va == CSS_VA_TOP || va == CSS_VA_TEXT_TOP) {
                desc = fmaxf(desc, h - asc);
            } else if (va == CSS_VA_BOTTOM || va == CSS_VA_TEXT_BOTTOM) {
                asc = fmaxf(asc, h - desc);
            } else if (ab->has_baseline) {
                float ba = (float)(ab->baseline - ab->y + ab->margin[CSS_TOP]);
                asc = fmaxf(asc, ba);
                desc = fmaxf(desc, h - ba);
            } else {
                asc = fmaxf(asc, h);
            }
        }
    }
    int baseline = ln->top + (int)lroundf(asc);
    int line_h = (int)lroundf(asc + desc);
    // horizontal alignment
    float used = ln->x - (float)ln->l;
    float room = (float)(ln->r - ln->l);
    float dx = 0;
    int align = b->st->text_align;
    if (align == CSS_ALIGN_CENTER) dx = (room - used) / 2;
    else if (align == CSS_ALIGN_RIGHT) dx = room - used;
    if (dx < 0) dx = 0;
    float extra_per_space = 0;
    if (align == CSS_ALIGN_JUSTIFY && !last && !ln->forced && used < room) {
        int spaces = 0;
        for (int i = ln->first_frag; i < b->nfrags; i++)
            if (b->frags[i].kind == FRAG_TEXT)
                for (int k = 0; k < b->frags[i].len; k++) spaces += b->frags[i].text[k] == ' ';
        if (spaces) extra_per_space = (room - used) / (float)spaces;
    }
    (void)extra_per_space; // justified text is drawn left aligned
    for (int i = ln->first_frag; i < b->nfrags; i++) {
        struct frag *f = &b->frags[i];
        f->x += dx;
        if (f->kind == FRAG_TEXT) {
            struct web_font font;
            web_font(f->st, &font);
            float shift = text_shift(f);
            f->baseline = baseline + (int)lroundf(shift);
            f->y = f->baseline - (int)lroundf(font.ascent);
            f->h = (int)lroundf(font.ascent + font.descent);
        } else if (f->kind == FRAG_INLINE_BOX) {
            struct web_font font;
            web_font(f->st, &font);
            f->baseline = baseline;
            int pt = len_px(f->st->padding[CSS_TOP], 0), pb = len_px(f->st->padding[CSS_BOTTOM], 0);
            f->y = baseline - (int)lroundf(font.ascent) - pt - border_w(f->st, CSS_TOP);
            f->h = (int)lroundf(font.ascent + font.descent) + pt + pb + border_w(f->st, CSS_TOP) +
                   border_w(f->st, CSS_BOTTOM);
        } else if (f->kind == FRAG_ATOMIC) {
            struct box *ab = f->box;
            int h = ab->h + ab->margin[CSS_TOP] + ab->margin[CSS_BOTTOM];
            int va = ab->st->vertical_align, top;
            if (va == CSS_VA_MIDDLE) top = baseline - (int)lroundf((float)ln->strut_asc * 0.35f) - h / 2;
            else if (va == CSS_VA_TOP || va == CSS_VA_TEXT_TOP) top = ln->top;
            else if (va == CSS_VA_BOTTOM || va == CSS_VA_TEXT_BOTTOM) top = ln->top + line_h - h;
            else if (ab->has_baseline)
                top = baseline - (ab->baseline - ab->y + ab->margin[CSS_TOP]);
            else top = baseline - h;
            int want_x = (int)lroundf(f->x) + ab->margin[CSS_LEFT];
            shift_box(ab, want_x - ab->x, top + ab->margin[CSS_TOP] - ab->y);
            f->y = ab->y;
            f->h = ab->h;
            f->baseline = baseline;
        }
    }
    if (!b->has_baseline) {
        b->baseline = baseline;
        b->has_baseline = 1;
    }
    ln->top += line_h;
    ln->line_no++;
    // floats that didn't fit on this line go below it
    int n = ln->npending;
    ln->npending = 0;
    for (int i = 0; i < n; i++) place_float(ln, ln->pending_floats[i]->box, ln->top);
}

static void place_float(struct line *ln, struct box *f, int y) {
    int cb_w = ln->right0 - ln->left0;
    layout_box(f, 0, 0, cb_w, -1, 0, 1);
    int ow = f->w + f->margin[CSS_LEFT] + f->margin[CSS_RIGHT];
    int oh = f->h + f->margin[CSS_TOP] + f->margin[CSS_BOTTOM];
    int right = f->st->float_ == CSS_FLOAT_RIGHT;
    int clear = f->st->clear;
    if (clear) y = MAXI(y, float_bottom(ln->bfc, clear == CSS_CLEAR_LEFT ? 1 : clear == CSS_CLEAR_RIGHT ? 2 : 3));
    // earlier floats on the same side stay above this one's top
    for (int i = 0; i < ln->bfc->n; i++) y = MAXI(y, ln->bfc->f[i].y);
    for (int tries = 0; tries < 1000; tries++) {
        int l = ln->left0, r = ln->right0;
        float_space(ln->bfc, y, oh, &l, &r);
        if (r - l >= ow || (l == ln->left0 && r == ln->right0)) {
            int x = right ? r - ow : l;
            add_float(ln->bfc, x, y, ow, oh, right);
            shift_box(f, x + f->margin[CSS_LEFT] - f->x, y + f->margin[CSS_TOP] - f->y);
            return;
        }
        y = next_float_edge(ln->bfc, y);
    }
}

static void add_text_frag(struct line *ln, struct item *it, const char *s, int len, float w) {
    struct box *b = ln->b;
    struct frag *last = b->nfrags > ln->first_frag ? &b->frags[b->nfrags - 1] : 0;
    if (last && last->kind == FRAG_TEXT && last->node == it->node && last->st == it->st &&
        last->text + last->len == s) {
        last->len += len;
        last->w = (int)lroundf(ln->x + w - last->x);
    } else {
        struct frag *f = add_frag(b);
        f->kind = FRAG_TEXT;
        f->st = it->st;
        f->node = it->node;
        f->text = s;
        f->len = len;
        f->x = ln->x;
        f->w = (int)lroundf(w);
    }
    ln->x += w;
    ln->has_content = 1;
}

static int line_empty(const struct line *ln) { return !ln->has_content; }

static int layout_inline(struct box *b, struct bfc *bfc, int left, int width, int top) {
    struct line *ln = calloc(1, sizeof(*ln));
    ln->b = b;
    ln->bfc = bfc;
    ln->left0 = left;
    ln->right0 = left + width;
    ln->top = top;
    ln->indent = len_px(b->st->text_indent, (float)width);
    struct web_font sf;
    web_font(b->st, &sf);
    float sa, sd;
    half_leading(b->st, &sf, &sa, &sd);
    ln->strut_asc = (int)lroundf(sa);
    ln->strut_desc = (int)lroundf(sd);
    b->nfrags = 0;
    start_line(ln);
    for (int i = 0; i < b->nitems; i++) {
        struct item *it = &b->items[i];
        switch (it->kind) {
        case IT_TEXT: {
            struct web_font f;
            web_font(it->st, &f);
            int ws = it->st->white_space;
            int wrap = ws != CSS_WS_NOWRAP && ws != CSS_WS_PRE;
            int collapse = ws == CSS_WS_NORMAL || ws == CSS_WS_NOWRAP || ws == CSS_WS_PRE_LINE;
            const char *s = it->text;
            int len = it->len, pos = 0;
            while (pos < len) {
                // the next word and the spaces after it
                int e = pos;
                if (wrap) {
                    while (e < len && s[e] != ' ') e++;
                    while (e < len && s[e] == ' ') e++;
                } else {
                    e = len;
                }
                int word_end = e;
                while (word_end > pos && s[word_end - 1] == ' ' && collapse) word_end--;
                float ww = web_text_width(&f, s + pos, word_end - pos);
                if (wrap && !line_empty(ln) && ln->x + ww > (float)ln->r + 0.01f) {
                    end_line(ln, 0);
                    start_line(ln);
                }
                if (line_empty(ln) && collapse) {
                    // no spaces at the start of a line
                    while (pos < e && s[pos] == ' ') pos++;
                    if (pos == e) continue;
                }
                float w = web_text_width(&f, s + pos, e - pos);
                if (wrap && line_empty(ln) && ln->x + ww > (float)ln->r && word_end - pos > 1) {
                    // a word wider than the whole line: break it where it must
                    float room = (float)ln->r - ln->x;
                    int fit = web_text_fit(&f, s + pos, word_end - pos, room);
                    if (fit > 0 && (ww > (float)(ln->r - ln->l) * 1.0f) && word_end - pos > 24) {
                        add_text_frag(ln, it, s + pos, fit, web_text_width(&f, s + pos, fit));
                        pos += fit;
                        end_line(ln, 0);
                        start_line(ln);
                        continue;
                    }
                }
                add_text_frag(ln, it, s + pos, e - pos, w);
                pos = e;
            }
            break;
        }
        case IT_START: {
            int ml = len_px(it->st->margin[CSS_LEFT], (float)width);
            ln->x += (float)ml;
            if (ln->nopen < 64) {
                ln->open[ln->nopen].it = it;
                ln->open[ln->nopen].start = ln->x;
                ln->nopen++;
            }
            int edge = border_w(it->st, CSS_LEFT) + len_px(it->st->padding[CSS_LEFT], (float)width);
            ln->x += (float)edge;
            if (edge || it->st->background_color >> 24) ln->has_content |= edge > 0;
            break;
        }
        case IT_END: {
            int edge = border_w(it->st, CSS_RIGHT) + len_px(it->st->padding[CSS_RIGHT], (float)width);
            ln->x += (float)edge;
            if (edge) ln->has_content = 1;
            for (int k = ln->nopen - 1; k >= 0; k--) {
                if (ln->open[k].it->node == it->node && ln->open[k].it->st == it->st) {
                    emit_inline_box(ln, &ln->open[k], ln->x, 1, 1);
                    // left edge only where it really started
                    struct frag *fb = &b->frags[b->nfrags - 1];
                    fb->open_left = 1;
                    memmove(&ln->open[k], &ln->open[k + 1], sizeof(ln->open[0]) * (size_t)(ln->nopen - k - 1));
                    ln->nopen--;
                    break;
                }
            }
            ln->x += (float)len_px(it->st->margin[CSS_RIGHT], (float)width);
            break;
        }
        case IT_BREAK:
            ln->forced = 1;
            if (!ln->has_content) {
                // an empty line still takes a line's height
                ln->top += ln->strut_asc + ln->strut_desc;
                ln->line_no++;
                b->nfrags = ln->first_frag;
                start_line(ln);
                break;
            }
            end_line(ln, 0);
            start_line(ln);
            break;
        case IT_ATOMIC: {
            struct box *ab = it->box;
            layout_box(ab, 0, 0, width, -1, 0, 1);
            float ow = (float)(ab->w + ab->margin[CSS_LEFT] + ab->margin[CSS_RIGHT]);
            if (!line_empty(ln) && ln->x + ow > (float)ln->r + 0.01f && it->st->white_space != CSS_WS_NOWRAP) {
                end_line(ln, 0);
                start_line(ln);
            }
            struct frag *f = add_frag(b);
            f->kind = FRAG_ATOMIC;
            f->box = ab;
            f->st = ab->st;
            f->node = ab->node;
            f->x = ln->x;
            f->w = (int)ow;
            ln->x += ow;
            ln->has_content = 1;
            break;
        }
        case IT_FLOAT:
            if (line_empty(ln)) {
                place_float(ln, it->box, ln->top);
                line_room(ln);
                for (int k = 0; k < ln->nopen; k++) ln->open[k].start = ln->x;
            } else if (ln->npending < 32) {
                ln->pending_floats[ln->npending++] = it;
            } else {
                place_float(ln, it->box, ln->top);
            }
            break;
        }
    }
    end_line(ln, 1);
    int bottom = ln->top;
    free(ln);
    return bottom - top;
}

// --- replaced elements ------------------------------------------------------------------------

static void replaced_size(struct box *b, int cb_w, int *w, int *h) {
    const struct css_style *st = b->st;
    html_node *n = b->node;
    struct web_font f;
    web_font(st, &f);
    int line = (int)lroundf(f.ascent + f.descent);
    int nw = 0, nh = 0; // natural size
    const char *tag = n ? n->tag : "";
    if (b->image) {
        nw = b->image->w;
        nh = b->image->h;
    } else if (!strcmp(tag, "input")) {
        const char *type = html_attr_get(n, "type");
        if (type && (!strcmp(type, "checkbox") || !strcmp(type, "radio"))) nw = nh = 13;
        else if (b->label && type && (!strcmp(type, "submit") || !strcmp(type, "button") || !strcmp(type, "reset"))) {
            nw = (int)web_text_width(&f, b->label, (int)strlen(b->label)) + 20;
            nh = line + 8;
        } else {
            const char *size = html_attr_get(n, "size");
            int chars = size ? atoi(size) : 20;
            if (chars < 1) chars = 20;
            nw = (int)(web_char_width(&f, '0') * (float)chars) + 8;
            nh = line + 8;
        }
    } else if (!strcmp(tag, "select")) {
        nw = (int)web_text_width(&f, b->label ? b->label : "", b->label ? (int)strlen(b->label) : 0) + 32;
        nh = line + 8;
    } else if (!strcmp(tag, "textarea")) {
        const char *c = html_attr_get(n, "cols"), *r = html_attr_get(n, "rows");
        nw = (int)(web_char_width(&f, '0') * (float)(c ? atoi(c) : 20)) + 8;
        nh = line * (r ? atoi(r) : 2) + 8;
    } else if (!strcmp(tag, "progress") || !strcmp(tag, "meter")) {
        nw = 160;
        nh = 16;
    } else {
        nw = 300;
        nh = 150;
    }
    // attributes, then CSS
    const char *aw = n ? html_attr_get(n, "width") : 0, *ah = n ? html_attr_get(n, "height") : 0;
    int ww = -1, hh = -1;
    if (aw && atoi(aw) > 0 && !strchr(aw, '%')) ww = atoi(aw);
    if (ah && atoi(ah) > 0 && !strchr(ah, '%')) hh = atoi(ah);
    if (!is_auto(st->width) && (st->width.pct == 0 || cb_w > 0)) {
        ww = len_px(st->width, (float)cb_w);
        if (st->box_sizing == CSS_BORDER_BOX) ww -= h_edges(b, 0);
    }
    if (!is_auto(st->height) && st->height.pct == 0) hh = len_px(st->height, 0);
    if (ww < 0 && hh < 0) {
        ww = nw;
        hh = nh;
    } else if (ww < 0) {
        ww = nh ? hh * nw / nh : nw;
    } else if (hh < 0) {
        hh = nw ? ww * nh / nw : nh;
    }
    // max-width: 100% and the like keep the shape
    if (st->max_width.kind == CSS_LEN && (st->max_width.pct == 0 || cb_w > 0)) {
        int m = len_px(st->max_width, (float)cb_w);
        if (ww > m && m >= 0) {
            if (is_auto(st->height)) hh = ww ? hh * m / ww : hh;
            ww = m;
        }
    }
    if (st->max_height.kind == CSS_LEN && st->max_height.pct == 0) {
        int m = len_px(st->max_height, 0);
        if (hh > m && m >= 0) {
            if (is_auto(st->width)) ww = hh ? ww * m / hh : ww;
            hh = m;
        }
    }
    *w = ww < 0 ? 0 : ww;
    *h = hh < 0 ? 0 : hh;
}

// --- tables -------------------------------------------------------------------------------------

struct grid {
    struct box ***cells; // cells[row][col]: the cell covering it, or 0
    struct box **rows;
    int nrows, ncols;
};

static void build_grid(struct box *t, struct grid *g) {
    int nrows = 0;
    for (struct box *r = t->first; r; r = r->next)
        if (r->kind == BOX_ROW) nrows++;
    g->nrows = nrows;
    g->rows = calloc((size_t)nrows + 1, sizeof(struct box *));
    g->cells = calloc((size_t)nrows + 1, sizeof(struct box **));
    int ncols = 0, cap = 8;
    for (int i = 0; i < nrows; i++) g->cells[i] = calloc((size_t)cap, sizeof(struct box *));
    int ri = 0;
    for (struct box *r = t->first; r; r = r->next) {
        if (r->kind != BOX_ROW) continue;
        g->rows[ri] = r;
        int col = 0;
        for (struct box *c = r->first; c; c = c->next) {
            if (c->kind != BOX_CELL) continue;
            while (col < cap && g->cells[ri][col]) col++;
            int span = c->colspan, rspan = MINI(c->rowspan, nrows - ri);
            if (col + span > cap) {
                int ncap = MAXI(cap * 2, col + span + 1);
                for (int k = 0; k < nrows; k++) {
                    g->cells[k] = realloc(g->cells[k], sizeof(struct box *) * (size_t)ncap);
                    memset(g->cells[k] + cap, 0, sizeof(struct box *) * (size_t)(ncap - cap));
                }
                cap = ncap;
            }
            c->col = col;
            c->rowspan = rspan < 1 ? 1 : rspan;
            for (int y = 0; y < c->rowspan; y++)
                for (int x = 0; x < span; x++) g->cells[ri + y][col + x] = c;
            col += span;
            ncols = MAXI(ncols, col);
        }
        ri++;
    }
    g->ncols = ncols;
}

static void free_grid(struct grid *g) {
    for (int i = 0; i < g->nrows; i++) free(g->cells[i]);
    free(g->cells);
    free(g->rows);
}

static void cell_widths(struct box *c, int table_w, int *mn, int *mx) {
    resolve_edges(c, table_w);
    intrinsic(c, mn, mx);
    int e = c->padding[CSS_LEFT] + c->padding[CSS_RIGHT] + c->border[CSS_LEFT] + c->border[CSS_RIGHT];
    *mn += e;
    *mx += e;
    const struct css_style *st = c->st;
    if (st->width.kind == CSS_LEN) {
        int w = len_px(st->width, (float)table_w);
        if (st->box_sizing != CSS_BORDER_BOX) w += e;
        if (st->width.pct == 0 || table_w > 0) {
            *mx = MAXI(*mn, w);
            if (st->width.pct == 0) *mn = MAXI(*mn, MINI(w, *mx));
        }
    }
    if (c->node && html_attr_get(c->node, "nowrap")) *mn = *mx;
}

static void column_widths(struct box *t, struct grid *g, int table_w, int *mins, int *maxs) {
    for (int k = 0; k < g->ncols; k++) mins[k] = maxs[k] = 0;
    // single-column cells first, then spanning cells share out what they need more
    for (int pass = 0; pass < 2; pass++) {
        for (int r = 0; r < g->nrows; r++) {
            for (int k = 0; k < g->ncols; k++) {
                struct box *c = g->cells[r][k];
                if (!c || c->col != k || (r > 0 && g->cells[r - 1][k] == c)) continue;
                int span = MINI(c->colspan, g->ncols - k);
                if ((span == 1) != (pass == 0)) continue;
                int mn, mx;
                cell_widths(c, table_w, &mn, &mx);
                if (span == 1) {
                    mins[k] = MAXI(mins[k], mn);
                    maxs[k] = MAXI(maxs[k], mx);
                    continue;
                }
                int sp = t->st->border_collapse ? 0 : (int)lroundf(t->st->border_spacing);
                int have_mn = sp * (span - 1), have_mx = sp * (span - 1);
                for (int x = 0; x < span; x++) {
                    have_mn += mins[k + x];
                    have_mx += maxs[k + x];
                }
                for (int x = 0; x < span; x++) {
                    if (mn > have_mn) mins[k + x] += (mn - have_mn + span - 1) / span;
                    if (mx > have_mx) maxs[k + x] += (mx - have_mx + span - 1) / span;
                }
            }
        }
    }
    for (int k = 0; k < g->ncols; k++)
        if (maxs[k] < mins[k]) maxs[k] = mins[k];
}

static void table_columns(struct box *t, int **mins, int **maxs, int *ncols) {
    struct grid g;
    build_grid(t, &g);
    *mins = calloc((size_t)g.ncols + 1, sizeof(int));
    *maxs = calloc((size_t)g.ncols + 1, sizeof(int));
    column_widths(t, &g, 0, *mins, *maxs);
    *ncols = g.ncols;
    free_grid(&g);
}

// lays out the table's contents in its content box (x, y, width); returns the height
static int layout_table_contents(struct box *t, int x, int y, int width, int width_fixed) {
    struct grid g;
    build_grid(t, &g);
    int n = g.ncols;
    int sp = t->st->border_collapse ? 0 : (int)lroundf(t->st->border_spacing);
    int *mins = calloc((size_t)n + 1, sizeof(int)), *maxs = calloc((size_t)n + 1, sizeof(int));
    int *cols = calloc((size_t)n + 1, sizeof(int));
    column_widths(t, &g, width, mins, maxs);
    int sum_min = 0, sum_max = 0;
    for (int k = 0; k < n; k++) {
        sum_min += mins[k];
        sum_max += maxs[k];
    }
    int room = width - sp * (n + 1);
    if (!width_fixed && sum_max < room) room = sum_max;
    if (room < sum_min) room = sum_min;
    if (sum_max <= room) {
        // everything fits: share what's left in proportion to the widest content
        int extra = room - sum_max, given = 0;
        for (int k = 0; k < n; k++) {
            int add = sum_max ? (int)((long)extra * maxs[k] / sum_max) : extra / (n ? n : 1);
            cols[k] = maxs[k] + add;
            given += add;
        }
        if (n) cols[n - 1] += extra - given;
    } else {
        int span = sum_max - sum_min, extra = room - sum_min, given = 0;
        for (int k = 0; k < n; k++) {
            int add = span ? (int)((long)extra * (maxs[k] - mins[k]) / span) : 0;
            cols[k] = mins[k] + add;
            given += add;
        }
        if (n) cols[n - 1] += extra - given;
    }
    int table_inner = sp * (n + 1);
    for (int k = 0; k < n; k++) table_inner += cols[k];
    // captions above
    int cy = y;
    for (struct box *c = t->first; c; c = c->next) {
        if (c->kind == BOX_ROW) continue;
        prepare_margins(c, table_inner);
        layout_box(c, 0, x, table_inner, -1, cy + c->margin[CSS_TOP], 0);
        cy += c->h + c->margin[CSS_TOP] + c->margin[CSS_BOTTOM];
    }
    // cells, row by row
    int *heights = calloc((size_t)g.nrows + 1, sizeof(int));
    for (int r = 0; r < g.nrows; r++) {
        for (int k = 0; k < n; k++) {
            struct box *c = g.cells[r][k];
            if (!c || c->col != k || (r > 0 && g.cells[r - 1][k] == c)) continue;
            int span = MINI(c->colspan, n - k);
            int w = sp * (span - 1);
            for (int s = 0; s < span; s++) w += cols[k + s];
            c->is_bfc = 1;
            layout_box(c, 0, 0, w, -1, 0, 0);
            // the cell takes exactly its columns' width
            if (c->w != w) c->w = w;
            if (c->rowspan == 1) heights[r] = MAXI(heights[r], c->h);
        }
        const struct css_style *rs = g.rows[r]->st;
        if (rs->height.kind == CSS_LEN && rs->height.pct == 0) heights[r] = MAXI(heights[r], len_px(rs->height, 0));
    }
    // cells spanning rows: the last row they cover grows if they need more
    for (int r = 0; r < g.nrows; r++)
        for (int k = 0; k < n; k++) {
            struct box *c = g.cells[r][k];
            if (!c || c->col != k || c->rowspan == 1 || (r > 0 && g.cells[r - 1][k] == c)) continue;
            int have = sp * (c->rowspan - 1);
            for (int s = 0; s < c->rowspan; s++) have += heights[r + s];
            if (c->h > have) heights[r + c->rowspan - 1] += c->h - have;
        }
    // place rows and cells
    int ry = cy + sp;
    int *row_y = calloc((size_t)g.nrows + 1, sizeof(int));
    for (int r = 0; r < g.nrows; r++) {
        row_y[r] = ry;
        struct box *row = g.rows[r];
        row->x = x + sp;
        row->y = ry;
        row->w = table_inner - 2 * sp;
        row->h = heights[r];
        ry += heights[r] + sp;
    }
    int *col_x = calloc((size_t)n + 1, sizeof(int));
    int cx = x + sp;
    for (int k = 0; k < n; k++) {
        col_x[k] = cx;
        cx += cols[k] + sp;
    }
    for (int r = 0; r < g.nrows; r++)
        for (int k = 0; k < n; k++) {
            struct box *c = g.cells[r][k];
            if (!c || c->col != k || (r > 0 && g.cells[r - 1][k] == c)) continue;
            int h = sp * (c->rowspan - 1);
            for (int s = 0; s < c->rowspan; s++) h += heights[r + s];
            int content_h = c->h;
            shift_box(c, col_x[k] - c->x, row_y[r] - c->y);
            // vertical-align inside the cell: move the contents, not the cell
            int va = c->st->vertical_align, dy = 0;
            if (va == CSS_VA_MIDDLE) dy = (h - content_h) / 2;
            else if (va == CSS_VA_BOTTOM) dy = h - content_h;
            if (dy > 0) {
                for (struct box *ch = c->first; ch; ch = ch->next) shift_box(ch, 0, dy);
                for (int i = 0; i < c->nfrags; i++) {
                    c->frags[i].y += dy;
                    c->frags[i].baseline += dy;
                }
                for (int i = 0; i < c->nitems; i++)
                    if (c->items[i].kind == IT_ATOMIC || c->items[i].kind == IT_FLOAT) shift_box(c->items[i].box, 0, dy);
                c->baseline += dy;
            }
            c->h = h;
        }
    if (g.nrows && g.rows[0]->first) {
        t->baseline = g.rows[0]->first->baseline;
        t->has_baseline = g.rows[0]->first->has_baseline;
    }
    int height = ry - y;
    if (!g.nrows) height = cy - y;
    free(mins);
    free(maxs);
    free(cols);
    free(heights);
    free(row_y);
    free(col_x);
    free_grid(&g);
    t->min_w = table_inner; // remember the used width for the caller
    return height;
}

// --- flex -------------------------------------------------------------------------------------

static int layout_flex_contents(struct box *b, int x, int y, int width, int fixed_h) {
    const struct css_style *st = b->st;
    int row = st->flex_direction == CSS_FLEX_ROW || st->flex_direction == CSS_FLEX_ROW_REVERSE;
    int reverse = st->flex_direction == CSS_FLEX_ROW_REVERSE || st->flex_direction == CSS_FLEX_COLUMN_REVERSE;
    int gap_main = (int)lroundf(row ? st->column_gap : st->row_gap);
    int gap_cross = (int)lroundf(row ? st->row_gap : st->column_gap);
    int n = 0;
    for (struct box *c = b->first; c; c = c->next) n++;
    if (!n) return 0;
    struct box **items = malloc(sizeof(struct box *) * (size_t)n);
    int k = 0;
    for (struct box *c = b->first; c; c = c->next) items[k++] = c;
    // order, then reversed
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && items[j - 1]->st->order > items[j]->st->order; j--) {
            struct box *t = items[j];
            items[j] = items[j - 1];
            items[j - 1] = t;
        }
    if (reverse)
        for (int i = 0; i < n / 2; i++) {
            struct box *t = items[i];
            items[i] = items[n - 1 - i];
            items[n - 1 - i] = t;
        }
    if (!row) {
        // a column: items stacked, stretched across unless aligned
        int cy = y;
        for (int i = 0; i < n; i++) {
            struct box *c = items[i];
            c->is_bfc = 1;
            prepare_margins(c, width);
            int align = c->st->align_self != CSS_FA_NORMAL ? c->st->align_self : st->align_items;
            int shrink = align == CSS_FA_CENTER || align == CSS_FA_START || align == CSS_FA_END;
            layout_box(c, 0, x, width, -1, cy + c->margin[CSS_TOP], shrink);
            int ow = c->w + c->margin[CSS_LEFT] + c->margin[CSS_RIGHT];
            if (align == CSS_FA_CENTER) shift_box(c, (width - ow) / 2, 0);
            else if (align == CSS_FA_END) shift_box(c, width - ow, 0);
            cy += c->h + c->margin[CSS_TOP] + c->margin[CSS_BOTTOM] + (i < n - 1 ? gap_main : 0);
        }
        int used = cy - y;
        if (fixed_h > used && n) {
            int free_space = fixed_h - used, dy = 0, step = 0;
            int jc = st->justify_content;
            if (jc == CSS_FA_CENTER) dy = free_space / 2;
            else if (jc == CSS_FA_END) dy = free_space;
            else if (jc == CSS_FA_SPACE_BETWEEN && n > 1) step = free_space / (n - 1);
            else if (jc == CSS_FA_SPACE_AROUND) dy = free_space / (2 * n), step = free_space / n;
            else if (jc == CSS_FA_SPACE_EVENLY) dy = step = free_space / (n + 1);
            for (int i = 0; i < n; i++) shift_box(items[i], 0, dy + step * i);
        }
        if (n) {
            b->baseline = items[0]->baseline;
            b->has_baseline = items[0]->has_baseline;
        }
        free(items);
        return used;
    }
    // a row: each item's base size, then lines, then grow or shrink within each line
    int *base = malloc(sizeof(int) * (size_t)n), *minw = malloc(sizeof(int) * (size_t)n);
    int *outer = malloc(sizeof(int) * (size_t)n);
    for (int i = 0; i < n; i++) {
        struct box *c = items[i];
        c->is_bfc = 1;
        prepare_margins(c, width);
        int mn, mx;
        intrinsic(c, &mn, &mx);
        int edges = c->padding[CSS_LEFT] + c->padding[CSS_RIGHT] + c->border[CSS_LEFT] + c->border[CSS_RIGHT];
        int bs;
        if (c->st->flex_basis.kind == CSS_LEN) bs = len_px(c->st->flex_basis, (float)width) + edges;
        else if (c->st->width.kind == CSS_LEN) {
            bs = len_px(c->st->width, (float)width);
            if (c->st->box_sizing != CSS_BORDER_BOX) bs += edges;
        } else bs = mx + edges;
        if (c->st->max_width.kind == CSS_LEN) bs = MINI(bs, len_px(c->st->max_width, (float)width) + (c->st->box_sizing == CSS_BORDER_BOX ? 0 : edges));
        int minc = c->st->min_width.kind == CSS_LEN ? len_px(c->st->min_width, (float)width) + edges
                   : c->st->overflow != CSS_OVERFLOW_VISIBLE ? edges
                                                              : mn + edges;
        if (c->st->width.kind == CSS_LEN && c->st->min_width.kind != CSS_LEN) minc = MINI(minc, bs);
        base[i] = bs;
        minw[i] = minc;
        outer[i] = c->margin[CSS_LEFT] + c->margin[CSS_RIGHT];
    }
    int cy = y, i = 0;
    int first_line = 1;
    while (i < n) {
        // the items on this line
        int j = i, used = 0;
        while (j < n) {
            int add = base[j] + outer[j] + (j > i ? gap_main : 0);
            if (st->flex_wrap != CSS_NOWRAP && j > i && used + add > width) break;
            used += add;
            j++;
        }
        int free_space = width - used;
        float grow = 0, shrink = 0;
        for (int q = i; q < j; q++) {
            grow += items[q]->st->flex_grow;
            shrink += items[q]->st->flex_shrink * (float)base[q];
        }
        int *size = malloc(sizeof(int) * (size_t)(j - i));
        for (int q = i; q < j; q++) {
            int s = base[q];
            if (free_space > 0 && grow > 0) s += (int)((float)free_space * items[q]->st->flex_grow / grow);
            else if (free_space < 0 && shrink > 0)
                s += (int)((float)free_space * items[q]->st->flex_shrink * (float)base[q] / shrink);
            if (s < minw[q]) s = minw[q];
            size[q - i] = s;
        }
        // lay out each item at its size, then align on the line
        int line_h = 0, line_base = 0;
        int total = 0, auto_margins = 0;
        for (int q = i; q < j; q++) {
            struct box *c = items[q];
            layout_box(c, 0, 0, size[q - i] + outer[q], -1, 0, 2);
            int oh = c->h + c->margin[CSS_TOP] + c->margin[CSS_BOTTOM];
            line_h = MAXI(line_h, oh);
            if (c->has_baseline) line_base = MAXI(line_base, c->baseline - c->y + c->margin[CSS_TOP]);
            total += c->w + outer[q] + (q > i ? gap_main : 0);
            auto_margins += is_auto(c->st->margin[CSS_LEFT]) + is_auto(c->st->margin[CSS_RIGHT]);
        }
        if (fixed_h > 0 && st->flex_wrap == CSS_NOWRAP) line_h = MAXI(line_h, fixed_h);
        int left = width - total, cx = x, step = 0;
        int jc = st->justify_content;
        if (left > 0 && auto_margins) {
            // auto margins take the free space first
        } else if (left > 0) {
            int cnt = j - i;
            if (jc == CSS_FA_CENTER) cx += left / 2;
            else if (jc == CSS_FA_END) cx += left;
            else if (jc == CSS_FA_SPACE_BETWEEN && cnt > 1) step = left / (cnt - 1);
            else if (jc == CSS_FA_SPACE_AROUND) cx += left / (2 * cnt), step = left / cnt;
            else if (jc == CSS_FA_SPACE_EVENLY) cx += left / (cnt + 1), step = left / (cnt + 1);
        }
        int per_auto = auto_margins && left > 0 ? left / auto_margins : 0;
        for (int q = i; q < j; q++) {
            struct box *c = items[q];
            if (is_auto(c->st->margin[CSS_LEFT])) cx += per_auto;
            int align = c->st->align_self != CSS_FA_NORMAL ? c->st->align_self : st->align_items;
            int oh = c->h + c->margin[CSS_TOP] + c->margin[CSS_BOTTOM];
            int dy = 0;
            if (align == CSS_FA_CENTER) dy = (line_h - oh) / 2;
            else if (align == CSS_FA_END) dy = line_h - oh;
            else if (align == CSS_FA_BASELINE && c->has_baseline)
                dy = line_base - (c->baseline - c->y + c->margin[CSS_TOP]);
            else if ((align == CSS_FA_NORMAL || align == CSS_FA_STRETCH) && is_auto(c->st->height))
                c->h = line_h - c->margin[CSS_TOP] - c->margin[CSS_BOTTOM];
            shift_box(c, cx + c->margin[CSS_LEFT] - c->x, cy + dy + c->margin[CSS_TOP] - c->y);
            cx += c->w + outer[q] + gap_main + step;
            if (is_auto(c->st->margin[CSS_RIGHT])) cx += per_auto;
            if (first_line && !b->has_baseline && c->has_baseline) {
                b->baseline = c->baseline;
                b->has_baseline = 1;
            }
        }
        free(size);
        cy += line_h + (j < n ? gap_cross : 0);
        first_line = 0;
        i = j;
    }
    free(base);
    free(minw);
    free(outer);
    free(items);
    return cy - y;
}

// --- blocks -------------------------------------------------------------------------------------

// lays out block children in the content box; returns the content height
static int layout_block_children(struct box *b, struct bfc *bfc, int x, int width, int y, int absorb_bottom) {
    int cy = y;
    int pending = 0; // a bottom margin not yet added
    for (struct box *c = b->first; c; c = c->next) {
        prepare_margins(c, width);
        int mt = c->mt_absorbed ? 0 : c->collapsed_mt;
        int gap = combine_margins(pending, mt);
        int top = cy + gap;
        int clear = c->st->clear;
        if (clear && bfc && bfc->n) {
            int fb = float_bottom(bfc, clear == CSS_CLEAR_LEFT ? 1 : clear == CSS_CLEAR_RIGHT ? 2 : 3);
            if (fb > top) top = fb;
        }
        // boxes that make their own formatting context stay clear of floats beside them
        int cx = x, cw = width;
        if (bfc && bfc->n && establishes_bfc(c) && !c->is_bfc) {
            int l = x, r = x + width;
            float_space(bfc, top, 1, &l, &r);
            cx = l;
            cw = r - l;
        }
        layout_box(c, c->kind == BOX_BLOCK && !establishes_bfc(c) ? bfc : 0, cx, cw, -1, top, 0);
        if (is_empty_block(c)) {
            // its margins collapse together, and with what comes next
            pending = combine_margins(gap, c->collapsed_mb);
            continue;
        }
        cy = top + c->h;
        pending = c->collapsed_mb;
    }
    if (absorb_bottom) {
        b->collapsed_mb = combine_margins(b->margin[CSS_BOTTOM], pending);
        return cy - y;
    }
    return cy + pending - y;
}

// Lays out b with its border box's top at y, in a containing block starting at
// cb_x, cb_w wide (cb_h: its height if known, else -1). shrink: 1 = shrink to
// fit (floats, inline-blocks), 2 = cb_w is exactly the margin box width (flex items).
static void layout_box(struct box *b, struct bfc *bfc, int cb_x, int cb_w, int cb_h, int y, int shrink) {
    const struct css_style *st = b->st;
    resolve_edges(b, cb_w);
    int mt_absorbed = b->mt_absorbed;
    int edges = b->border[CSS_LEFT] + b->border[CSS_RIGHT] + b->padding[CSS_LEFT] + b->padding[CSS_RIGHT];
    int ml = b->margin[CSS_LEFT], mr = b->margin[CSS_RIGHT];
    int avail = cb_w - ml - mr - edges; // the content width if it fills the containing block
    int w;
    int width_fixed = 0;
    if (b->kind == BOX_REPLACED) {
        int rw, rh;
        replaced_size(b, cb_w, &rw, &rh);
        b->w = rw + edges;
        b->h = rh + b->border[CSS_TOP] + b->border[CSS_BOTTOM] + b->padding[CSS_TOP] + b->padding[CSS_BOTTOM];
        if (!shrink) {
            if (is_auto(st->margin[CSS_LEFT]) && is_auto(st->margin[CSS_RIGHT])) ml = MAXI(0, (cb_w - b->w) / 2);
            else if (is_auto(st->margin[CSS_LEFT])) ml = MAXI(0, cb_w - b->w - mr);
        }
        b->x = cb_x + ml;
        b->y = y;
        b->margin[CSS_LEFT] = ml;
        b->has_baseline = 0;
        // form controls line up their text with the text around them
        if (!b->image && b->node && strcmp(b->node->tag, "img") && rh > 16) {
            struct web_font f;
            web_font(st, &f);
            int cy = y + b->border[CSS_TOP] + b->padding[CSS_TOP];
            int line = (int)lroundf(f.ascent + f.descent);
            b->baseline = strcmp(b->node->tag, "textarea") ? cy + (rh + (int)lroundf(f.ascent - f.descent)) / 2
                                                          : cy + 4 + (int)lroundf(f.ascent);
            (void)line;
            b->has_baseline = 1;
        }
        return;
    }
    if (shrink == 2) {
        w = avail;
        width_fixed = 1;
    } else if (!is_auto(st->width)) {
        w = len_px(st->width, (float)cb_w);
        if (st->box_sizing == CSS_BORDER_BOX) w -= edges;
        width_fixed = 1;
    } else if (shrink || b->kind == BOX_TABLE) {
        int mn, mx;
        intrinsic(b, &mn, &mx);
        w = MINI(MAXI(mn, avail), mx);
        if (b->kind == BOX_TABLE && !shrink) w = MINI(MAXI(mn, avail), mx);
    } else {
        w = avail;
    }
    if (st->max_width.kind == CSS_LEN && shrink != 2) {
        int m = len_px(st->max_width, (float)cb_w) - (st->box_sizing == CSS_BORDER_BOX ? edges : 0);
        if (w > m) w = m;
    }
    if (st->min_width.kind == CSS_LEN && shrink != 2) {
        int m = len_px(st->min_width, (float)cb_w) - (st->box_sizing == CSS_BORDER_BOX ? edges : 0);
        if (w < m) w = m;
    }
    if (w < 0) w = 0;
    // auto margins share what's left (centering)
    if (!shrink && b->kind != BOX_CELL) {
        int left = cb_w - w - edges - ml - mr;
        int al = is_auto(st->margin[CSS_LEFT]), ar = is_auto(st->margin[CSS_RIGHT]);
        if (b->kind == BOX_TABLE && b->node && html_attr_get(b->node, "align") &&
            !strcmp(html_attr_get(b->node, "align"), "center"))
            al = ar = 1;
        if (left > 0) {
            if (al && ar) {
                ml += left / 2;
                mr += left - left / 2;
            } else if (al) {
                ml += left;
            } else if (ar) {
                mr += left;
            }
        }
    }
    b->margin[CSS_LEFT] = ml;
    b->margin[CSS_RIGHT] = mr;
    b->x = cb_x + ml;
    b->y = y;
    b->w = w + edges;
    int cx = b->x + b->border[CSS_LEFT] + b->padding[CSS_LEFT];
    int cy = y + b->border[CSS_TOP] + b->padding[CSS_TOP];
    // the height, if given
    int fixed_h = -1;
    if (st->height.kind == CSS_LEN && (st->height.pct == 0 || cb_h >= 0)) {
        fixed_h = len_px(st->height, (float)(cb_h < 0 ? 0 : cb_h));
        if (st->box_sizing == CSS_BORDER_BOX)
            fixed_h -= b->border[CSS_TOP] + b->border[CSS_BOTTOM] + b->padding[CSS_TOP] + b->padding[CSS_BOTTOM];
        if (fixed_h < 0) fixed_h = 0;
    }
    b->has_baseline = 0;
    int content_h = 0;
    struct bfc own = {0};
    int new_bfc = !bfc || establishes_bfc(b);
    struct bfc *use = new_bfc ? &own : bfc;
    if (b->kind == BOX_TABLE) {
        content_h = layout_table_contents(b, cx, cy, w, width_fixed);
        if (b->min_w > w) b->w = b->min_w + edges; // the table needed more room
    } else if (b->kind == BOX_FLEX) {
        content_h = layout_flex_contents(b, cx, cy, w, fixed_h);
    } else if (b->first) {
        int absorb_bottom = !new_bfc && b->kind == BOX_BLOCK && !b->border[CSS_BOTTOM] && !b->padding[CSS_BOTTOM] &&
                            fixed_h < 0;
        b->collapsed_mb = b->margin[CSS_BOTTOM];
        int absorb_top = !new_bfc && b->kind == BOX_BLOCK && !b->border[CSS_TOP] && !b->padding[CSS_TOP];
        if (!absorb_top && b->first) b->first->mt_absorbed = 0;
        content_h = layout_block_children(b, use, cx, w, cy, absorb_bottom);
        for (struct box *c = b->first; c; c = c->next)
            if (c->has_baseline) {
                b->baseline = c->baseline;
                b->has_baseline = 1;
                break;
            }
    } else if (b->nitems) {
        content_h = layout_inline(b, use, cx, w, cy);
    }
    if (new_bfc && own.n) {
        // a formatting context grows to hold its floats
        int fb = float_bottom(&own, 3);
        if (fb > cy + content_h) content_h = fb - cy;
    }
    free(own.f);
    if (fixed_h >= 0) content_h = fixed_h;
    if (st->min_height.kind == CSS_LEN && st->min_height.pct == 0) content_h = MAXI(content_h, len_px(st->min_height, 0));
    if (st->max_height.kind == CSS_LEN && st->max_height.pct == 0) content_h = MINI(content_h, len_px(st->max_height, 0));
    b->h = content_h + b->border[CSS_TOP] + b->padding[CSS_TOP] + b->padding[CSS_BOTTOM] + b->border[CSS_BOTTOM];
    b->mt_absorbed = mt_absorbed;
}

// --- positioning ----------------------------------------------------------------------------------

static void relative_offsets(struct box *b) {
    const struct css_style *st = b->st;
    if (st->position == CSS_POS_RELATIVE || st->position == CSS_POS_STICKY) {
        int dx = 0, dy = 0;
        if (!is_auto(st->inset[CSS_LEFT])) dx = len_px(st->inset[CSS_LEFT], (float)(b->parent ? b->parent->w : 0));
        else if (!is_auto(st->inset[CSS_RIGHT])) dx = -len_px(st->inset[CSS_RIGHT], (float)(b->parent ? b->parent->w : 0));
        if (!is_auto(st->inset[CSS_TOP])) dy = len_px(st->inset[CSS_TOP], 0);
        else if (!is_auto(st->inset[CSS_BOTTOM])) dy = -len_px(st->inset[CSS_BOTTOM], 0);
        if (st->position == CSS_POS_STICKY) dx = dy = 0;
        shift_box(b, dx, dy);
    }
    for (struct box *c = b->first; c; c = c->next) relative_offsets(c);
    for (int i = 0; i < b->nitems; i++)
        if (b->items[i].kind == IT_ATOMIC || b->items[i].kind == IT_FLOAT) relative_offsets(b->items[i].box);
}

static void layout_positioned(struct web_page *page, struct box *b) {
    const struct css_style *st = b->st;
    // the containing block: the nearest positioned ancestor's padding box, or the viewport
    int cx = 0, cy = 0, cw = page->width, ch = page->height;
    if (st->position == CSS_POS_ABSOLUTE) {
        for (struct box *a = b->parent; a; a = a->parent) {
            if (a->st->position != CSS_POS_STATIC) {
                cx = a->x + a->border[CSS_LEFT];
                cy = a->y + a->border[CSS_TOP];
                cw = a->w - a->border[CSS_LEFT] - a->border[CSS_RIGHT];
                ch = a->h - a->border[CSS_TOP] - a->border[CSS_BOTTOM];
                break;
            }
        }
    }
    int l_auto = is_auto(st->inset[CSS_LEFT]), r_auto = is_auto(st->inset[CSS_RIGHT]);
    int t_auto = is_auto(st->inset[CSS_TOP]), b_auto = is_auto(st->inset[CSS_BOTTOM]);
    int left = len_px(st->inset[CSS_LEFT], (float)cw), right = len_px(st->inset[CSS_RIGHT], (float)cw);
    int top = len_px(st->inset[CSS_TOP], (float)ch), bottom = len_px(st->inset[CSS_BOTTOM], (float)ch);
    int width_cb = cw;
    int stretch = !l_auto && !r_auto && is_auto(st->width);
    if (stretch) width_cb = cw - left - right;
    layout_box(b, 0, 0, width_cb, ch, 0, stretch ? 0 : 1);
    if (!t_auto && !b_auto && is_auto(st->height) && b->kind != BOX_REPLACED) {
        int want = ch - top - bottom - b->margin[CSS_TOP] - b->margin[CSS_BOTTOM];
        if (want > b->h) b->h = want;
    }
    // the static position: where it would have been in the flow
    struct box *p = b->parent;
    int sx = p ? p->x + p->border[CSS_LEFT] + p->padding[CSS_LEFT] : 0;
    int sy = p ? p->y + p->border[CSS_TOP] + p->padding[CSS_TOP] : 0;
    if (b->static_after) sy = b->static_after->y + b->static_after->h + b->static_after->margin[CSS_BOTTOM];
    int x, y;
    if (!l_auto) x = cx + left + b->margin[CSS_LEFT];
    else if (!r_auto) x = cx + cw - right - b->w - b->margin[CSS_RIGHT];
    else x = sx + b->margin[CSS_LEFT];
    if (!t_auto) y = cy + top + b->margin[CSS_TOP];
    else if (!b_auto) y = cy + ch - bottom - b->h - b->margin[CSS_BOTTOM];
    else y = sy + b->margin[CSS_TOP];
    shift_box(b, x - b->x, y - b->y);
    relative_offsets(b);
    for (struct box *c = b->first; c; c = c->next) (void)c;
}

static void extent(struct box *b, int *w, int *h) {
    if (b->st->visibility == CSS_VISIBLE || 1) {
        *w = MAXI(*w, b->x + b->w);
        *h = MAXI(*h, b->y + b->h + b->margin[CSS_BOTTOM]);
    }
    if (b->st->overflow != CSS_OVERFLOW_VISIBLE) return;
    for (struct box *c = b->first; c; c = c->next) extent(c, w, h);
    for (int i = 0; i < b->nitems; i++)
        if (b->items[i].kind == IT_ATOMIC || b->items[i].kind == IT_FLOAT) extent(b->items[i].box, w, h);
    for (int i = 0; i < b->nfrags; i++)
        if (b->frags[i].kind == FRAG_TEXT) {
            *w = MAXI(*w, (int)(b->frags[i].x + (float)b->frags[i].w));
            *h = MAXI(*h, b->frags[i].y + b->frags[i].h);
        }
}

struct web_page *web_layout(html_document *doc, int width, int height, web_image_fn load_image, void *data) {
    struct web_page *page = calloc(1, sizeof(*page));
    page->doc = doc;
    page->width = width;
    page->height = height;
    page->load_image = load_image;
    page->load_data = data;
    struct builder bd = {page, doc->css};
    html_node *html = doc->html;
    if (!html->style) return page;
    // the root element's box
    page->root = new_box(BOX_BLOCK, html, html->style);
    add_pseudo(&bd, page->root, html, CSS_BEFORE);
    build_children(&bd, page->root, html, 0);
    add_pseudo(&bd, page->root, html, CSS_AFTER);
    page->root->is_bfc = 1;
    prepare_margins(page->root, width);
    layout_box(page->root, 0, 0, width, height, page->root->margin[CSS_TOP], 0);
    // the root fills at least the viewport
    if (page->root->h < height - page->root->margin[CSS_TOP]) page->root->h = height - page->root->margin[CSS_TOP];
    relative_offsets(page->root);
    for (int i = 0; i < page->npositioned; i++) layout_positioned(page, page->positioned[i]);
    // the colour behind the page: html's background, or body's
    uint32_t bg = html->style->background_color;
    if (!(bg >> 24) && doc->body && doc->body->style) bg = doc->body->style->background_color;
    page->canvas_bg = (bg >> 24) ? bg : 0xFFFFFFFFu;
    int w = width, h = 0;
    extent(page->root, &w, &h);
    for (int i = 0; i < page->npositioned; i++)
        if (page->positioned[i]->st->position == CSS_POS_ABSOLUTE) extent(page->positioned[i], &w, &h);
    page->doc_width = w;
    page->doc_height = MAXI(h, height);
    return page;
}

void web_page_free(struct web_page *page) {
    if (!page) return;
    free_box(page->root);
    for (int i = 0; i < page->npositioned; i++) free_box(page->positioned[i]);
    free(page->positioned);
    free(page);
}
