/* ui/src/css.c: the CSS engine (parser, selectors, cascade, computed values),
 * run over a small document tree built here. */
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include "check.h"

#define css_new exs_css_new
#define css_free exs_css_free
#define css_set_viewport exs_css_set_viewport
#define css_add_sheet_text exs_css_add_sheet_text
#define css_compute exs_css_compute
#define css_compute_pseudo exs_css_compute_pseudo
#define css_inherit exs_css_inherit
#define css_clear_computed exs_css_clear_computed
#define css_resolve exs_css_resolve
#define css_parse_color exs_css_parse_color
#include "exs_css.h"

/* --- a tiny document --------------------------------------------------------- */

struct node {
    const char *tag;
    const char *attrs[8][2];
    struct node *parent, *prev, *next, *first, *last;
    unsigned state;
    int text; /* has text content */
};

static struct node nodes[64];
static int nnodes;

static struct node *el(struct node *parent, const char *tag, ...) {
    struct node *n = &nodes[nnodes++];
    memset(n, 0, sizeof *n);
    n->tag = tag;
    va_list ap;
    va_start(ap, tag);
    for (int i = 0; i < 8; i++) {
        const char *k = va_arg(ap, const char *);
        if (!k) break;
        n->attrs[i][0] = k;
        n->attrs[i][1] = va_arg(ap, const char *);
    }
    va_end(ap);
    if (parent) {
        n->parent = parent;
        n->prev = parent->last;
        if (parent->last) parent->last->next = n;
        else parent->first = n;
        parent->last = n;
    }
    return n;
}

static const char *d_tag(const void *e) { return ((const struct node *)e)->tag; }
static const char *d_attr(const void *e, const char *name) {
    const struct node *n = e;
    for (int i = 0; i < 8 && n->attrs[i][0]; i++)
        if (!strcmp(n->attrs[i][0], name)) return n->attrs[i][1];
    return NULL;
}
static const void *d_parent(const void *e) { return ((const struct node *)e)->parent; }
static const void *d_prev(const void *e) { return ((const struct node *)e)->prev; }
static const void *d_next(const void *e) { return ((const struct node *)e)->next; }
static int d_children(const void *e) { return ((const struct node *)e)->first || ((const struct node *)e)->text; }
static unsigned d_state(const void *e) { return ((const struct node *)e)->state; }

static const struct css_dom dom = {d_tag, d_attr, d_parent, d_prev, d_next, d_children, d_state};

/* html > body > (the test's elements) */
static struct node *html, *body;
static struct css_engine *css;

static void setup(const char *sheet) {
    nnodes = 0;
    html = el(NULL, "html", NULL);
    el(html, "head", NULL);
    body = el(html, "body", NULL);
    css = css_new(&dom, 800, 600);
    if (sheet) css_add_sheet_text(css, sheet, strlen(sheet));
}

/* The computed style of n, computing its ancestors first */
static struct css_style style_of(struct node *n) {
    struct css_style parent, out;
    if (n->parent) {
        parent = style_of(n->parent);
        css_compute(css, n, &parent, &out);
    } else {
        css_compute(css, n, NULL, &out);
    }
    return out;
}

static int near(float a, float b) { return fabsf(a - b) < 0.02f; }

/* --- tests ---------------------------------------------------------------------- */

