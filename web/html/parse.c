// The HTML parser: a tokenizer and a tree builder that follow the HTML5
// algorithm in the ways that matter for real pages, without its full set of
// insertion modes.
//
//  - <html>, <head> and <body> are made when missing; head elements (title,
//    meta, link, style, script, base) before any content go into head.
//  - Void elements (br, img, input...) never have children; "/>" is ignored
//    on other elements, as browsers do.
//  - Optional end tags: a block such as <div> or <ul> closes an open <p>; <li>
//    closes the previous <li>, <dt>/<dd> each other, <option> the previous
//    option, <tr> the open row, <td>/<th> the open cell, and so on.
//  - Tables: rows directly in <table> get a <tbody>, cells outside a row get
//    a <tr>.
//  - An end tag closes the nearest open element with its name (and what was
//    opened inside it); end tags with nothing to close are ignored.
//  - <script>, <style>, <xmp>, <iframe>, <noembed>, <noframes> are raw text;
//    <title> and <textarea> are text with entities; <plaintext> takes the rest.
//  - Comments, <!DOCTYPE>, <?...?> and <![CDATA[...]]> are skipped
//    (comments are kept as HTML_COMMENT nodes).
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "html_internal.h"

#define MAX_DEPTH 256 // deeper elements go to the deepest open one

struct parser {
    const char *s;
    size_t n, i;
    html_document *doc;
    html_node *stack[MAX_DEPTH];
    int depth;          // stack[0] is <html>
    int in_body;        // content has started: no more head elements in head
    int frameset_seen;
};

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

static int tag_in(const char *tag, const char *const *list) {
    for (int i = 0; list[i]; i++)
        if (!strcmp(tag, list[i])) return 1;
    return 0;
}

static const char *const head_tags[] = {"title", "meta", "link", "style", "script", "base", "noscript", "template", 0};

// elements that close an open <p>
static const char *const closes_p[] = {
    "address", "article", "aside", "blockquote", "center", "details", "dialog", "dir", "div", "dl",
    "fieldset", "figcaption", "figure", "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "header",
    "hgroup", "hr", "main", "menu", "nav", "ol", "p", "pre", "listing", "section", "summary", "table",
    "ul", "li", "dd", "dt", "plaintext", "xmp", 0};

static const char *const table_parts[] = {"table", "tbody", "thead", "tfoot", "tr", 0};
static const char *const html_only[] = {"html", 0};
static const char *const table_scope[] = {"table", "html", 0};
static const char *const button_scope[] = {"html", "table", "td", "th", "button", 0};
static const char *const list_scope[] = {"ul", "ol", "menu", "table", "html", 0};
static const char *const dl_scope[] = {"dl", "table", "html", 0};
static const char *const select_scope[] = {"select", "html", 0};

static const char *const headings[] = {"h1", "h2", "h3", "h4", "h5", "h6", 0};

// elements whose scope a search for an open element does not cross
static const char *const scope_stops[] = {"html", "table", "td", "th", "caption", "marquee", "object",
                                          "applet", "template", 0};

static html_node *current(struct parser *p) { return p->stack[p->depth - 1]; }

static void push(struct parser *p, html_node *n) {
    if (p->depth < MAX_DEPTH) p->stack[p->depth++] = n;
}

// index of the nearest open element named tag, searching down to a scope
// boundary (stops, or scope_stops when 0); -1 if none
static int find_open(struct parser *p, const char *tag, const char *const *stops) {
    if (!stops) stops = scope_stops;
    for (int i = p->depth - 1; i > 0; i--) {
        if (!strcmp(p->stack[i]->tag, tag)) return i;
        if (tag_in(p->stack[i]->tag, stops)) return -1;
    }
    return -1;
}

static void pop_to(struct parser *p, int index) {
    if (index > 0) p->depth = index; // stack[index] and above are closed
}

static void close_if_open(struct parser *p, const char *tag, const char *const *stops) {
    int i = find_open(p, tag, stops);
    if (i > 0) pop_to(p, i);
}

static void start_body(struct parser *p) {
    if (p->in_body) return;
    p->in_body = 1;
    // leave head (and anything left open in it)
    while (p->depth > 1) p->depth--;
    push(p, p->doc->body);
}

static void insert(struct parser *p, html_node *n) { html_append(current(p), n); }

