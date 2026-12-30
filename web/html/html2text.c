// html2text: an HTML page as plain text, for the text console and scripts.
//
//     html2text [-w columns] [file-or-url]     (stdin without one)
//
// Headings are underlined, lists get bullets and numbers, tables become
// columns, links are numbered with their addresses listed at the end, and
// pictures show their alt text.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "exs_css.h"
#include "html.h"
#include "web_fetch.h"

static int width = 80;
static char *base;

// --- the output, word-wrapped ------------------------------------------------------------

static char line[4096];
static int line_len, line_cols; // bytes and characters on the current line
static int indent;              // columns
static int pending_space;
static int blank_lines = 2;     // newlines just written (2: at a blank line or the start)
static char *prefix;            // a list marker for the next line

static int cols(const char *s, int n) {
    int c = 0;
    for (int i = 0; i < n; i++) c += ((unsigned char)s[i] & 0xC0) != 0x80;
    return c;
}

static void flush_line(void) {
    while (line_len && line[line_len - 1] == ' ') line_len--;
    fwrite(line, 1, (size_t)line_len, stdout);
    putchar('\n');
    blank_lines = line_len ? 1 : blank_lines + 1;
    line_len = line_cols = 0;
    pending_space = 0;
}

static void start_line(void) {
    if (line_len) return;
    int ind = indent;
    if (prefix) {
        int pc = cols(prefix, (int)strlen(prefix));
        int pad = ind - pc;
        if (pad < 0) pad = 0;
        for (int i = 0; i < pad; i++) line[line_len++] = ' ';
        line_len += sprintf(line + line_len, "%s", prefix);
        line_cols = pad + pc;
        free(prefix);
        prefix = 0;
        return;
    }
    for (int i = 0; i < ind && line_len < 200; i++) line[line_len++] = ' ';
    line_cols = ind;
}

static void newline(void) {
    if (line_len || prefix) {
        start_line();
        flush_line();
    }
}

static void blank(void) {
    newline();
    if (blank_lines < 2) {
        putchar('\n');
        blank_lines = 2;
    }
}

static void word(const char *s, int n) {
    int c = cols(s, n);
    if (line_len && line_cols + (pending_space ? 1 : 0) + c > width && line_cols > indent) flush_line();
    start_line();
    if (pending_space && line_cols > indent) {
        line[line_len++] = ' ';
        line_cols++;
    }
    pending_space = 0;
    if (line_len + n >= (int)sizeof(line) - 1) flush_line(), start_line();
    memcpy(line + line_len, s, (size_t)n);
    line_len += n;
    line_cols += c;
    blank_lines = 0;
}

static void text(const char *s, int pre) {
    if (pre) {
        for (const char *p = s; *p;) {
            const char *e = strchr(p, '\n');
            int n = e ? (int)(e - p) : (int)strlen(p);
            start_line();
            if (line_len + n >= (int)sizeof(line) - 1) n = (int)sizeof(line) - 2 - line_len;
            memcpy(line + line_len, p, (size_t)n);
            line_len += n;
            line_cols += cols(p, n);
            blank_lines = 0;
            if (!e) break;
            flush_line();
            p = e + 1;
        }
        return;
    }
    for (const char *p = s; *p;) {
        if (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r' || *p == '\f') {
            pending_space = 1;
            p++;
            continue;
        }
        const char *e = p;
        while (*e && *e != ' ' && *e != '\n' && *e != '\t' && *e != '\r' && *e != '\f') e++;
        word(p, (int)(e - p));
        p = e;
    }
}

// --- links --------------------------------------------------------------------------------------

static char **links;
static int nlinks;

static int add_link(const char *href) {
    links = realloc(links, sizeof(char *) * (size_t)(nlinks + 1));
    links[nlinks++] = web_resolve(base, href);
    return nlinks;
}

// --- the tree -----------------------------------------------------------------------------------

static void walk(html_node *n, int pre, int list_depth);