TEST(css_selectors_match, "LLR-UI-CSS-002") {
    setup("p { color: red }\n"
          "p.a { color: #00ff00 }\n"
          "#x { color: blue }\n"
          "div > span { color: #010203 }\n"
          "div span.deep { color: #040506 }\n"
          "h1 + p { color: #070809 }\n"
          "h2 ~ em { color: #0a0b0c }\n"
          "[data-k] { width: 11px }\n"
          "[lang|=en] { width: 12px }\n"
          "[href^='http'][href$='.org'] { width: 13px }\n"
          "[class~=b] { height: 14px }\n"
          "[title*=ell i] { height: 15px }\n"
          "li:first-child { width: 1px } li:last-child { width: 2px } li:nth-child(2n+3) { height: 3px }\n"
          "li:nth-last-child(2) { height: 4px }\n"
          "b:first-of-type { width: 5px } b:only-of-type { height: 6px }\n"
          "i:not(.skip) { width: 7px } :is(u, s).m { width: 8px } :where(q) { width: 9px }\n"
          "q { width: 10px }\n"
          "a:hover { color: #0d0e0f } :root { width: 20px }\n"
          "ol:empty { width: 21px }\n");
    struct node *p = el(body, "p", "class", "a", NULL);
    struct node *pid = el(body, "p", "id", "x", "class", "a", NULL);
    struct node *div = el(body, "div", NULL);
    struct node *span = el(div, "span", NULL);
    struct node *inner = el(div, "b", NULL);
    struct node *deep = el(inner, "span", "class", "deep", NULL);
    struct node *h1 = el(body, "h1", NULL);
    struct node *after_h1 = el(body, "p", NULL);
    (void)h1;
    struct node *h2 = el(body, "h2", NULL);
    (void)h2;
    el(body, "b", NULL);
    struct node *em = el(body, "em", "data-k", "", "lang", "en-GB", NULL);
    struct node *link = el(body, "a", "href", "https://exs.org", "class", "a b c", "title", "HELLO", NULL);
    struct node *ul = el(body, "ul", NULL);
    struct node *li[5];
    for (int i = 0; i < 5; i++) li[i] = el(ul, "li", NULL);
    struct node *i1 = el(body, "i", "class", "skip", NULL);
    struct node *i2 = el(body, "i", NULL);
    struct node *u = el(body, "u", "class", "m", NULL);
    struct node *q = el(body, "q", NULL);
    struct node *ol = el(body, "ol", NULL);

    CHECK_EQ(style_of(p).color, 0xFF00FF00);         /* class beats type */
    CHECK_EQ(style_of(pid).color, 0xFF0000FF);       /* id beats class */
    CHECK_EQ(style_of(span).color, 0xFF010203);      /* child */
    CHECK_EQ(style_of(deep).color, 0xFF040506);      /* descendant, not a child */
    CHECK_EQ(style_of(after_h1).color, 0xFF070809);  /* adjacent sibling */
    CHECK_EQ(style_of(em).color, 0xFF0A0B0C);        /* general sibling */
    CHECK(near(style_of(em).width.px, 12));          /* [lang|=en] comes after [data-k] */
    CHECK(near(style_of(link).width.px, 13));
    CHECK(near(style_of(link).height.px, 15));       /* case-insensitive [title*=ell i] after [class~=b] */
    CHECK(near(style_of(li[0]).width.px, 1));
    CHECK(near(style_of(li[4]).width.px, 2));
    CHECK_EQ(style_of(li[1]).height.kind, CSS_LEN_AUTO);
    CHECK(near(style_of(li[2]).height.px, 3));
    CHECK(near(style_of(li[3]).height.px, 4));
    CHECK(near(style_of(li[4]).height.px, 3));
    CHECK(near(style_of(inner).width.px, 5));
    CHECK(near(style_of(inner).height.px, 6));
    CHECK_EQ(style_of(i1).width.kind, CSS_LEN_AUTO);
    CHECK(near(style_of(i2).width.px, 7));
    CHECK(near(style_of(u).width.px, 8));
    CHECK(near(style_of(q).width.px, 10));           /* :where() has no specificity */
    CHECK(near(style_of(html).width.px, 20));
    CHECK(near(style_of(ol).width.px, 21));
    CHECK_EQ(style_of(link).color, 0xFF0000EE);      /* UA a:link */
    link->state = CSS_HOVER;
    CHECK_EQ(style_of(link).color, 0xFF0D0E0F);
    css_free(css);
}