static void add_text(struct parser *p, const char *text, size_t len) {
    if (!len) return;
    if (!p->in_body) {
        // whitespace between head elements stays in head; other text starts the body
        size_t k = 0;
        while (k < len && is_space(text[k])) k++;
        if (k == len) return;
        text += k;
        len -= k;
        start_body(p);
    }
    html_node *cur = current(p);
    // text directly inside table structure is moved before the table (foster parenting)
    if (tag_in(cur->tag, table_parts)) {
        size_t k = 0;
        while (k < len && is_space(text[k])) k++;
        if (k == len) return; // whitespace in tables is dropped
        int t = find_open(p, "table", html_only);
        if (t > 0) {
            html_node *table = p->stack[t];
            html_node *tn = html_node_new(HTML_TEXT);
            tn->text = html_decode(text, len);
            html_insert_before(table->parent, tn, table);
            return;
        }
    }
    // join with the previous text node
    if (cur->last_child && cur->last_child->type == HTML_TEXT) {
        char *more = html_decode(text, len);
        html_node *t = cur->last_child;
        size_t a = strlen(t->text), b = strlen(more);
        t->text = realloc(t->text, a + b + 1);
        memcpy(t->text + a, more, b + 1);
        free(more);
        return;
    }
    html_node *t = html_node_new(HTML_TEXT);
    t->text = html_decode(text, len);
    insert(p, t);
}

static void add_raw_text(html_node *el, const char *text, size_t len, int decode) {
    if (!len) return;
    html_node *t = html_node_new(HTML_TEXT);
    t->text = decode ? html_decode(text, len) : html_strndup(text, len);
    html_append(el, t);
}

// --- start tags -----------------------------------------------------------------------

static void ensure_table_context(struct parser *p, const char *tag) {
    // cells and rows outside the right parent get one made for them
    if (!strcmp(tag, "td") || !strcmp(tag, "th")) {
        close_if_open(p, "td", table_scope);
        close_if_open(p, "th", table_scope);
        const char *ct = current(p)->tag;
        if (!strcmp(ct, "table") || !strcmp(ct, "tbody") || !strcmp(ct, "thead") || !strcmp(ct, "tfoot")) {
            if (!strcmp(ct, "table")) {
                html_node *tb = html_node_new(HTML_ELEMENT);
                tb->tag = html_strdup("tbody");
                insert(p, tb);
                push(p, tb);
            }
            html_node *tr = html_node_new(HTML_ELEMENT);
            tr->tag = html_strdup("tr");
            insert(p, tr);
            push(p, tr);
        }
    } else if (!strcmp(tag, "tr")) {
        close_if_open(p, "tr", table_scope);
        if (!strcmp(current(p)->tag, "table")) {
            html_node *tb = html_node_new(HTML_ELEMENT);
            tb->tag = html_strdup("tbody");
            insert(p, tb);
            push(p, tb);
        }
    } else if (!strcmp(tag, "tbody") || !strcmp(tag, "thead") || !strcmp(tag, "tfoot")) {
        int t = find_open(p, "table", html_only);
        if (t > 0) pop_to(p, t + 1);
    } else if (!strcmp(tag, "caption") || !strcmp(tag, "colgroup")) {
        int t = find_open(p, "table", html_only);
        if (t > 0) pop_to(p, t + 1);
    }
}

static void implied_end_tags(struct parser *p, const char *tag) {
    if (tag_in(tag, closes_p)) close_if_open(p, "p", button_scope);
    if (tag_in(tag, headings)) {
        const char *ct = current(p)->tag;
        if (tag_in(ct, headings)) p->depth--;
    }
    if (!strcmp(tag, "li")) close_if_open(p, "li", list_scope);
    if (!strcmp(tag, "dt") || !strcmp(tag, "dd")) {
        close_if_open(p, "dt", dl_scope);
        close_if_open(p, "dd", dl_scope);
    }
    if (!strcmp(tag, "option")) close_if_open(p, "option", select_scope);
    if (!strcmp(tag, "optgroup")) {
        close_if_open(p, "option", select_scope);
        close_if_open(p, "optgroup", select_scope);
    }
    if (!strcmp(tag, "a")) close_if_open(p, "a", 0); // links don't nest
    if (!strcmp(tag, "button")) close_if_open(p, "button", 0);
    if (!strcmp(tag, "form")) close_if_open(p, "form", 0);
    if (!strcmp(tag, "table")) close_if_open(p, "p", 0);
    if (!strcmp(tag, "tr") || !strcmp(tag, "td") || !strcmp(tag, "th") || !strcmp(tag, "tbody") ||
        !strcmp(tag, "thead") || !strcmp(tag, "tfoot") || !strcmp(tag, "caption") || !strcmp(tag, "colgroup"))
        ensure_table_context(p, tag);
}