static int is_block(const html_node *n) {
    if (n->type != HTML_ELEMENT || !n->style) return 0;
    int d = n->style->display;
    return d != CSS_DISPLAY_INLINE && d != CSS_DISPLAY_INLINE_BLOCK && d != CSS_DISPLAY_NONE &&
           d != CSS_DISPLAY_CONTENTS && d != CSS_DISPLAY_INLINE_FLEX && d != CSS_DISPLAY_INLINE_TABLE;
}

static int has_margin(const html_node *n) {
    const struct css_style *st = n->style;
    return css_resolve(st->margin[CSS_TOP], 0, 0) >= 4 || css_resolve(st->margin[CSS_BOTTOM], 0, 0) >= 4;
}

static char *flat_text(html_node *n) {
    // a cell's text on one line
    char *t = html_text_content(n);
    char *o = t;
    int sp = 1;
    for (char *p = t; *p; p++) {
        if (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') {
            if (!sp) *o++ = ' ';
            sp = 1;
        } else {
            *o++ = *p;
            sp = 0;
        }
    }
    while (o > t && o[-1] == ' ') o--;
    *o = 0;
    return t;
}

static void table(html_node *t) {
    // rows of cells, each cell flattened to one line
    char ***rows = 0;
    int *ncells = 0, nrows = 0, ncols = 0, header = 1;
    int **spans = 0;
    for (html_node *n = t; n; n = html_next(n, t)) {
        if (n->type != HTML_ELEMENT || strcmp(n->tag, "tr")) continue;
        // only rows of this table, not of tables inside it
        html_node *owner = n->parent;
        while (owner && strcmp(owner->tag, "table")) owner = owner->parent;
        if (owner != t) continue;
        rows = realloc(rows, sizeof(char **) * (size_t)(nrows + 1));
        ncells = realloc(ncells, sizeof(int) * (size_t)(nrows + 1));
        spans = realloc(spans, sizeof(int *) * (size_t)(nrows + 1));
        rows[nrows] = 0;
        spans[nrows] = 0;
        ncells[nrows] = 0;
        for (html_node *c = n->first_child; c; c = c->next) {
            if (c->type != HTML_ELEMENT || (strcmp(c->tag, "td") && strcmp(c->tag, "th"))) continue;
            if (nrows == 0 && strcmp(c->tag, "th")) header = 0;
            rows[nrows] = realloc(rows[nrows], sizeof(char *) * (size_t)(ncells[nrows] + 1));
            spans[nrows] = realloc(spans[nrows], sizeof(int) * (size_t)(ncells[nrows] + 1));
            const char *cs = html_attr_get(c, "colspan");
            spans[nrows][ncells[nrows]] = cs && atoi(cs) > 1 ? atoi(cs) : 1;
            rows[nrows][ncells[nrows]++] = flat_text(c);
        }
        if (ncells[nrows] > ncols) ncols = ncells[nrows];
        nrows++;
    }
    int *w = calloc((size_t)ncols + 1, sizeof(int));
    for (int r = 0; r < nrows; r++)
        for (int c = 0; c < ncells[r]; c++) {
            if (spans[r][c] > 1) continue; // cells across columns don't set their width
            int k = cols(rows[r][c], (int)strlen(rows[r][c]));
            if (k > w[c]) w[c] = k;
        }
    int total = indent;
    for (int c = 0; c < ncols; c++) total += w[c] + 3;
    newline();
    for (int r = 0; r < nrows; r++) {
        if (total <= width + 3) {
            start_line();
            for (int c = 0; c < ncells[r]; c++) {
                const char *s = rows[r][c];
                int k = cols(s, (int)strlen(s));
                line_len += sprintf(line + line_len, "%s", s);
                line_cols += k;
                if (c < ncells[r] - 1)
                    for (int i = k; i < w[c] + 3; i++) line[line_len++] = ' ', line_cols++;
                if (line_len > (int)sizeof(line) - 400) break;
            }
            blank_lines = 0;
            flush_line();
        } else {
            // too wide for columns: one cell after another
            for (int c = 0; c < ncells[r]; c++) {
                text(rows[r][c], 0);
                if (c < ncells[r] - 1) text(" |", 0);
                pending_space = 1;
            }
            newline();
        }
        // a line under a header row
        if (r == 0 && nrows > 1 && header && total <= width + 3) {
            start_line();
            for (int i = indent; i < total - 3 && line_len < (int)sizeof(line) - 2; i++) line[line_len++] = '-';
            blank_lines = 0;
            flush_line();
        }
    }
    for (int r = 0; r < nrows; r++) {
        for (int c = 0; c < ncells[r]; c++) free(rows[r][c]);
        free(rows[r]);
        free(spans[r]);
    }
    free(rows);
    free(spans);
    free(ncells);
    free(w);
}