TEST(css_cascade_order, "LLR-UI-CSS-003") {
    setup("p { color: red !important; width: 1px }\n"
          "#i { color: blue; width: 2px }\n"
          "p { height: 5px } p { height: 6px }\n"
          ".s { margin-left: 3px !important }\n");
    struct node *p = el(body, "p", "id", "i", "class", "s", "style", "color: green; width: 4px; margin-left: 9px", NULL);
    struct css_style s = style_of(p);
    CHECK_EQ(s.color, 0xFFFF0000);   /* !important beats the style attribute and the id */
    CHECK(near(s.width.px, 4));      /* the style attribute beats the id */
    CHECK(near(s.height.px, 6));     /* later rule wins */
    CHECK(near(s.margin[CSS_LEFT].px, 3));
    CHECK(near(s.margin[CSS_TOP].px, 16)); /* UA p margin: 1em */
    css_free(css);
}

TEST(css_inheritance, "LLR-UI-CSS-004") {
    setup("div { color: #123456; margin: 5px; font-size: 20px; border: 2px solid }\n"
          "span { margin: inherit; color: initial }\n"
          "em { font-size: 1.5em; line-height: 2; padding: 1em }\n"
          "strong { line-height: 30px; font-size: 10px }\n");
    struct node *div = el(body, "div", NULL);
    struct node *b = el(div, "b", NULL);
    struct node *span = el(div, "span", NULL);
    struct node *em = el(div, "em", NULL);
    struct node *strong = el(em, "strong", NULL);
    struct css_style d = style_of(div), bs = style_of(b), ss = style_of(span), es = style_of(em);
    CHECK_EQ(d.border[0].color, 0xFF123456);  /* currentColor */
    CHECK(near(d.border[2].width, 2));
    CHECK_EQ(bs.color, 0xFF123456);
    CHECK(near(bs.margin[0].px, 0));          /* margins aren't inherited */
    CHECK_EQ(bs.font_weight, 700);            /* UA b: bolder */
    CHECK(near(ss.margin[0].px, 5));
    CHECK_EQ(ss.color, 0xFF000000);
    CHECK(near(es.font_size, 30));
    CHECK(near(es.line_height, 60));
    CHECK(near(es.padding[0].px, 30));        /* em of its own font size */
    CHECK_EQ(es.italic, 1);
    struct css_style st = style_of(strong);
    CHECK(near(st.line_height, 30));
    struct css_style anon;
    css_inherit(&es, &anon);
    CHECK(near(anon.font_size, 30));
    CHECK(near(anon.line_height, 60));
    CHECK(near(anon.padding[0].px, 0));
    CHECK_EQ(anon.display, CSS_DISPLAY_INLINE);
    css_free(css);
}

TEST(css_lengths, "LLR-UI-CSS-005") {
    setup("html { font-size: 10px }\n"
          "div { width: calc(100% - 2rem); height: 50vh; min-width: 2.5em; max-width: none;"
          " margin: 0 auto; padding: 1pt 2% 3mm 1in; left: -4px; text-indent: 3ex }\n"
          "p { width: clamp(10px, 50px, 30px); height: max(1px, 2em); min-height: min(5px, 3px) }\n"
          "span { width: -5px; height: 12 }\n");
    struct node *div = el(body, "div", NULL);
    struct node *p = el(body, "p", NULL);
    struct node *span = el(body, "span", NULL);
    struct css_style d = style_of(div);
    CHECK(near(d.width.pct, 100));
    CHECK(near(d.width.px, -20));
    CHECK(near(exs_css_resolve(d.width, 400, 0), 380));
    CHECK(near(d.height.px, 300));
    CHECK(near(d.min_width.px, 25));
    CHECK_EQ(d.max_width.kind, CSS_LEN_NONE);
    CHECK_EQ(d.margin[CSS_RIGHT].kind, CSS_LEN_AUTO);
    CHECK(near(d.margin[CSS_TOP].px, 0));
    CHECK(near(d.padding[0].px, 4.0f / 3));
    CHECK(near(d.padding[1].pct, 2));
    CHECK(near(d.padding[2].px, 96 * 3 / 25.4f));
    CHECK(near(d.padding[3].px, 96));
    CHECK(near(d.inset[CSS_LEFT].px, -4));
    CHECK(near(d.text_indent.px, 15));
    CHECK(near(exs_css_resolve(d.margin[1], 100, -1), -1));
    struct css_style ps = style_of(p);
    CHECK(near(ps.width.px, 30));
    CHECK(near(ps.height.px, 20));
    CHECK(near(ps.min_height.px, 3));
    struct css_style s = style_of(span);
    CHECK_EQ(s.width.kind, CSS_LEN_AUTO);  /* negative width: ignored */
    CHECK_EQ(s.height.kind, CSS_LEN_AUTO); /* a number without a unit: ignored */
    css_free(css);
}

