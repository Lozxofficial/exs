// The document tree: making, linking, walking and freeing nodes.
#include <stdlib.h>
#include <string.h>
#include "exs_css.h"
#include "html_internal.h"

char *html_strndup(const char *s, size_t n) {
    char *d = malloc(n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

char *html_strdup(const char *s) { return html_strndup(s, strlen(s)); }

html_node *html_node_new(enum html_node_type type) {
    html_node *n = calloc(1, sizeof(*n));
    n->type = type;
    return n;
}

void html_append(html_node *parent, html_node *child) {
    child->parent = parent;
    child->next = 0;
    child->prev = parent->last_child;
    if (parent->last_child) parent->last_child->next = child;
    else parent->first_child = child;
    parent->last_child = child;
}

void html_insert_before(html_node *parent, html_node *child, html_node *ref) {
    if (!ref) {
        html_append(parent, child);
        return;
    }
    child->parent = parent;
    child->next = ref;
    child->prev = ref->prev;
    if (ref->prev) ref->prev->next = child;
    else parent->first_child = child;
    ref->prev = child;
}

void html_remove(html_node *n) {
    html_node *p = n->parent;
    if (!p) return;
    if (n->prev) n->prev->next = n->next;
    else p->first_child = n->next;
    if (n->next) n->next->prev = n->prev;
    else p->last_child = n->prev;
    n->parent = n->prev = n->next = 0;
}

void html_node_free(html_node *n) {
    // iterative over siblings, recursive over depth (the parser caps depth)
    html_node *c = n->first_child;
    while (c) {
        html_node *next = c->next;
        html_node_free(c);
        c = next;
    }
    for (int i = 0; i < n->nattrs; i++) {
        free(n->attrs[i].name);
        free(n->attrs[i].value);
    }
    free(n->attrs);
    free(n->tag);
    free(n->text);
    free(n->style);
    free(n);
}

void html_free(html_document *doc) {
    if (!doc) return;
    if (doc->css) css_free(doc->css);
    html_node_free(doc->root);
    free(doc->title);
    free(doc->base);
    free(doc);
}

int html_is_void(const char *tag) {
    static const char *const v[] = {"area", "base", "br", "col", "embed", "hr", "img", "input", "keygen",
                                    "link", "meta", "param", "source", "track", "wbr", 0};
    for (int i = 0; v[i]; i++)
        if (!strcmp(tag, v[i])) return 1;
    return 0;
}

const char *html_attr_get(const html_node *n, const char *name) {
    if (!n || n->type != HTML_ELEMENT) return 0;
    for (int i = 0; i < n->nattrs; i++)
        if (!strcmp(n->attrs[i].name, name)) return n->attrs[i].value;
    return 0;
}

int html_has_class(const html_node *n, const char *cls) {
    const char *c = html_attr_get(n, "class");
    size_t len = strlen(cls);
    if (!c || !len) return 0;
    while (*c) {
        while (*c == ' ' || *c == '\t' || *c == '\n' || *c == '\r' || *c == '\f') c++;
        const char *s = c;
        while (*c && *c != ' ' && *c != '\t' && *c != '\n' && *c != '\r' && *c != '\f') c++;
        if ((size_t)(c - s) == len && !memcmp(s, cls, len)) return 1;
    }
    return 0;
}

html_node *html_next(html_node *n, const html_node *top) {
    if (n->first_child) return n->first_child;
    while (n && n != top) {
        if (n->next) return n->next;
        n = n->parent;
    }
    return 0;
}

html_node *html_find(html_node *top, const char *tag) {
    for (html_node *n = top; n; n = html_next(n, top))
        if (n->type == HTML_ELEMENT && !strcmp(n->tag, tag)) return n;
    return 0;
}

static void collect_text(const html_node *n, char **buf, size_t *len, size_t *cap) {
    for (const html_node *c = n->first_child; c; c = c->next) {
        if (c->type == HTML_TEXT) {
            size_t k = strlen(c->text);
            if (*len + k + 1 > *cap) {
                *cap = (*len + k + 1) * 2;
                *buf = realloc(*buf, *cap);
            }
            memcpy(*buf + *len, c->text, k);
            *len += k;
        } else if (c->type == HTML_ELEMENT) {
            collect_text(c, buf, len, cap);
        }
    }
}

char *html_text_content(const html_node *n) {
    size_t len = 0, cap = 64;
    char *buf = malloc(cap);
    collect_text(n, &buf, &len, &cap);
    buf[len] = 0;
    return buf;
}