static void list_item(html_node *li, int list_depth) {
    html_node *list = li->parent;
    char mark[32];
    if (list && list->type == HTML_ELEMENT && !strcmp(list->tag, "ol")) {
        int k = 1;
        const char *start = html_attr_get(list, "start");
        if (start) k = atoi(start);
        for (html_node *s = list->first_child; s && s != li; s = s->next)
            if (s->type == HTML_ELEMENT && !strcmp(s->tag, "li")) k++;
        const char *v = html_attr_get(li, "value");
        if (v) k = atoi(v);
        snprintf(mark, sizeof(mark), "%d. ", k);
    } else {
        snprintf(mark, sizeof(mark), "%s ", list_depth % 2 ? "*" : "-");
    }
    newline();
    free(prefix);
    prefix = strcpy(malloc(strlen(mark) + 1), mark);
    int saved = indent;
    indent += (int)strlen(mark);
    // the marker goes left of the indent
    free(prefix);
    prefix = 0;
    int mlen = (int)strlen(mark);
    indent = saved;
    start_line();
    for (int i = 0; i < mlen; i++) line[line_len++] = mark[i];
    line_cols += mlen;
    indent = saved + mlen;
    walk(li, 0, list_depth);
    newline();
    indent = saved;
}

static void element(html_node *n, int pre, int list_depth) {
    const struct css_style *st = n->style;
    const char *tag = n->tag;
    if (!st || st->display == CSS_DISPLAY_NONE) return;
    if (!strcmp(tag, "br")) {
        if (!line_len) start_line();
        flush_line();
        return;
    }
    if (!strcmp(tag, "hr")) {
        newline();
        start_line();
        while (line_cols < width && line_len < (int)sizeof(line) - 2) line[line_len++] = '-', line_cols++;
        blank_lines = 0;
        flush_line();
        return;
    }
    if (!strcmp(tag, "img")) {
        const char *alt = html_attr_get(n, "alt");
        if (alt && *alt) {
            char *b = malloc(strlen(alt) + 3);
            sprintf(b, "[%s]", alt);
            text(b, 0);
            free(b);
        }
        return;
    }
    if (!strcmp(tag, "input")) {
        const char *type = html_attr_get(n, "type"), *v = html_attr_get(n, "value");
        if (type && !strcasecmp(type, "hidden")) return;
        char b[300];
        if (type && (!strcasecmp(type, "checkbox") || !strcasecmp(type, "radio")))
            snprintf(b, sizeof(b), "%s", html_attr_get(n, "checked") ? "[x]" : "[ ]");
        else if (type && (!strcasecmp(type, "submit") || !strcasecmp(type, "button") || !strcasecmp(type, "reset")))
            snprintf(b, sizeof(b), "[ %s ]", v ? v : "Submit");
        else
            snprintf(b, sizeof(b), "[%s]", v ? v : "________");
        text(b, 0);
        return;
    }
    if (!strcmp(tag, "select")) {
        html_node *chosen = 0;
        for (html_node *o = n; o; o = html_next(o, n))
            if (o->type == HTML_ELEMENT && !strcmp(o->tag, "option") && (!chosen || html_attr_get(o, "selected")))
                chosen = o;
        char *t = chosen ? flat_text(chosen) : strcpy(malloc(1), "");
        char *b = malloc(strlen(t) + 8);
        sprintf(b, "[%s v]", t);
        text(b, 0);
        free(b);
        free(t);
        return;
    }
    if (!strcmp(tag, "textarea")) {
        newline();
        walk(n, 1, list_depth);
        newline();
        return;
    }
    if (!strcmp(tag, "table")) {
        if (has_margin(n)) blank();
        table(n);
        return;
    }
    if (st->display == CSS_DISPLAY_LIST_ITEM) {
        list_item(n, list_depth);
        return;
    }
    int block = is_block(n);
    int heading = tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6' && !tag[2];
    int is_pre = pre || st->white_space == CSS_WS_PRE || st->white_space == CSS_WS_PRE_WRAP;
    int saved = indent;
    if (block) {
        if (has_margin(n) || heading) blank();
        else newline();
        int left = (int)(css_resolve(st->margin[CSS_LEFT], 0, 0) + css_resolve(st->padding[CSS_LEFT], 0, 0));
        indent += left / 10;
    }
    int is_list = !strcmp(tag, "ul") || !strcmp(tag, "ol");
    if (is_list) indent = saved + (list_depth ? 2 : 0);
    int line_start = line_len;
    long out_start = blank_lines; // not used beyond telling if we wrote
    (void)out_start;
    walk(n, is_pre, list_depth + is_list);
    if (!strcmp(tag, "a") && html_attr_get(n, "href")) {
        const char *href = html_attr_get(n, "href");
        if (href[0] != '#' && strncasecmp(href, "javascript:", 11)) {
            char b[32];
            snprintf(b, sizeof(b), "[%d]", add_link(href));
            pending_space = 0;
            word(b, (int)strlen(b));
        }
    }
    if (heading && (tag[1] == '1' || tag[1] == '2')) {
        int len = line_cols - indent;
        (void)line_start;
        newline();
        start_line();
        for (int i = 0; i < len && line_len < (int)sizeof(line) - 2; i++) line[line_len++] = tag[1] == '1' ? '=' : '-';
        line_cols += len;
        blank_lines = 0;
        flush_line();
    }
    if (block) {
        if (has_margin(n) || heading) blank();
        else newline();
    }
    indent = saved;
}