TEST(css_colors, "LLR-UI-CSS-006") {
    uint32_t c = 0;
    CHECK_EQ(exs_css_parse_color("#abc", &c), 0);
    CHECK_EQ(c, 0xFFAABBCC);
    CHECK_EQ(exs_css_parse_color("#11223380", &c), 0);
    CHECK_EQ(c, 0x80112233);
    CHECK_EQ(exs_css_parse_color("RebeccaPurple", &c), 0);
    CHECK_EQ(c, 0xFF663399);
    CHECK_EQ(exs_css_parse_color("rgb(255, 0, 10)", &c), 0);
    CHECK_EQ(c, 0xFFFF000A);
    CHECK_EQ(exs_css_parse_color("rgba(0 0 255 / 50%)", &c), 0);
    CHECK_EQ(c, 0x800000FF);
    CHECK_EQ(exs_css_parse_color("rgb(100%, 50%, 0%)", &c), 0);
    CHECK_EQ(c, 0xFFFF8000);
    CHECK_EQ(exs_css_parse_color("hsl(120, 100%, 50%)", &c), 0);
    CHECK_EQ(c, 0xFF00FF00);
    CHECK_EQ(exs_css_parse_color("hsla(0deg 100% 50% / 0.25)", &c), 0);
    CHECK_EQ(c, 0x40FF0000);
    CHECK_EQ(exs_css_parse_color("transparent", &c), 0);
    CHECK_EQ(c, 0);
    CHECK(exs_css_parse_color("#12", &c) != 0);
    CHECK(exs_css_parse_color("notacolor", &c) != 0);
    CHECK(exs_css_parse_color("rgb(1,2)", &c) != 0);
    CHECK(exs_css_parse_color("currentcolor", &c) != 0);
    CHECK(exs_css_parse_color(NULL, &c) != 0);
}

TEST(css_shorthands, "LLR-UI-CSS-005") {
    setup("div { font: italic bold 12px/1.5 \"Fira Mono\", monospace; border-top: thick dashed #f00;"
          " border-width: 1px 2px; background: url('a b.png') no-repeat #00f; list-style: square inside;"
          " flex: 2 3 10%; text-decoration: underline overline; padding: 1px 2px 3px }\n"
          "p { font: 20px Georgia; border: 4px; background: linear-gradient(to right, red, blue);"
          " flex: none; gap: 5px 6px; overflow-x: hidden; flex-flow: wrap column }\n");
    struct node *div = el(body, "div", NULL);
    struct node *p = el(body, "p", NULL);
    struct css_style d = style_of(div);
    CHECK_EQ(d.italic, 1);
    CHECK_EQ(d.font_weight, 700);
    CHECK(near(d.font_size, 12));
    CHECK(near(d.line_height, 18));
    CHECK_EQ(d.family, CSS_FAMILY_MONO);
    CHECK_STR(d.font_name, "Fira Mono");
    CHECK(near(d.border[CSS_TOP].width, 1));
    CHECK(near(d.border[CSS_RIGHT].width, 0)); /* no style there */
    CHECK_EQ(d.border[CSS_TOP].style, CSS_BORDER_DASHED);
    CHECK_EQ(d.border[CSS_TOP].color, 0xFFFF0000);
    CHECK_STR(d.background_image, "a b.png");
    CHECK_EQ(d.bg_repeat, CSS_NO_REPEAT);
    CHECK_EQ(d.background_color, 0xFF0000FF);
    CHECK_EQ(d.list_style, CSS_LIST_SQUARE);
    CHECK_EQ(d.list_position, CSS_LIST_INSIDE);
    CHECK(near(d.flex_grow, 2));
    CHECK(near(d.flex_shrink, 3));
    CHECK(near(d.flex_basis.pct, 10));
    CHECK_EQ(d.decoration, CSS_UNDERLINE | CSS_OVERLINE);
    CHECK(near(d.padding[CSS_LEFT].px, 2));
    CHECK(near(d.padding[CSS_BOTTOM].px, 3));
    struct css_style s = style_of(p);
    CHECK_EQ(s.family, CSS_FAMILY_SERIF);
    CHECK_EQ(s.font_weight, 400);
    CHECK(near(s.border[0].width, 0)); /* style none */
    CHECK_EQ(s.background_color, 0xFFFF0000);
    CHECK(near(s.flex_grow, 0));
    CHECK(near(s.flex_shrink, 0));
    CHECK(near(s.row_gap, 5));
    CHECK(near(s.column_gap, 6));
    CHECK_EQ(s.overflow, CSS_OVERFLOW_HIDDEN);
    CHECK_EQ(s.flex_direction, CSS_FLEX_COLUMN);
    CHECK_EQ(s.flex_wrap, CSS_WRAP);
    css_free(css);
}