// returns the element, which the caller pushes unless it is void
static html_node *start_tag(struct parser *p, html_node *el) {
    const char *tag = el->tag;
    if (!strcmp(tag, "html")) {
        // attributes on a later <html> go to the real one
        for (int i = 0; i < el->nattrs; i++) {
            if (!html_attr_get(p->doc->html, el->attrs[i].name)) {
                html_node *h = p->doc->html;
                h->attrs = realloc(h->attrs, sizeof(html_attr) * (size_t)(h->nattrs + 1));
                h->attrs[h->nattrs++] = el->attrs[i];
                el->attrs[i].name = el->attrs[i].value = 0;
            }
        }
        html_node_free(el);
        return 0;
    }
    if (!strcmp(tag, "head")) {
        html_node_free(el);
        return 0;
    }
    if (!strcmp(tag, "body")) {
        html_node *b = p->doc->body;
        for (int i = 0; i < el->nattrs; i++) {
            if (!html_attr_get(b, el->attrs[i].name)) {
                b->attrs = realloc(b->attrs, sizeof(html_attr) * (size_t)(b->nattrs + 1));
                b->attrs[b->nattrs++] = el->attrs[i];
                el->attrs[i].name = el->attrs[i].value = 0;
            }
        }
        html_node_free(el);
        start_body(p);
        return 0;
    }
    if (!p->in_body && tag_in(tag, head_tags)) {
        html_append(p->doc->head, el);
        return el;
    }
    start_body(p);
    implied_end_tags(p, tag);
    insert(p, el);
    return el;
}

// --- end tags ---------------------------------------------------------------------------

static void end_tag(struct parser *p, const char *tag) {
    if (!strcmp(tag, "html") || !strcmp(tag, "body") || !strcmp(tag, "head")) {
        if (!strcmp(tag, "head")) start_body(p);
        return; // the tree stays open: content after </body> still goes in body
    }
    if (!p->in_body) {
        if (tag_in(tag, head_tags)) return;
        if (!strcmp(tag, "br")) start_body(p);
        else return;
    }
    if (!strcmp(tag, "br")) { // </br> is a <br>
        html_node *br = html_node_new(HTML_ELEMENT);
        br->tag = html_strdup("br");
        insert(p, br);
        return;
    }
    if (!strcmp(tag, "p") && find_open(p, "p", button_scope) < 0) {
        // </p> with no open p makes an empty one
        html_node *e = html_node_new(HTML_ELEMENT);
        e->tag = html_strdup("p");
        insert(p, e);
        return;
    }
    if (tag_in(tag, headings)) {
        // any open heading closes on any heading end tag
        for (int i = p->depth - 1; i > 0; i--) {
            if (tag_in(p->stack[i]->tag, headings)) {
                pop_to(p, i);
                return;
            }
            if (tag_in(p->stack[i]->tag, scope_stops)) break;
        }
        return;
    }
    const char *const *stops = 0;
    if (!strcmp(tag, "table")) stops = html_only;
    int i = find_open(p, tag, stops);
    if (i > 0) pop_to(p, i);
}

// --- the tokenizer ------------------------------------------------------------------------

static int starts_ci(const char *s, size_t n, const char *word) {
    size_t k = strlen(word);
    if (n < k) return 0;
    for (size_t i = 0; i < k; i++)
        if (tolower((unsigned char)s[i]) != word[i]) return 0;
    return 1;
}

// finds "</tag" (any case) followed by a space, '/' or '>' from i; returns n if none
static size_t find_end_tag(const char *s, size_t n, size_t i, const char *tag) {
    size_t k = strlen(tag);
    for (; i + 2 + k <= n; i++) {
        if (s[i] == '<' && s[i + 1] == '/' && starts_ci(s + i + 2, n - i - 2, tag)) {
            size_t j = i + 2 + k;
            if (j >= n || is_space(s[j]) || s[j] == '/' || s[j] == '>') return i;
        }
    }
    return n;
}