static void walk(html_node *n, int pre, int list_depth) {
    for (html_node *c = n->first_child; c; c = c->next) {
        if (c->type == HTML_TEXT) text(c->text, pre);
        else if (c->type == HTML_ELEMENT) element(c, pre, list_depth);
    }
}

int main(int argc, char **argv) {
    const char *src = 0;
    const char *env = getenv("COLUMNS");
    if (env && atoi(env) > 20) width = atoi(env);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-w") && i + 1 < argc) width = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            printf("usage: html2text [-w columns] [file-or-url]\nShows an HTML page as plain text (stdin without a file).\n");
            return 0;
        } else src = argv[i];
    }
    if (width < 20) width = 20;
    if (width > 1000) width = 1000;
    char *data;
    size_t n = 0;
    if (src) {
        char *err = 0, *final_url = 0;
        data = web_fetch(src, &n, &final_url, 0, &err);
        if (!data) {
            fprintf(stderr, "html2text: %s\n", err ? err : src);
            return 1;
        }
        if (err) fprintf(stderr, "html2text: %s\n", err);
        base = final_url;
        free(err);
    } else {
        size_t cap = 65536;
        data = malloc(cap + 1);
        ssize_t k;
        while ((k = read(0, data + n, cap - n)) > 0) {
            n += (size_t)k;
            if (n == cap) data = realloc(data, (cap *= 2) + 1);
        }
        data[n] = 0;
    }
    html_document *doc = html_parse(data, n);
    html_style_document(doc, width * 8, 600, 0, 0);
    if (doc->title && *doc->title) {
        // the title, centred, above the page
        char *t = flat_text(html_find(doc->head, "title") ? html_find(doc->head, "title") : doc->head);
        (void)t;
        free(t);
    }
    walk(doc->body, 0, 0);
    newline();
    if (nlinks) {
        blank();
        printf("Links:\n");
        for (int i = 0; i < nlinks; i++) printf("%4d. %s\n", i + 1, links[i]);
    }
    html_free(doc);
    free(data);
    return 0;
}