TEST(css_user_agent_sheet, "LLR-UI-CSS-007") {
    setup(NULL);
    struct node *h1 = el(body, "h1", NULL);
    struct node *a = el(h1, "a", "href", "/", NULL);
    struct node *pre = el(body, "pre", NULL);
    struct node *ul = el(body, "ul", NULL);
    struct node *li = el(ul, "li", NULL);
    struct node *ul2 = el(li, "ul", NULL);
    struct node *td_table = el(body, "table", "bgcolor", "#ff0000", "border", "1", "cellpadding", "4", NULL);
    struct node *tr = el(td_table, "tr", NULL);
    struct node *td = el(tr, "td", "width", "50%", "align", "right", NULL);
    struct node *font = el(body, "font", "color", "blue", "size", "5", NULL);
    struct node *img = el(body, "img", "width", "120", "align", "left", NULL);
    CHECK_EQ(style_of(html).display, CSS_DISPLAY_BLOCK);
    CHECK_EQ(style_of(nodes + 1).display, CSS_DISPLAY_NONE); /* head */
    CHECK(near(style_of(body).margin[0].px, 8));
    struct css_style h = style_of(h1);
    CHECK_EQ(h.display, CSS_DISPLAY_BLOCK);
    CHECK(near(h.font_size, 32));
    CHECK_EQ(h.font_weight, 700);
    CHECK(near(h.margin[0].px, 32 * 0.67f));
    struct css_style as = style_of(a);
    CHECK_EQ(as.color, 0xFF0000EE);
    CHECK_EQ(as.decorations, CSS_UNDERLINE);
    CHECK_EQ(as.cursor, CSS_CURSOR_POINTER);
    CHECK_EQ(style_of(pre).white_space, CSS_WS_PRE);
    CHECK_EQ(style_of(pre).family, CSS_FAMILY_MONO);
    CHECK_EQ(style_of(li).display, CSS_DISPLAY_LIST_ITEM);
    CHECK_EQ(style_of(li).list_style, CSS_LIST_DISC);
    CHECK_EQ(style_of(ul2).list_style, CSS_LIST_CIRCLE);
    CHECK(near(style_of(ul2).margin[0].px, 0));
    struct css_style t = style_of(td_table);
    CHECK_EQ(t.display, CSS_DISPLAY_TABLE);
    CHECK_EQ(t.background_color, 0xFFFF0000);
    CHECK(near(t.border[0].width, 1));
    struct css_style c = style_of(td);
    CHECK_EQ(c.display, CSS_DISPLAY_TABLE_CELL);
    CHECK(near(c.width.pct, 50));
    CHECK_EQ(c.text_align, CSS_ALIGN_RIGHT);
    CHECK(near(c.padding[0].px, 4));
    CHECK(near(c.border[0].width, 1));
    struct css_style f = style_of(font);
    CHECK_EQ(f.color, 0xFF0000FF);
    CHECK(near(f.font_size, 24));
    struct css_style im = style_of(img);
    CHECK(near(im.width.px, 120));
    CHECK_EQ(im.float_, CSS_FLOAT_LEFT);
    CHECK_EQ(im.display, CSS_DISPLAY_BLOCK); /* floats are blockified */
    css_free(css);
}