static void skip_to(struct parser *p, const char *end) {
    const char *f = 0;
    size_t k = strlen(end);
    for (size_t i = p->i; i + k <= p->n; i++)
        if (!memcmp(p->s + i, end, k)) {
            f = p->s + i;
            break;
        }
    p->i = f ? (size_t)(f - p->s) + k : p->n;
}

static void comment(struct parser *p) {
    // p->i is just after "<!--"
    size_t start = p->i;
    const char *s = p->s;
    size_t i = start, end = p->n;
    // "<!-->" and "<!--->" are empty comments
    if (i < p->n && s[i] == '>') {
        p->i = i + 1;
        return;
    }
    if (i + 1 < p->n && s[i] == '-' && s[i + 1] == '>') {
        p->i = i + 2;
        return;
    }
    for (; i + 2 < p->n; i++) {
        if (s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '>') {
            end = i;
            break;
        }
        if (s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '!' && i + 3 < p->n && s[i + 3] == '>') {
            end = i;
            break;
        }
    }
    html_node *c = html_node_new(HTML_COMMENT);
    c->text = html_strndup(s + start, end - start);
    if (p->in_body) insert(p, c);
    else html_append(current(p), c);
    if (end == p->n) p->i = p->n;
    else p->i = end + (s[end + 2] == '!' ? 4 : 3);
}

static void add_attr(html_node *el, char *name, char *value) {
    // the first of two attributes with the same name wins
    for (int i = 0; i < el->nattrs; i++)
        if (!strcmp(el->attrs[i].name, name)) {
            free(name);
            free(value);
            return;
        }
    el->attrs = realloc(el->attrs, sizeof(html_attr) * (size_t)(el->nattrs + 1));
    el->attrs[el->nattrs].name = name;
    el->attrs[el->nattrs].value = value;
    el->nattrs++;
}

// reads a tag after '<' (start) or "</" (end); returns 0 if it is not a tag
static int read_tag(struct parser *p, int end) {
    const char *s = p->s;
    size_t i = p->i;
    size_t start = i;
    while (i < p->n && !is_space(s[i]) && s[i] != '/' && s[i] != '>') i++;
    size_t name_len = i - start;
    char *name = html_strndup(s + start, name_len);
    for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
    html_node *el = end ? 0 : html_node_new(HTML_ELEMENT);
    int self_closing = 0;
    // attributes
    for (;;) {
        while (i < p->n && (is_space(s[i]) || (s[i] == '/' && !(i + 1 < p->n && s[i + 1] == '>')))) i++;
        if (i >= p->n) break;
        if (s[i] == '>') {
            i++;
            break;
        }
        if (s[i] == '/' && i + 1 < p->n && s[i + 1] == '>') {
            self_closing = 1;
            i += 2;
            break;
        }
        size_t an = i;
        i++; // the first character may be '=' (a weird but valid name)
        while (i < p->n && !is_space(s[i]) && s[i] != '/' && s[i] != '>' && s[i] != '=') i++;
        char *aname = html_strndup(s + an, i - an);
        for (char *c = aname; *c; c++) *c = (char)tolower((unsigned char)*c);
        while (i < p->n && is_space(s[i])) i++;
        char *value;
        if (i < p->n && s[i] == '=') {
            i++;
            while (i < p->n && is_space(s[i])) i++;
            if (i < p->n && (s[i] == '"' || s[i] == '\'')) {
                char q = s[i++];
                size_t vs = i;
                while (i < p->n && s[i] != q) i++;
                value = html_decode(s + vs, i - vs);
                if (i < p->n) i++;
            } else {
                size_t vs = i;
                while (i < p->n && !is_space(s[i]) && s[i] != '>') i++;
                value = html_decode(s + vs, i - vs);
            }
        } else {
            value = html_strdup("");
        }
        if (el) add_attr(el, aname, value);
        else {
            free(aname);
            free(value);
        }
    }
    p->i = i;
    if (end) {
        end_tag(p, name);
        free(name);
        return 1;
    }
    el->tag = name;
    (void)self_closing; // "/>" only matters for foreign (SVG/MathML) elements
    html_node *added = start_tag(p, el);
    if (!added) return 1;
    const char *tag = added->tag;
    // raw text and RCDATA elements take everything up to their end tag
    int raw = !strcmp(tag, "script") || !strcmp(tag, "style") || !strcmp(tag, "xmp") || !strcmp(tag, "iframe") ||
              !strcmp(tag, "noembed") || !strcmp(tag, "noframes");
    int rcdata = !strcmp(tag, "title") || !strcmp(tag, "textarea");
    if (!strcmp(tag, "plaintext")) {
        add_raw_text(added, s + p->i, p->n - p->i, 0);
        p->i = p->n;
        return 1;
    }
    if (raw || rcdata) {
        size_t e = find_end_tag(s, p->n, p->i, tag);
        size_t from = p->i;
        // a newline right after <textarea> or <pre> is not part of the text
        if (!strcmp(tag, "textarea") && from < e && s[from] == '\n') from++;
        add_raw_text(added, s + from, e - from, rcdata);
        p->i = e;
        if (e < p->n) {
            while (p->i < p->n && s[p->i] != '>') p->i++;
            if (p->i < p->n) p->i++;
        }
        if (!strcmp(tag, "title") && !p->doc->title) p->doc->title = html_text_content(added);
        return 1;
    }
    if (html_is_void(tag)) return 1;
    if (added->parent == p->doc->head) {
        // noscript/template in head: keep it simple and treat them as containers
        push(p, added);
        return 1;
    }
    push(p, added);
    if ((!strcmp(tag, "pre") || !strcmp(tag, "listing")) && p->i < p->n) {
        if (s[p->i] == '\n') p->i++;
        else if (s[p->i] == '\r' && p->i + 1 < p->n && s[p->i + 1] == '\n') p->i += 2;
    }
    return 1;
}

