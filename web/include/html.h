// html.h: the HTML document tree for exs's page viewer (web/html).
//
// html_parse() turns HTML text into a tree of html_node, the way browsers do
// it (HTML5 tree construction, simplified): implied <html>/<head>/<body>,
// optional end tags (</p>, </li>, </td>...), void elements, raw text in
// <script>/<style>/<textarea>/<title>, entities (&amp; &#169; &eacute;...).
// It never fails: any input gives a tree with html > head + body.
//
// Every element gets a computed style (node->style) from html_style_document(),
// which runs the CSS engine (ui/include/exs_css.h): its built-in user-agent
// sheet, then the page's <style>, <link rel=stylesheet> and style="" rules.
// Text nodes get their parent's inherited properties.
#pragma once
#include <stddef.h>

struct css_style;
struct css_engine;

#ifdef __cplusplus
extern "C" {
#endif

enum html_node_type { HTML_DOCUMENT, HTML_ELEMENT, HTML_TEXT, HTML_COMMENT };

typedef struct html_attr {
    char *name;  // lower case
    char *value; // entities decoded; "" for an attribute with no value
} html_attr;

typedef struct html_node html_node;
struct html_node {
    enum html_node_type type;
    char *tag;   // elements: the lower-case tag name ("p", "div"); else 0
    char *text;  // text and comments: the text, entities decoded; else 0
    html_attr *attrs;
    int nattrs;
    html_node *parent, *first_child, *last_child, *prev, *next;
    struct css_style *style; // computed style (html_style_document), or 0
    unsigned state;          // CSS_HOVER, CSS_ACTIVE, CSS_FOCUS, CSS_VISITED (exs_css.h)
};

typedef struct html_document {
    html_node *root;   // HTML_DOCUMENT; its child is <html>
    html_node *html, *head, *body;
    char *title;       // text of <title>, or 0
    char *base;        // the URL or directory relative links are resolved against
    struct css_engine *css; // made by html_style_document
} html_document;

html_document *html_parse(const char *text, size_t len);
void html_free(html_document *doc);

// The value of an attribute (name in lower case), or 0 if there is none.
const char *html_attr_get(const html_node *n, const char *name);
// Whether the element's class attribute holds this class.
int html_has_class(const html_node *n, const char *cls);
// Tree walking: the next node in document order, staying under top.
html_node *html_next(html_node *n, const html_node *top);
// The first element under top with this tag, or 0.
html_node *html_find(html_node *top, const char *tag);
// All the text under n, concatenated (malloc'd).
char *html_text_content(const html_node *n);

// Loads a stylesheet named by <link rel=stylesheet href=...>: returns its text
// (malloc'd, length in *len) or 0. The viewer supplies this (files, http).
typedef char *(*html_fetch_fn)(const char *url, size_t *len, void *data);

// Computes node->style for the whole document at a viewport of w x h pixels.
// Call again after the tree, the viewport or an element's state changes.
void html_style_document(html_document *doc, int w, int h, html_fetch_fn fetch, void *data);

#ifdef __cplusplus
}
#endif