TEST(css_media_queries, "LLR-UI-CSS-008") {
    setup("p { width: 1px }\n"
          "@media screen and (min-width: 700px) { p { width: 2px } }\n"
          "@media (max-width: 500px), print { p { height: 3px } }\n"
          "@media print { p { color: red } }\n"
          "@media not print { em { width: 4px } }\n"
          "@media (prefers-color-scheme: dark) { em { color: white } }\n"
          "@supports (display: grid) { b { width: 5px } }\n"
          "@font-face { font-family: X; src: url(x.woff) }\n"
          "@keyframes spin { from { width: 99px } to { width: 98px } }\n"
          "@import url(other.css);\n"
          "i { width: 6px }\n");
    struct node *p = el(body, "p", NULL);
    struct node *em = el(body, "em", NULL);
    struct node *b = el(body, "b", NULL);
    struct node *i = el(body, "i", NULL);
    CHECK(near(style_of(p).width.px, 2));
    CHECK_EQ(style_of(p).height.kind, CSS_LEN_AUTO);
    CHECK_EQ(style_of(p).color, 0xFF000000);
    CHECK(near(style_of(em).width.px, 4));
    CHECK_EQ(style_of(em).color, 0xFF000000);
    CHECK(near(style_of(b).width.px, 5));
    CHECK(near(style_of(i).width.px, 6));
    exs_css_set_viewport(css, 400, 600);
    CHECK(near(style_of(p).width.px, 1));
    CHECK(near(style_of(p).height.px, 3));
    css_free(css);
}

TEST(css_custom_properties, "LLR-UI-CSS-009") {
    setup(":root { --main: #336699; --pad: 4px; --both: var(--pad) var(--pad) }\n"
          "div { color: var(--main); padding: var(--both); margin-top: var(--missing, 7px) }\n"
          "span { --main: red; color: var(--main) }\n"
          "em { width: var(--nothing) }\n");
    struct node *div = el(body, "div", NULL);
    struct node *span = el(div, "span", NULL);
    struct node *em = el(div, "em", NULL);
    struct css_style d = style_of(div);
    CHECK_EQ(d.color, 0xFF336699);
    CHECK(near(d.padding[CSS_LEFT].px, 4));
    CHECK(near(d.margin[CSS_TOP].px, 7));
    CHECK_EQ(style_of(span).color, 0xFFFF0000);
    CHECK_EQ(style_of(em).color, 0xFF336699);
    CHECK_EQ(style_of(em).width.kind, CSS_LEN_AUTO);
    exs_css_clear_computed(css);
    css_free(css);
}

TEST(css_pseudo_elements, "LLR-UI-CSS-010") {
    setup("p::before { content: \"[\" attr(data-n) \"] \"; color: red }\n"
          "p:after { content: '\\2014 end' }\n"
          "div::before { content: none }\n");
    struct node *p = el(body, "p", "data-n", "7", NULL);
    struct node *div = el(body, "div", NULL);
    struct node *q = el(body, "q", NULL);
    struct css_style ps = style_of(p), out;
    CHECK_EQ(exs_css_compute_pseudo(css, p, &ps, CSS_BEFORE, &out), 1);
    CHECK_STR(out.content, "[7] ");
    CHECK_EQ(out.color, 0xFFFF0000);
    CHECK_EQ(out.display, CSS_DISPLAY_INLINE);
    CHECK_EQ(exs_css_compute_pseudo(css, p, &ps, CSS_AFTER, &out), 1);
    CHECK_STR(out.content, "\xE2\x80\x94" "end");
    struct css_style ds = style_of(div);
    CHECK_EQ(exs_css_compute_pseudo(css, div, &ds, CSS_BEFORE, &out), 0);
    CHECK_EQ(exs_css_compute_pseudo(css, div, &ds, CSS_AFTER, &out), 0);
    struct css_style qs = style_of(q);
    CHECK_EQ(exs_css_compute_pseudo(css, q, &qs, CSS_BEFORE, &out), 1);
    CHECK_STR(out.content, "\"");
    CHECK(style_of(p).content == NULL);
    css_free(css);
}