static void run(struct parser *p) {
    const char *s = p->s;
    size_t text_start = p->i;
    while (p->i < p->n) {
        if (s[p->i] != '<') {
            p->i++;
            continue;
        }
        size_t lt = p->i;
        size_t rest = p->n - lt;
        int is_tag = 0;
        if (rest >= 2) {
            char c = s[lt + 1];
            if (isalpha((unsigned char)c) || c == '!' || c == '?') is_tag = 1;
            else if (c == '/' && rest >= 3 && (isalpha((unsigned char)s[lt + 2]) || s[lt + 2] == '>')) is_tag = 1;
        }
        if (!is_tag) {
            p->i++;
            continue;
        }
        add_text(p, s + text_start, lt - text_start);
        if (starts_ci(s + lt, rest, "<!--")) {
            p->i = lt + 4;
            comment(p);
        } else if (starts_ci(s + lt, rest, "<![cdata[")) {
            p->i = lt + 9;
            size_t from = p->i;
            skip_to(p, "]]>");
            size_t to = p->i >= 3 && p->i <= p->n && !memcmp(s + p->i - 3, "]]>", 3) ? p->i - 3 : p->i;
            if (p->in_body) {
                html_node *t = html_node_new(HTML_TEXT);
                t->text = html_strndup(s + from, to - from);
                insert(p, t);
            }
        } else if (s[lt + 1] == '!' || s[lt + 1] == '?') {
            p->i = lt + 2;
            skip_to(p, ">"); // <!DOCTYPE html>, <?xml ...?>
        } else if (s[lt + 1] == '/') {
            if (s[lt + 2] == '>') p->i = lt + 3; // "</>" is ignored
            else {
                p->i = lt + 2;
                read_tag(p, 1);
            }
        } else {
            p->i = lt + 1;
            read_tag(p, 0);
        }
        text_start = p->i;
    }
    add_text(p, s + text_start, p->n - text_start);
}

html_document *html_parse(const char *text, size_t len) {
    html_document *doc = calloc(1, sizeof(*doc));
    doc->root = html_node_new(HTML_DOCUMENT);
    doc->html = html_node_new(HTML_ELEMENT);
    doc->html->tag = html_strdup("html");
    doc->head = html_node_new(HTML_ELEMENT);
    doc->head->tag = html_strdup("head");
    doc->body = html_node_new(HTML_ELEMENT);
    doc->body->tag = html_strdup("body");
    html_append(doc->root, doc->html);
    html_append(doc->html, doc->head);
    html_append(doc->html, doc->body);

    struct parser *p = calloc(1, sizeof(*p));
    p->s = text;
    p->n = len;
    // a UTF-8 byte order mark is not text
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        p->i = 3;
    p->doc = doc;
    p->stack[0] = doc->html;
    p->stack[1] = doc->head;
    p->depth = 2;
    run(p);
    free(p);
    return doc;
}
