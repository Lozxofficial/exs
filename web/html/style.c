// Styling the document tree with the CSS engine (ui/include/exs_css.h): the
// engine sees the tree through css_dom callbacks, reads the page's style
// sheets, and computes a style for every element; text nodes inherit theirs.
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "exs_css.h"
#include "html_internal.h"

static const char *dom_tag(const void *el) { return ((const html_node *)el)->tag; }

static const char *dom_attr(const void *el, const char *name) { return html_attr_get(el, name); }

static const void *dom_parent(const void *el) {
    const html_node *p = ((const html_node *)el)->parent;
    return p && p->type == HTML_ELEMENT ? p : 0;
}

static const void *dom_prev(const void *el) {
    for (const html_node *n = ((const html_node *)el)->prev; n; n = n->prev)
        if (n->type == HTML_ELEMENT) return n;
    return 0;
}

static const void *dom_next(const void *el) {
    for (const html_node *n = ((const html_node *)el)->next; n; n = n->next)
        if (n->type == HTML_ELEMENT) return n;
    return 0;
}

static int dom_has_children(const void *el) {
    for (const html_node *n = ((const html_node *)el)->first_child; n; n = n->next) {
        if (n->type == HTML_ELEMENT) return 1;
        if (n->type == HTML_TEXT)
            for (const char *c = n->text; *c; c++)
                if (*c != ' ' && *c != '\n' && *c != '\t' && *c != '\r' && *c != '\f') return 1;
    }
    return 0;
}

static unsigned dom_state(const void *el) { return ((const html_node *)el)->state; }

static const struct css_dom dom = {dom_tag, dom_attr, dom_parent, dom_prev, dom_next, dom_has_children, dom_state};

// whether a media attribute applies to a screen ("screen", "all", "screen and ...")
static int media_ok(const char *m) {
    if (!m || !*m) return 1;
    return strstr(m, "screen") || strstr(m, "all") || !strstr(m, "print");
}

static int has_word(const char *list, const char *word) {
    size_t k = strlen(word);
    for (const char *p = list; p && *p;) {
        while (*p == ' ' || *p == '\t' || *p == '\n') p++;
        const char *s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n') p++;
        if ((size_t)(p - s) == k && !strncasecmp(s, word, k)) return 1;
    }
    return 0;
}

static void read_sheets(html_document *doc, html_fetch_fn fetch, void *data) {
    for (html_node *n = doc->root; n; n = html_next(n, doc->root)) {
        if (n->type != HTML_ELEMENT) continue;
        if (!strcmp(n->tag, "style") && media_ok(html_attr_get(n, "media"))) {
            char *text = html_text_content(n);
            css_add_sheet_text(doc->css, text, strlen(text));
            free(text);
        } else if (!strcmp(n->tag, "link") && fetch && has_word(html_attr_get(n, "rel"), "stylesheet") &&
                   html_attr_get(n, "href") && media_ok(html_attr_get(n, "media"))) {
            size_t len = 0;
            char *text = fetch(html_attr_get(n, "href"), &len, data);
            if (text) {
                css_add_sheet_text(doc->css, text, len);
                free(text);
            }
        }
    }
}

static void style_tree(html_document *doc, html_node *n, const struct css_style *parent) {
    for (html_node *c = n->first_child; c; c = c->next) {
        if (c->type == HTML_COMMENT) continue;
        if (!c->style) c->style = malloc(sizeof(struct css_style));
        if (c->type == HTML_TEXT) {
            css_inherit(parent, c->style);
            continue;
        }
        css_compute(doc->css, c, parent, c->style);
        style_tree(doc, c, c->style);
    }
}

void html_style_document(html_document *doc, int w, int h, html_fetch_fn fetch, void *data) {
    if (!doc->css) {
        doc->css = css_new(&dom, w, h);
        read_sheets(doc, fetch, data);
    } else {
        css_set_viewport(doc->css, w, h);
        css_clear_computed(doc->css);
    }
    html_node *root = doc->html;
    if (!root->style) root->style = malloc(sizeof(struct css_style));
    css_compute(doc->css, root, 0, root->style);
    style_tree(doc, root, root->style);
}