TEST(css_bad_input, "LLR-UI-CSS-001") {
    /* broken rules are skipped and the parser carries on */
    setup("/* comment } */ p { color: red; width: banana; height: 3px; : x; foo: bar }\n"
          "p..x, div { color: blue }\n"         /* bad selector: the whole rule goes */
          "em { color: #00f\n"                  /* unclosed */
          "}}} ;; b { width: 4px } "
          "i { width: 5px; content: 'unterminated }\n }\n"
          "u { color: green !important; color: blue }\n"
          "s { width: 1px !imp }\n"
          "q:nth-child(foo) { width: 6px } q { height: calc(1px + ) } q::marker { width: 7px }\n"
          "<!-- small { width: 8px } -->");
    struct node *p = el(body, "p", NULL);
    struct node *div = el(body, "div", NULL);
    struct node *em = el(body, "em", NULL);
    struct node *b = el(body, "b", NULL);
    struct node *u = el(body, "u", NULL);
    struct node *i = el(body, "i", NULL);
    struct node *s = el(body, "s", NULL);
    struct node *q = el(body, "q", NULL);
    struct node *small = el(body, "small", NULL);
    struct css_style ps = style_of(p);
    CHECK_EQ(ps.color, 0xFFFF0000);
    CHECK_EQ(ps.width.kind, CSS_LEN_AUTO);
    CHECK(near(ps.height.px, 3));
    CHECK_EQ(style_of(div).color, 0xFF000000);
    CHECK_EQ(style_of(em).color, 0xFF0000FF);
    CHECK(near(style_of(b).width.px, 4));
    CHECK_EQ(style_of(u).color, 0xFF008000);
    CHECK(near(style_of(i).width.px, 5)); /* the bad string ends the line, not the rule */
    CHECK(style_of(i).content == NULL);
    CHECK_EQ(style_of(s).width.kind, CSS_LEN_AUTO);
    CHECK_EQ(style_of(q).width.kind, CSS_LEN_AUTO);
    CHECK_EQ(style_of(q).height.kind, CSS_LEN_AUTO);
    CHECK(near(style_of(small).width.px, 8));
    /* garbage and empty input */
    static const char junk[] = "{{{{ ((( [[[ \"\\ @media { @ ; } ::: #. ,,, > + ~ \x01\xff";
    CHECK(css_add_sheet_text(css, junk, sizeof junk - 1) >= 0);
    CHECK_EQ(css_add_sheet_text(css, "", 0), 0);
    CHECK(near(style_of(b).width.px, 4));
    CHECK(css_new(&(struct css_dom){0}, 1, 1) == NULL);
    css_free(css);
    css_free(NULL);
}

TEST(css_display_fixups, "LLR-UI-CSS-004") {
    setup("span { position: absolute; float: left } em { float: right; display: inline-table }"
          " b { display: none; border: 3px solid red } i { text-decoration: line-through }"
          " i b { display: inline-block }");
    struct node *span = el(body, "span", NULL);
    struct node *em = el(body, "em", NULL);
    struct node *i = el(body, "i", NULL);
    struct node *ib = el(i, "b", NULL);
    struct node *iu = el(i, "u", NULL);
    struct css_style s = style_of(span);
    CHECK_EQ(s.display, CSS_DISPLAY_BLOCK);
    CHECK_EQ(s.float_, CSS_FLOAT_NONE);
    CHECK_EQ(style_of(em).display, CSS_DISPLAY_TABLE);
    CHECK_EQ(style_of(ib).decorations, 0);
    CHECK_EQ(style_of(iu).decorations, CSS_LINE_THROUGH | CSS_UNDERLINE);
    css_free(css);
}
