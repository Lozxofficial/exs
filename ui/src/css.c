// The CSS engine: style sheet parser, selector matching and the cascade.
// See exs_css.h for how a program uses it.
//
// Sheets are parsed once into rules (a selector list, the declarations and
// the @media block they sit in). Declaration values are kept as text and
// turned into computed values per element, since em, %, var() and
// currentColor depend on the element.
#include "exs_css.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// --- memory ---------------------------------------------------------------------

struct chunk {
    struct chunk *next;
    size_t used, size;
    char data[];
};

struct arena {
    struct chunk *head;
};

static void *arena_alloc(struct arena *a, size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!a->head || a->head->used + n > a->head->size) {
        size_t size = n > 16384 ? n : 16384;
        struct chunk *c = malloc(sizeof *c + size);
        if (!c) return NULL;
        c->next = a->head;
        c->used = 0;
        c->size = size;
        a->head = c;
    }
    void *p = a->head->data + a->head->used;
    a->head->used += n;
    memset(p, 0, n);
    return p;
}

static void arena_free(struct arena *a) {
    while (a->head) {
        struct chunk *c = a->head;
        a->head = c->next;
        free(c);
    }
}

static char *arena_strndup(struct arena *a, const char *s, size_t n) {
    char *d = arena_alloc(a, n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

// --- data structures ----------------------------------------------------------------

enum sel_kind {
    S_ID, S_CLASS, S_ATTR, S_FIRST_CHILD, S_LAST_CHILD, S_ONLY_CHILD, S_NTH_CHILD, S_NTH_LAST_CHILD,
    S_FIRST_OF_TYPE, S_LAST_OF_TYPE, S_ONLY_OF_TYPE, S_NTH_OF_TYPE, S_NTH_LAST_OF_TYPE, S_EMPTY, S_ROOT,
    S_NOT, S_IS, S_STATE, S_LINK, S_ATTR_FLAG, S_NEVER,
};
enum attr_op { A_EXISTS, A_EQ, A_WORD, A_DASH, A_PREFIX, A_SUFFIX, A_SUBSTR };
enum comb { C_NONE, C_DESC, C_CHILD, C_ADJ, C_SIB };

struct selector;

struct simple {
    uint8_t kind, op, icase;
    const char *name, *value;
    int a, b;                   // an+b
    unsigned state;             // S_STATE, S_ATTR_FLAG
    struct selector *list;      // :not(), :is()
};

struct compound {
    const char *tag;            // NULL for any element
    struct simple *simple;
    int n;
    uint8_t comb;               // how this compound relates to the one before it (to the left)
};

struct selector {
    struct compound *c;
    int n;
    uint32_t spec;
    uint8_t pseudo;             // CSS_BEFORE / CSS_AFTER, 0 for the element itself
    struct selector *next;
};

struct media {
    const char *query;
    int match;
};

struct decl {
    int16_t prop;               // index into props[] or SH_* shorthand; P_CUSTOM for --name
    uint8_t important;
    const char *name;           // custom property name
    const char *value;
};

struct rule {
    struct selector *sel;
    struct decl *d;
    int nd;
    struct media *media;        // NULL when not inside @media
    uint32_t order;
    uint8_t origin;             // 0 user agent, 2 author
};

struct css_engine {
    struct css_dom dom;
    int vw, vh;
    float root_fs;
    struct arena mem, computed;
    struct rule *rules;
    int nrules, cap;
    struct media **media;
    int nmedia, mcap;
    uint32_t order;
};

// --- text helpers -------------------------------------------------------------------

static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static int is_name_start(unsigned char c) { return isalpha(c) || c == '_' || c == '-' || c >= 0x80 || c == '\\'; }
static int is_name(unsigned char c) { return isalnum(c) || c == '_' || c == '-' || c >= 0x80 || c == '\\'; }

static const char *skip_ws(const char *p, const char *end) {
    while (p < end && is_ws(*p)) p++;
    return p;
}

// Removes comments (keeping strings intact)
static char *strip_comments(struct arena *a, const char *s, size_t n, size_t *out_n) {
    char *d = arena_alloc(a, n + 1);
    if (!d) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < n;) {
        char c = s[i];
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i = i + 2 < n ? i + 2 : n;
            d[j++] = ' ';
            continue;
        }
        if (c == '"' || c == '\'') {
            d[j++] = s[i++];
            while (i < n && s[i] != c && s[i] != '\n') {
                if (s[i] == '\\' && i + 1 < n) d[j++] = s[i++];
                d[j++] = s[i++];
            }
            if (i < n && s[i] == c) d[j++] = s[i++];
            continue;
        }
        d[j++] = s[i++];
    }
    d[j] = 0;
    *out_n = j;
    return d;
}

// The first `stops` character at bracket depth 0, skipping strings. A '}'
// that closes nothing also stops. Returns end when none.
static const char *find_at_depth(const char *p, const char *end, const char *stops) {
    int depth = 0;
    while (p < end) {
        char c = *p;
        if (c == '"' || c == '\'') {
            p++; // a string ends at its quote or, unterminated, at the end of the line
            while (p < end && *p != c && *p != '\n') p += (*p == '\\' && p + 1 < end) ? 2 : 1;
            if (p < end) p++;
            continue;
        }
        if (c == '\\') {
            p = p + 2 < end ? p + 2 : end;
            continue;
        }
        if (depth == 0 && strchr(stops, c)) return p;
        if (c == '(' || c == '[' || c == '{') depth++;
        else if ((c == ')' || c == ']' || c == '}') && depth > 0) depth--;
        else if (c == '}') return p;
        p++;
    }
    return end;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c |= 0x20;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// UTF-8 for a code point; returns its length
static int put_utf8(char *d, unsigned cp) {
    if (cp == 0 || cp > 0x10FFFF) cp = 0xFFFD;
    if (cp < 0x80) { d[0] = (char)cp; return 1; }
    if (cp < 0x800) { d[0] = (char)(0xC0 | cp >> 6); d[1] = (char)(0x80 | (cp & 63)); return 2; }
    if (cp < 0x10000) {
        d[0] = (char)(0xE0 | cp >> 12); d[1] = (char)(0x80 | (cp >> 6 & 63)); d[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    d[0] = (char)(0xF0 | cp >> 18); d[1] = (char)(0x80 | (cp >> 12 & 63));
    d[2] = (char)(0x80 | (cp >> 6 & 63)); d[3] = (char)(0x80 | (cp & 63));
    return 4;
}

// Reads one escape (*pp points at the backslash) into d; returns bytes written
static int read_escape(const char **pp, const char *end, char *d) {
    const char *p = *pp + 1;
    if (p >= end) { *pp = p; return 0; }
    if (hexval(*p) >= 0) {
        unsigned cp = 0;
        int k = 0;
        while (p < end && k < 6 && hexval(*p) >= 0) cp = cp * 16 + (unsigned)hexval(*p++), k++;
        if (p < end && is_ws(*p)) p++;
        *pp = p;
        return put_utf8(d, cp);
    }
    if (*p == '\n') { *pp = p + 1; return 0; }
    d[0] = *p;
    *pp = p + 1;
    return 1;
}

// An identifier with escapes resolved; lowercased when `lower`
static char *read_ident(struct arena *a, const char **pp, const char *end, int lower) {
    const char *p = *pp;
    const char *s = p;
    while (p < end && is_name((unsigned char)*p)) p += (*p == '\\' && p + 1 < end) ? 2 : 1;
    if (p > end) p = end;
    char *d = arena_alloc(a, (size_t)(p - s) * 2 + 4);
    if (!d) return NULL;
    size_t j = 0;
    for (const char *q = s; q < p;) {
        if (*q == '\\') {
            j += (size_t)read_escape(&q, p, d + j);
            continue;
        }
        d[j++] = lower ? (char)tolower((unsigned char)*q) : *q;
        q++;
    }
    d[j] = 0;
    *pp = p;
    return d;
}

// A quoted string (*pp points at the quote), escapes resolved
static char *read_string(struct arena *a, const char **pp, const char *end) {
    const char *p = *pp;
    char q = *p++;
    const char *s = p;
    while (p < end && *p != q) p += (*p == '\\' && p + 1 < end) ? 2 : 1;
    if (p > end) p = end;
    char *d = arena_alloc(a, (size_t)(p - s) * 2 + 4);
    if (!d) return NULL;
    size_t j = 0;
    for (const char *r = s; r < p;) {
        if (*r == '\\') {
            j += (size_t)read_escape(&r, p, d + j);
            continue;
        }
        d[j++] = *r++;
    }
    d[j] = 0;
    *pp = p < end ? p + 1 : p;
    return d;
}

static int word_eq(const char *s, size_t n, const char *w) { return strlen(w) == n && !strncasecmp(s, w, n); }

// --- selectors --------------------------------------------------------------------

static struct selector *parse_selector_list(struct css_engine *e, const char *p, const char *end, int nested);

// an+b for :nth-*(); returns 0 when it can't be read
static int parse_nth(const char *p, const char *end, int *a, int *b) {
    p = skip_ws(p, end);
    while (end > p && is_ws(end[-1])) end--;
    size_t n = (size_t)(end - p);
    if (word_eq(p, n, "odd")) { *a = 2; *b = 1; return 1; }
    if (word_eq(p, n, "even")) { *a = 2; *b = 0; return 1; }
    char buf[64];
    size_t j = 0;
    for (const char *q = p; q < end && j < sizeof buf - 1; q++)
        if (!is_ws(*q)) buf[j++] = (char)tolower((unsigned char)*q);
    buf[j] = 0;
    if (!j) return 0;
    char *n_pos = strchr(buf, 'n');
    char *rest;
    if (!n_pos) {
        long v = strtol(buf, &rest, 10);
        if (*rest) return 0;
        *a = 0;
        *b = (int)v;
        return 1;
    }
    *n_pos = 0;
    if (!strcmp(buf, "") || !strcmp(buf, "+")) *a = 1;
    else if (!strcmp(buf, "-")) *a = -1;
    else {
        long v = strtol(buf, &rest, 10);
        if (*rest) return 0;
        *a = (int)v;
    }
    char *t = n_pos + 1;
    if (!*t) { *b = 0; return 1; }
    if (*t != '+' && *t != '-') return 0;
    long v = strtol(t, &rest, 10);
    if (*rest) return 0;
    *b = (int)v;
    return 1;
}

static uint32_t list_max_spec(struct selector *s) {
    uint32_t m = 0;
    for (; s; s = s->next)
        if (s->spec > m) m = s->spec;
    return m;
}

#define SPEC_A 0x10000u
#define SPEC_B 0x100u
#define SPEC_C 0x1u
#define MAX_COMPOUNDS 32
#define MAX_SIMPLES 16

static const struct {
    const char *name;
    uint8_t kind;
    unsigned state;
} pseudo_classes[] = {
    {"first-child", S_FIRST_CHILD, 0}, {"last-child", S_LAST_CHILD, 0}, {"only-child", S_ONLY_CHILD, 0},
    {"first-of-type", S_FIRST_OF_TYPE, 0}, {"last-of-type", S_LAST_OF_TYPE, 0},
    {"only-of-type", S_ONLY_OF_TYPE, 0}, {"empty", S_EMPTY, 0}, {"root", S_ROOT, 0},
    {"hover", S_STATE, CSS_HOVER}, {"active", S_STATE, CSS_ACTIVE}, {"focus", S_STATE, CSS_FOCUS},
    {"focus-visible", S_STATE, CSS_FOCUS}, {"focus-within", S_STATE, CSS_FOCUS},
    {"visited", S_STATE, CSS_VISITED}, {"checked", S_STATE, CSS_CHECKED}, {"link", S_LINK, 0},
    {"any-link", S_LINK, 0}, {"disabled", S_ATTR_FLAG, 0}, {"enabled", S_ATTR_FLAG, 1},
    {"required", S_ATTR_FLAG, 2}, {"optional", S_ATTR_FLAG, 3},
};

// One complex selector (no commas). Returns NULL if it's not valid.
static struct selector *parse_complex(struct css_engine *e, const char *p, const char *end, int nested) {
    struct compound tmp[MAX_COMPOUNDS];
    struct simple simples[MAX_COMPOUNDS][MAX_SIMPLES];
    int nc = 0;
    uint32_t spec = 0;
    uint8_t pseudo = 0;
    uint8_t comb = C_NONE;
    p = skip_ws(p, end);
    while (end > p && is_ws(end[-1])) end--;
    if (p >= end) return NULL;
    while (p < end) {
        if (nc == MAX_COMPOUNDS || pseudo) return NULL; // nothing may follow a pseudo-element
        struct compound *c = &tmp[nc];
        memset(c, 0, sizeof *c);
        c->simple = simples[nc];
        c->comb = comb;
        int any = 0;
        if (*p == '*') {
            p++;
            any = 1;
        } else if (is_name_start((unsigned char)*p)) {
            c->tag = read_ident(&e->mem, &p, end, 1);
            if (!c->tag) return NULL;
            spec += SPEC_C;
            any = 1;
        }
        while (p < end && !is_ws(*p) && *p != '>' && *p != '+' && *p != '~') {
            if (c->n == MAX_SIMPLES || pseudo) return NULL;
            struct simple *s = &c->simple[c->n];
            memset(s, 0, sizeof *s);
            if (*p == '#') {
                p++;
                s->kind = S_ID;
                s->name = read_ident(&e->mem, &p, end, 0);
                if (!s->name || !*s->name) return NULL;
                spec += SPEC_A;
            } else if (*p == '.') {
                p++;
                s->kind = S_CLASS;
                s->name = read_ident(&e->mem, &p, end, 0);
                if (!s->name || !*s->name) return NULL;
                spec += SPEC_B;
            } else if (*p == '[') {
                const char *close = find_at_depth(p + 1, end, "]");
                if (close >= end) return NULL;
                const char *q = skip_ws(p + 1, close);
                s->kind = S_ATTR;
                s->name = read_ident(&e->mem, &q, close, 1);
                if (!s->name || !*s->name) return NULL;
                q = skip_ws(q, close);
                s->op = A_EXISTS;
                if (q < close) {
                    if (*q == '=') {
                        s->op = A_EQ;
                        q++;
                    } else if (q + 1 < close && q[1] == '=') {
                        switch (*q) {
                        case '~': s->op = A_WORD; break;
                        case '|': s->op = A_DASH; break;
                        case '^': s->op = A_PREFIX; break;
                        case '$': s->op = A_SUFFIX; break;
                        case '*': s->op = A_SUBSTR; break;
                        default: return NULL;
                        }
                        q += 2;
                    } else {
                        return NULL;
                    }
                    q = skip_ws(q, close);
                    if (q < close && (*q == '"' || *q == '\'')) s->value = read_string(&e->mem, &q, close);
                    else s->value = read_ident(&e->mem, &q, close, 0);
                    if (!s->value) return NULL;
                    q = skip_ws(q, close);
                    if (q < close && (*q | 0x20) == 'i') s->icase = 1, q++;
                    else if (q < close && (*q | 0x20) == 's') q++;
                    q = skip_ws(q, close);
                    if (q != close) return NULL;
                }
                p = close + 1;
                spec += SPEC_B;
            } else if (*p == ':') {
                p++;
                int element = 0;
                if (p < end && *p == ':') p++, element = 1;
                char *name = read_ident(&e->mem, &p, end, 1);
                if (!name || !*name) return NULL;
                const char *arg = NULL, *arg_end = NULL;
                if (p < end && *p == '(') {
                    arg = p + 1;
                    arg_end = find_at_depth(arg, end, ")");
                    if (arg_end >= end) return NULL;
                    p = arg_end + 1;
                }
                if (!arg && (!strcmp(name, "before") || !strcmp(name, "after"))) {
                    if (nested) return NULL;
                    pseudo = name[0] == 'b' ? CSS_BEFORE : CSS_AFTER;
                    spec += SPEC_C;
                    continue;
                }
                if (element) return NULL; // ::first-line, ::marker ... are not supported
                spec += SPEC_B;
                int found = 0;
                if (!arg) {
                    for (unsigned i = 0; i < sizeof pseudo_classes / sizeof *pseudo_classes; i++)
                        if (!strcmp(name, pseudo_classes[i].name)) {
                            s->kind = pseudo_classes[i].kind;
                            s->state = pseudo_classes[i].state;
                            found = 1;
                        }
                    if (!found) s->kind = S_NEVER; // unknown pseudo-class: never matches
                } else if (!strncmp(name, "nth-", 4)) {
                    static const struct { const char *n; uint8_t k; } nth[] = {
                        {"nth-child", S_NTH_CHILD}, {"nth-last-child", S_NTH_LAST_CHILD},
                        {"nth-of-type", S_NTH_OF_TYPE}, {"nth-last-of-type", S_NTH_LAST_OF_TYPE},
                    };
                    for (unsigned i = 0; i < 4; i++)
                        if (!strcmp(name, nth[i].n)) s->kind = nth[i].k, found = 1;
                    if (!found || !parse_nth(arg, arg_end, &s->a, &s->b)) return NULL;
                } else if (!strcmp(name, "not") || !strcmp(name, "is") || !strcmp(name, "matches") ||
                           !strcmp(name, "where") || !strcmp(name, "any") || !strcmp(name, "-webkit-any")) {
                    s->kind = name[0] == 'n' ? S_NOT : S_IS;
                    s->list = parse_selector_list(e, arg, arg_end, 1);
                    if (!s->list) {
                        if (s->kind == S_NOT) return NULL;
                        s->kind = S_NEVER; // :is() forgives bad selectors
                    }
                    spec -= SPEC_B;
                    if (name[0] != 'w') spec += list_max_spec(s->list);
                } else if (!strcmp(name, "lang") || !strcmp(name, "dir")) {
                    s->kind = S_ATTR;
                    s->op = A_DASH;
                    s->name = name[0] == 'l' ? "lang" : "dir";
                    const char *q = skip_ws(arg, arg_end);
                    s->value = read_ident(&e->mem, &q, arg_end, 0);
                    s->icase = 1;
                    if (!s->value) return NULL;
                } else {
                    s->kind = S_NEVER;
                }
            } else {
                return NULL;
            }
            c->n++;
            any = 1;
        }
        if (!any) return NULL;
        nc++;
        // the combinator to the next compound
        const char *q = skip_ws(p, end);
        if (q >= end) break;
        if (*q == '>' || *q == '+' || *q == '~') {
            comb = *q == '>' ? C_CHILD : *q == '+' ? C_ADJ : C_SIB;
            q = skip_ws(q + 1, end);
        } else if (q > p) {
            comb = C_DESC;
        } else {
            return NULL;
        }
        if (q >= end) return NULL;
        p = q;
    }
    struct selector *sel = arena_alloc(&e->mem, sizeof *sel);
    if (!sel) return NULL;
    sel->n = nc;
    sel->c = arena_alloc(&e->mem, sizeof *sel->c * (size_t)nc);
    if (!sel->c) return NULL;
    for (int i = 0; i < nc; i++) {
        sel->c[i] = tmp[i];
        sel->c[i].simple = arena_alloc(&e->mem, sizeof(struct simple) * (size_t)(tmp[i].n ? tmp[i].n : 1));
        if (!sel->c[i].simple) return NULL;
        memcpy(sel->c[i].simple, simples[i], sizeof(struct simple) * (size_t)tmp[i].n);
    }
    sel->spec = spec;
    sel->pseudo = pseudo;
    return sel;
}

// "a, b > c" -> list. At the top level one bad selector drops the whole
// list (as browsers do); nested lists (:is) keep the good ones.
static struct selector *parse_selector_list(struct css_engine *e, const char *p, const char *end, int nested) {
    struct selector *head = NULL, **tail = &head;
    while (p < end) {
        const char *comma = find_at_depth(p, end, ",");
        struct selector *s = parse_complex(e, p, comma, nested);
        if (s) {
            *tail = s;
            tail = &s->next;
        } else if (!nested) {
            return NULL;
        }
        p = comma < end ? comma + 1 : end;
    }
    return head;
}

// --- matching --------------------------------------------------------------------

static int attr_match(const struct simple *s, const char *v) {
    if (!v) return 0;
    if (s->op == A_EXISTS) return 1;
    const char *w = s->value;
    size_t wn = strlen(w), vn = strlen(v);
    int (*cmp)(const char *, const char *, size_t) = s->icase ? strncasecmp : strncmp;
    switch (s->op) {
    case A_EQ: return vn == wn && !cmp(v, w, wn);
    case A_PREFIX: return wn && vn >= wn && !cmp(v, w, wn);
    case A_SUFFIX: return wn && vn >= wn && !cmp(v + vn - wn, w, wn);
    case A_SUBSTR:
        if (!wn) return 0;
        for (size_t i = 0; i + wn <= vn; i++)
            if (!cmp(v + i, w, wn)) return 1;
        return 0;
    case A_DASH: return vn >= wn && !cmp(v, w, wn) && (vn == wn || v[wn] == '-');
    case A_WORD:
        if (!wn) return 0;
        for (const char *p = v; *p;) {
            while (*p && is_ws(*p)) p++;
            const char *s0 = p;
            while (*p && !is_ws(*p)) p++;
            if ((size_t)(p - s0) == wn && !cmp(s0, w, wn)) return 1;
        }
        return 0;
    }
    return 0;
}

static int has_class(const char *list, const char *cls) {
    if (!list) return 0;
    size_t n = strlen(cls);
    for (const char *p = list; *p;) {
        while (*p && is_ws(*p)) p++;
        const char *s = p;
        while (*p && !is_ws(*p)) p++;
        if ((size_t)(p - s) == n && !strncmp(s, cls, n)) return 1;
    }
    return 0;
}

static int same_tag(const struct css_dom *d, const void *a, const void *b) {
    const char *x = d->tag(a), *y = d->tag(b);
    return x && y && !strcmp(x, y);
}

// 1-based position among siblings (from the end when `last`), counting
// only those of the same type when `type`
static int sibling_index(const struct css_dom *d, const void *el, int last, int type) {
    int i = 1;
    for (const void *s = last ? d->next(el) : d->prev(el); s; s = last ? d->next(s) : d->prev(s))
        if (!type || same_tag(d, s, el)) i++;
    return i;
}

static int nth_match(int a, int b, int i) {
    if (a == 0) return i == b;
    int k = i - b;
    return k % a == 0 && k / a >= 0;
}

static int match_complex(const struct css_engine *e, const struct selector *s, int idx, const void *el);

static int match_list(const struct css_engine *e, const struct selector *s, const void *el) {
    for (; s; s = s->next)
        if (!s->pseudo && match_complex(e, s, s->n - 1, el)) return 1;
    return 0;
}

static int is_form_control(const char *t) {
    return t && (!strcmp(t, "input") || !strcmp(t, "button") || !strcmp(t, "select") || !strcmp(t, "textarea") ||
                 !strcmp(t, "option") || !strcmp(t, "fieldset"));
}

static int match_compound(const struct css_engine *e, const struct compound *c, const void *el) {
    const struct css_dom *d = &e->dom;
    if (c->tag) {
        const char *t = d->tag(el);
        if (!t || strcasecmp(t, c->tag)) return 0;
    }
    for (int i = 0; i < c->n; i++) {
        const struct simple *s = &c->simple[i];
        switch (s->kind) {
        case S_ID: {
            const char *id = d->attr(el, "id");
            if (!id || strcmp(id, s->name)) return 0;
            break;
        }
        case S_CLASS:
            if (!has_class(d->attr(el, "class"), s->name)) return 0;
            break;
        case S_ATTR:
            if (!attr_match(s, d->attr(el, s->name))) return 0;
            break;
        case S_FIRST_CHILD: if (d->prev(el)) return 0; break;
        case S_LAST_CHILD: if (d->next(el)) return 0; break;
        case S_ONLY_CHILD: if (d->prev(el) || d->next(el)) return 0; break;
        case S_FIRST_OF_TYPE: if (sibling_index(d, el, 0, 1) != 1) return 0; break;
        case S_LAST_OF_TYPE: if (sibling_index(d, el, 1, 1) != 1) return 0; break;
        case S_ONLY_OF_TYPE:
            if (sibling_index(d, el, 0, 1) != 1 || sibling_index(d, el, 1, 1) != 1) return 0;
            break;
        case S_NTH_CHILD: if (!nth_match(s->a, s->b, sibling_index(d, el, 0, 0))) return 0; break;
        case S_NTH_LAST_CHILD: if (!nth_match(s->a, s->b, sibling_index(d, el, 1, 0))) return 0; break;
        case S_NTH_OF_TYPE: if (!nth_match(s->a, s->b, sibling_index(d, el, 0, 1))) return 0; break;
        case S_NTH_LAST_OF_TYPE: if (!nth_match(s->a, s->b, sibling_index(d, el, 1, 1))) return 0; break;
        case S_EMPTY: if (d->has_children && d->has_children(el)) return 0; break;
        case S_ROOT: if (d->parent(el)) return 0; break;
        case S_NOT: if (match_list(e, s->list, el)) return 0; break;
        case S_IS: if (!match_list(e, s->list, el)) return 0; break;
        case S_STATE:
            if (!d->state || !(d->state(el) & s->state)) return 0;
            break;
        case S_LINK: {
            const char *t = d->tag(el);
            if (!t || (strcmp(t, "a") && strcmp(t, "area")) || !d->attr(el, "href")) return 0;
            if (d->state && (d->state(el) & CSS_VISITED)) return 0;
            break;
        }
        case S_ATTR_FLAG: {
            // 0 :disabled, 1 :enabled, 2 :required, 3 :optional
            if (!is_form_control(d->tag(el))) return 0;
            int has = d->attr(el, s->state < 2 ? "disabled" : "required") != NULL;
            if ((s->state & 1) ? has : !has) return 0;
            break;
        }
        default:
            return 0;
        }
    }
    return 1;
}

// Does compound `idx` (and everything to its left) match `el`?
static int match_complex(const struct css_engine *e, const struct selector *s, int idx, const void *el) {
    const struct css_dom *d = &e->dom;
    const struct compound *c = &s->c[idx];
    if (!match_compound(e, c, el)) return 0;
    if (idx == 0) return 1;
    switch (c->comb) {
    case C_CHILD: {
        const void *p = d->parent(el);
        return p && match_complex(e, s, idx - 1, p);
    }
    case C_DESC:
        for (const void *p = d->parent(el); p; p = d->parent(p))
            if (match_complex(e, s, idx - 1, p)) return 1;
        return 0;
    case C_ADJ: {
        const void *p = d->prev(el);
        return p && match_complex(e, s, idx - 1, p);
    }
    case C_SIB:
        for (const void *p = d->prev(el); p; p = d->prev(p))
            if (match_complex(e, s, idx - 1, p)) return 1;
        return 0;
    }
    return 0;
}

// --- properties --------------------------------------------------------------------

struct kw {
    const char *name;
    uint8_t v;
};

static const struct kw kw_display[] = {
    {"inline", CSS_DISPLAY_INLINE}, {"block", CSS_DISPLAY_BLOCK}, {"inline-block", CSS_DISPLAY_INLINE_BLOCK},
    {"list-item", CSS_DISPLAY_LIST_ITEM}, {"none", CSS_DISPLAY_NONE}, {"table", CSS_DISPLAY_TABLE},
    {"inline-table", CSS_DISPLAY_INLINE_TABLE}, {"table-row", CSS_DISPLAY_TABLE_ROW},
    {"table-cell", CSS_DISPLAY_TABLE_CELL}, {"table-row-group", CSS_DISPLAY_TABLE_ROW_GROUP},
    {"table-header-group", CSS_DISPLAY_TABLE_HEADER_GROUP}, {"table-footer-group", CSS_DISPLAY_TABLE_FOOTER_GROUP},
    {"table-column", CSS_DISPLAY_TABLE_COLUMN}, {"table-column-group", CSS_DISPLAY_TABLE_COLUMN_GROUP},
    {"table-caption", CSS_DISPLAY_TABLE_CAPTION}, {"flex", CSS_DISPLAY_FLEX},
    {"inline-flex", CSS_DISPLAY_INLINE_FLEX}, {"grid", CSS_DISPLAY_GRID}, {"inline-grid", CSS_DISPLAY_INLINE_GRID},
    {"contents", CSS_DISPLAY_CONTENTS}, {"flow-root", CSS_DISPLAY_BLOCK}, {"flow", CSS_DISPLAY_BLOCK},
    {NULL, 0}};
static const struct kw kw_position[] = {{"static", CSS_POS_STATIC}, {"relative", CSS_POS_RELATIVE},
    {"absolute", CSS_POS_ABSOLUTE}, {"fixed", CSS_POS_FIXED}, {"sticky", CSS_POS_STICKY}, {NULL, 0}};
static const struct kw kw_float[] = {{"none", CSS_FLOAT_NONE}, {"left", CSS_FLOAT_LEFT}, {"right", CSS_FLOAT_RIGHT},
    {"inline-start", CSS_FLOAT_LEFT}, {"inline-end", CSS_FLOAT_RIGHT}, {NULL, 0}};
static const struct kw kw_clear[] = {{"none", CSS_CLEAR_NONE}, {"left", CSS_CLEAR_LEFT}, {"right", CSS_CLEAR_RIGHT},
    {"both", CSS_CLEAR_BOTH}, {NULL, 0}};
static const struct kw kw_visibility[] = {{"visible", CSS_VISIBLE}, {"hidden", CSS_HIDDEN},
    {"collapse", CSS_COLLAPSE}, {NULL, 0}};
static const struct kw kw_overflow[] = {{"visible", CSS_OVERFLOW_VISIBLE}, {"hidden", CSS_OVERFLOW_HIDDEN},
    {"clip", CSS_OVERFLOW_HIDDEN}, {"scroll", CSS_OVERFLOW_SCROLL}, {"auto", CSS_OVERFLOW_AUTO},
    {"overlay", CSS_OVERFLOW_AUTO}, {NULL, 0}};
static const struct kw kw_box_sizing[] = {{"content-box", CSS_CONTENT_BOX}, {"border-box", CSS_BORDER_BOX},
    {NULL, 0}};
static const struct kw kw_white_space[] = {{"normal", CSS_WS_NORMAL}, {"pre", CSS_WS_PRE},
    {"nowrap", CSS_WS_NOWRAP}, {"pre-wrap", CSS_WS_PRE_WRAP}, {"pre-line", CSS_WS_PRE_LINE},
    {"break-spaces", CSS_WS_PRE_WRAP}, {NULL, 0}};
static const struct kw kw_text_align[] = {{"left", CSS_ALIGN_LEFT}, {"right", CSS_ALIGN_RIGHT},
    {"center", CSS_ALIGN_CENTER}, {"justify", CSS_ALIGN_JUSTIFY}, {"start", CSS_ALIGN_LEFT},
    {"end", CSS_ALIGN_RIGHT}, {"-webkit-center", CSS_ALIGN_CENTER}, {"-moz-center", CSS_ALIGN_CENTER},
    {"-webkit-left", CSS_ALIGN_LEFT}, {"-webkit-right", CSS_ALIGN_RIGHT}, {NULL, 0}};
static const struct kw kw_text_transform[] = {{"none", CSS_TT_NONE}, {"uppercase", CSS_TT_UPPERCASE},
    {"lowercase", CSS_TT_LOWERCASE}, {"capitalize", CSS_TT_CAPITALIZE}, {NULL, 0}};
static const struct kw kw_font_style[] = {{"normal", 0}, {"italic", 1}, {"oblique", 1}, {NULL, 0}};
static const struct kw kw_font_variant[] = {{"normal", 0}, {"small-caps", 1}, {NULL, 0}};
static const struct kw kw_vertical_align[] = {{"baseline", CSS_VA_BASELINE}, {"top", CSS_VA_TOP},
    {"middle", CSS_VA_MIDDLE}, {"bottom", CSS_VA_BOTTOM}, {"sub", CSS_VA_SUB}, {"super", CSS_VA_SUPER},
    {"text-top", CSS_VA_TEXT_TOP}, {"text-bottom", CSS_VA_TEXT_BOTTOM}, {NULL, 0}};
static const struct kw kw_list_style[] = {{"disc", CSS_LIST_DISC}, {"circle", CSS_LIST_CIRCLE},
    {"square", CSS_LIST_SQUARE}, {"decimal", CSS_LIST_DECIMAL}, {"decimal-leading-zero", CSS_LIST_DECIMAL_ZERO},
    {"lower-alpha", CSS_LIST_LOWER_ALPHA}, {"lower-latin", CSS_LIST_LOWER_ALPHA},
    {"upper-alpha", CSS_LIST_UPPER_ALPHA}, {"upper-latin", CSS_LIST_UPPER_ALPHA},
    {"lower-roman", CSS_LIST_LOWER_ROMAN}, {"upper-roman", CSS_LIST_UPPER_ROMAN}, {"none", CSS_LIST_NONE},
    {NULL, 0}};
static const struct kw kw_list_position[] = {{"outside", CSS_LIST_OUTSIDE}, {"inside", CSS_LIST_INSIDE},
    {NULL, 0}};
static const struct kw kw_border_style[] = {{"none", CSS_BORDER_NONE}, {"hidden", CSS_BORDER_HIDDEN},
    {"solid", CSS_BORDER_SOLID}, {"dashed", CSS_BORDER_DASHED}, {"dotted", CSS_BORDER_DOTTED},
    {"double", CSS_BORDER_DOUBLE}, {"groove", CSS_BORDER_GROOVE}, {"ridge", CSS_BORDER_RIDGE},
    {"inset", CSS_BORDER_INSET}, {"outset", CSS_BORDER_OUTSET}, {NULL, 0}};
static const struct kw kw_flex_direction[] = {{"row", CSS_FLEX_ROW}, {"row-reverse", CSS_FLEX_ROW_REVERSE},
    {"column", CSS_FLEX_COLUMN}, {"column-reverse", CSS_FLEX_COLUMN_REVERSE}, {NULL, 0}};
static const struct kw kw_flex_wrap[] = {{"nowrap", CSS_NOWRAP}, {"wrap", CSS_WRAP},
    {"wrap-reverse", CSS_WRAP_REVERSE}, {NULL, 0}};
static const struct kw kw_align[] = {{"normal", CSS_FA_NORMAL}, {"auto", CSS_FA_NORMAL},
    {"start", CSS_FA_START}, {"flex-start", CSS_FA_START}, {"self-start", CSS_FA_START}, {"left", CSS_FA_START},
    {"end", CSS_FA_END}, {"flex-end", CSS_FA_END}, {"self-end", CSS_FA_END}, {"right", CSS_FA_END},
    {"center", CSS_FA_CENTER}, {"stretch", CSS_FA_STRETCH}, {"baseline", CSS_FA_BASELINE},
    {"space-between", CSS_FA_SPACE_BETWEEN}, {"space-around", CSS_FA_SPACE_AROUND},
    {"space-evenly", CSS_FA_SPACE_EVENLY}, {NULL, 0}};
static const struct kw kw_bg_repeat[] = {{"repeat", CSS_REPEAT}, {"repeat-x", CSS_REPEAT_X},
    {"repeat-y", CSS_REPEAT_Y}, {"no-repeat", CSS_NO_REPEAT}, {NULL, 0}};
static const struct kw kw_collapse[] = {{"separate", 0}, {"collapse", 1}, {NULL, 0}};
static const struct kw kw_cursor[] = {{"auto", CSS_CURSOR_AUTO}, {"default", CSS_CURSOR_DEFAULT},
    {"pointer", CSS_CURSOR_POINTER}, {"text", CSS_CURSOR_TEXT}, {NULL, 0}};

enum ptype {
    T_KW, T_LEN, T_COLOR, T_FONT_SIZE, T_LINE_HEIGHT, T_WEIGHT, T_SPACING, T_BWIDTH, T_NUM, T_OPACITY,
    T_ZINDEX, T_URL, T_CONTENT, T_FAMILY, T_RADIUS, T_DECOR, T_GAP, T_INT, T_PXLEN,
};
// what a length may also be
#define L_AUTO 1
#define L_NONE 2
#define L_NEG 4

struct prop {
    const char *name;
    uint8_t type, inherited, flags;
    uint16_t off, size;
    const struct kw *kw;
};

#define F(field) offsetof(struct css_style, field), sizeof(((struct css_style *)0)->field)
// line-height is two fields: the px value and the multiplier
#define LH_SIZE (offsetof(struct css_style, line_height_mul) + sizeof(float) - offsetof(struct css_style, line_height))

static const struct prop props[] = {
    {"display", T_KW, 0, 0, F(display), kw_display},
    {"position", T_KW, 0, 0, F(position), kw_position},
    {"float", T_KW, 0, 0, F(float_), kw_float},
    {"clear", T_KW, 0, 0, F(clear), kw_clear},
    {"visibility", T_KW, 1, 0, F(visibility), kw_visibility},
    {"overflow", T_KW, 0, 0, F(overflow), kw_overflow},
    {"box-sizing", T_KW, 0, 0, F(box_sizing), kw_box_sizing},
    {"white-space", T_KW, 1, 0, F(white_space), kw_white_space},
    {"text-align", T_KW, 1, 0, F(text_align), kw_text_align},
    {"text-transform", T_KW, 1, 0, F(text_transform), kw_text_transform},
    {"font-family", T_FAMILY, 1, 0, F(family), NULL},
    {"font-style", T_KW, 1, 0, F(italic), kw_font_style},
    {"font-variant", T_KW, 1, 0, F(small_caps), kw_font_variant},
    {"vertical-align", T_KW, 0, 0, F(vertical_align), kw_vertical_align},
    {"list-style-type", T_KW, 1, 0, F(list_style), kw_list_style},
    {"list-style-position", T_KW, 1, 0, F(list_position), kw_list_position},
    {"text-decoration-line", T_DECOR, 0, 0, F(decoration), NULL},
    {"cursor", T_KW, 1, 0, F(cursor), kw_cursor},
    {"flex-direction", T_KW, 0, 0, F(flex_direction), kw_flex_direction},
    {"flex-wrap", T_KW, 0, 0, F(flex_wrap), kw_flex_wrap},
    {"justify-content", T_KW, 0, 0, F(justify_content), kw_align},
    {"align-items", T_KW, 0, 0, F(align_items), kw_align},
    {"align-self", T_KW, 0, 0, F(align_self), kw_align},
    {"background-repeat", T_KW, 0, 0, F(bg_repeat), kw_bg_repeat},
    {"border-collapse", T_KW, 1, 0, F(border_collapse), kw_collapse},
    {"font-weight", T_WEIGHT, 1, 0, F(font_weight), NULL},
    {"font-size", T_FONT_SIZE, 1, 0, F(font_size), NULL},
    {"line-height", T_LINE_HEIGHT, 1, 0, offsetof(struct css_style, line_height), LH_SIZE, NULL},
    {"letter-spacing", T_SPACING, 1, 0, F(letter_spacing), NULL},
    {"word-spacing", T_SPACING, 1, 0, F(word_spacing), NULL},
    {"opacity", T_OPACITY, 0, 0, F(opacity), NULL},
    {"text-indent", T_LEN, 1, L_NEG, F(text_indent), NULL},
    {"color", T_COLOR, 1, 0, F(color), NULL},
    {"background-color", T_COLOR, 0, 0, F(background_color), NULL},
    {"width", T_LEN, 0, L_AUTO, F(width), NULL},
    {"height", T_LEN, 0, L_AUTO, F(height), NULL},
    {"min-width", T_LEN, 0, L_AUTO, F(min_width), NULL},
    {"min-height", T_LEN, 0, L_AUTO, F(min_height), NULL},
    {"max-width", T_LEN, 0, L_NONE, F(max_width), NULL},
    {"max-height", T_LEN, 0, L_NONE, F(max_height), NULL},
    {"margin-top", T_LEN, 0, L_AUTO | L_NEG, F(margin[0]), NULL},
    {"margin-right", T_LEN, 0, L_AUTO | L_NEG, F(margin[1]), NULL},
    {"margin-bottom", T_LEN, 0, L_AUTO | L_NEG, F(margin[2]), NULL},
    {"margin-left", T_LEN, 0, L_AUTO | L_NEG, F(margin[3]), NULL},
    {"padding-top", T_LEN, 0, 0, F(padding[0]), NULL},
    {"padding-right", T_LEN, 0, 0, F(padding[1]), NULL},
    {"padding-bottom", T_LEN, 0, 0, F(padding[2]), NULL},
    {"padding-left", T_LEN, 0, 0, F(padding[3]), NULL},
    {"top", T_LEN, 0, L_AUTO | L_NEG, F(inset[0]), NULL},
    {"right", T_LEN, 0, L_AUTO | L_NEG, F(inset[1]), NULL},
    {"bottom", T_LEN, 0, L_AUTO | L_NEG, F(inset[2]), NULL},
    {"left", T_LEN, 0, L_AUTO | L_NEG, F(inset[3]), NULL},
    {"border-top-width", T_BWIDTH, 0, 0, F(border[0].width), NULL},
    {"border-right-width", T_BWIDTH, 0, 0, F(border[1].width), NULL},
    {"border-bottom-width", T_BWIDTH, 0, 0, F(border[2].width), NULL},
    {"border-left-width", T_BWIDTH, 0, 0, F(border[3].width), NULL},
    {"border-top-style", T_KW, 0, 0, F(border[0].style), kw_border_style},
    {"border-right-style", T_KW, 0, 0, F(border[1].style), kw_border_style},
    {"border-bottom-style", T_KW, 0, 0, F(border[2].style), kw_border_style},
    {"border-left-style", T_KW, 0, 0, F(border[3].style), kw_border_style},
    {"border-top-color", T_COLOR, 0, 0, F(border[0].color), NULL},
    {"border-right-color", T_COLOR, 0, 0, F(border[1].color), NULL},
    {"border-bottom-color", T_COLOR, 0, 0, F(border[2].color), NULL},
    {"border-left-color", T_COLOR, 0, 0, F(border[3].color), NULL},
    {"border-radius", T_RADIUS, 0, 0, F(border_radius), NULL},
    {"z-index", T_ZINDEX, 0, 0, F(z_index), NULL},
    {"flex-grow", T_NUM, 0, 0, F(flex_grow), NULL},
    {"flex-shrink", T_NUM, 0, 0, F(flex_shrink), NULL},
    {"flex-basis", T_LEN, 0, L_AUTO, F(flex_basis), NULL},
    {"order", T_INT, 0, 0, F(order), NULL},
    {"row-gap", T_GAP, 0, 0, F(row_gap), NULL},
    {"column-gap", T_GAP, 0, 0, F(column_gap), NULL},
    {"border-spacing", T_PXLEN, 1, 0, F(border_spacing), NULL},
    {"background-image", T_URL, 0, 0, F(background_image), NULL},
    {"content", T_CONTENT, 0, 0, F(content), NULL},
};
#define NPROPS ((int)(sizeof props / sizeof *props))

// Shorthands, numbered after the longhands, and the longhands they set
enum {
    SH_MARGIN = 1000, SH_PADDING, SH_INSET, SH_BORDER, SH_BORDER_TOP, SH_BORDER_RIGHT, SH_BORDER_BOTTOM,
    SH_BORDER_LEFT, SH_BORDER_WIDTH, SH_BORDER_STYLE, SH_BORDER_COLOR, SH_BACKGROUND, SH_FONT, SH_LIST_STYLE,
    SH_FLEX, SH_FLEX_FLOW, SH_GAP, SH_TEXT_DECORATION, SH_OVERFLOW_X, SH_OVERFLOW_Y, SH_PLACE_ITEMS, SH_END,
};
static const struct {
    const char *name;
    const char *longhands;
} shorthands[] = {
    {"margin", "margin-top margin-right margin-bottom margin-left"},
    {"padding", "padding-top padding-right padding-bottom padding-left"},
    {"inset", "top right bottom left"},
    {"border", "border-top-width border-right-width border-bottom-width border-left-width border-top-style "
               "border-right-style border-bottom-style border-left-style border-top-color border-right-color "
               "border-bottom-color border-left-color"},
    {"border-top", "border-top-width border-top-style border-top-color"},
    {"border-right", "border-right-width border-right-style border-right-color"},
    {"border-bottom", "border-bottom-width border-bottom-style border-bottom-color"},
    {"border-left", "border-left-width border-left-style border-left-color"},
    {"border-width", "border-top-width border-right-width border-bottom-width border-left-width"},
    {"border-style", "border-top-style border-right-style border-bottom-style border-left-style"},
    {"border-color", "border-top-color border-right-color border-bottom-color border-left-color"},
    {"background", "background-color background-image background-repeat"},
    {"font", "font-style font-variant font-weight font-size line-height font-family"},
    {"list-style", "list-style-type list-style-position"},
    {"flex", "flex-grow flex-shrink flex-basis"},
    {"flex-flow", "flex-direction flex-wrap"},
    {"gap", "row-gap column-gap"},
    {"text-decoration", "text-decoration-line"},
    {"overflow-x", "overflow"},
    {"overflow-y", "overflow"},
    {"place-items", "align-items"},
};

#define P_CUSTOM (-2)

static int prop_index(const char *name) {
    for (int i = 0; i < NPROPS; i++)
        if (!strcmp(props[i].name, name)) return i;
    for (int i = 0; i < SH_END - SH_MARGIN; i++)
        if (!strcmp(shorthands[i].name, name)) return SH_MARGIN + i;
    if (!strcmp(name, "grid-gap")) return SH_GAP;
    if (!strcmp(name, "grid-row-gap")) return prop_index("row-gap");
    if (!strcmp(name, "grid-column-gap")) return prop_index("column-gap");
    return -1;
}

// --- declarations ------------------------------------------------------------------------

// Parses "a: b; c: d !important" into decls (allocated in `a`)
static int parse_decls(struct arena *a, const char *p, const char *end, struct decl **out) {
    int n = 0, cap = 0;
    struct decl *d = NULL;
    while (p < end) {
        const char *semi = find_at_depth(p, end, ";");
        const char *s = skip_ws(p, semi);
        const char *colon = find_at_depth(s, semi, ":");
        p = semi < end ? semi + 1 : end;
        if (colon >= semi) continue;
        const char *ne = colon;
        while (ne > s && is_ws(ne[-1])) ne--;
        if (ne == s) continue;
        int custom = ne - s > 2 && s[0] == '-' && s[1] == '-';
        char name[64];
        if ((size_t)(ne - s) >= sizeof name) continue;
        for (const char *q = s; q < ne; q++) name[q - s] = custom ? *q : (char)tolower((unsigned char)*q);
        name[ne - s] = 0;
        const char *v = skip_ws(colon + 1, semi);
        const char *ve = semi;
        while (ve > v && is_ws(ve[-1])) ve--;
        int important = 0;
        const char *bang = ve;
        while (bang > v && bang[-1] != '!') bang--;
        if (bang > v) {
            const char *w = skip_ws(bang, ve);
            if (word_eq(w, (size_t)(ve - w), "important")) {
                important = 1;
                ve = bang - 1;
                while (ve > v && is_ws(ve[-1])) ve--;
            }
        }
        int idx = custom ? P_CUSTOM : prop_index(name);
        if (idx == -1 || (ve == v && !custom)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 8;
            struct decl *nd = arena_alloc(a, sizeof *nd * (size_t)cap);
            if (!nd) break;
            if (d) memcpy(nd, d, sizeof *nd * (size_t)n);
            d = nd;
        }
        d[n].prop = (int16_t)idx;
        d[n].important = (uint8_t)important;
        d[n].name = custom ? arena_strndup(a, name, strlen(name)) : NULL;
        d[n].value = arena_strndup(a, v, (size_t)(ve - v));
        n++;
    }
    *out = d;
    return n;
}

// --- numbers and lengths ---------------------------------------------------------------

static int parse_number(const char **pp, const char *end, float *out) {
    const char *p = *pp;
    int neg = 0;
    if (p < end && (*p == '+' || *p == '-')) neg = *p++ == '-';
    double v = 0;
    int digits = 0;
    while (p < end && isdigit((unsigned char)*p)) v = v * 10 + (*p++ - '0'), digits++;
    if (p + 1 < end && *p == '.' && isdigit((unsigned char)p[1])) {
        p++;
        double f = 0.1;
        while (p < end && isdigit((unsigned char)*p)) v += (*p++ - '0') * f, f /= 10, digits++;
    }
    if (!digits) return 0;
    if (p + 1 < end && (*p | 0x20) == 'e' &&
        (isdigit((unsigned char)p[1]) ||
         ((p[1] == '-' || p[1] == '+') && p + 2 < end && isdigit((unsigned char)p[2])))) {
        p++;
        int eneg = 0, ex = 0;
        if (*p == '-' || *p == '+') eneg = *p++ == '-';
        while (p < end && isdigit((unsigned char)*p)) ex = ex * 10 + (*p++ - '0');
        if (ex > 40) ex = 40;
        while (ex-- > 0) v = eneg ? v / 10 : v * 10;
    }
    *out = (float)(neg ? -v : v);
    *pp = p;
    return 1;
}

// What lengths are measured against while computing one property
struct lctx {
    const struct css_engine *e;
    float em;     // font size for em
    float pct_px; // when >= 0, % becomes px of this (font-size, line-height)
};

struct calc_val {
    float px, pct, num;
    int kind; // 0 number, 1 length
};

static int parse_dimension(const struct lctx *c, const char *s, size_t n, struct calc_val *out);
static int calc_expr(const struct lctx *c, const char **pp, const char *end, struct calc_val *out, int depth);

static int calc_factor(const struct lctx *c, const char **pp, const char *end, struct calc_val *out, int depth) {
    const char *p = skip_ws(*pp, end);
    if (depth > 16) return 0;
    if (p < end && *p == '(') {
        p++;
        if (!calc_expr(c, &p, end, out, depth + 1)) return 0;
        p = skip_ws(p, end);
        if (p >= end || *p != ')') return 0;
        *pp = p + 1;
        return 1;
    }
    const char *s = p;
    if (p < end && (*p == '+' || *p == '-')) p++;
    while (p < end && (is_name((unsigned char)*p) || *p == '.' || *p == '%')) p++;
    if (p < end && *p == '(') { // nested calc(), min() ...
        const char *close = find_at_depth(p + 1, end, ")");
        if (close >= end) return 0;
        p = close + 1;
    }
    if (p == s || !parse_dimension(c, s, (size_t)(p - s), out)) return 0;
    *pp = p;
    return 1;
}

static int calc_term(const struct lctx *c, const char **pp, const char *end, struct calc_val *out, int depth) {
    if (!calc_factor(c, pp, end, out, depth)) return 0;
    for (;;) {
        const char *p = skip_ws(*pp, end);
        if (p >= end || (*p != '*' && *p != '/')) return 1;
        char op = *p++;
        struct calc_val r;
        if (!calc_factor(c, &p, end, &r, depth)) return 0;
        if (op == '*') {
            if (r.kind == 0) {
                out->px *= r.num, out->pct *= r.num, out->num *= r.num;
            } else if (out->kind == 0) {
                float k = out->num;
                *out = r;
                out->px *= k;
                out->pct *= k;
            } else {
                return 0;
            }
        } else {
            if (r.kind != 0 || r.num == 0) return 0;
            out->px /= r.num, out->pct /= r.num, out->num /= r.num;
        }
        *pp = p;
    }
}

static int calc_expr(const struct lctx *c, const char **pp, const char *end, struct calc_val *out, int depth) {
    if (!calc_term(c, pp, end, out, depth)) return 0;
    for (;;) {
        const char *p = skip_ws(*pp, end);
        if (p >= end || (*p != '+' && *p != '-')) return 1;
        char op = *p++;
        struct calc_val r;
        if (!calc_term(c, &p, end, &r, depth)) return 0;
        float k = op == '+' ? 1 : -1;
        if (r.kind != out->kind) {
            if (out->kind == 0 && out->num == 0) out->kind = 1;      // 0 + 10px
            else if (!(r.kind == 0 && r.num == 0)) return 0;         // 10px + 0
        }
        out->px += k * r.px, out->pct += k * r.pct, out->num += k * r.num;
        *pp = p;
    }
}

// A number, length, percentage or math function
static int parse_dimension(const struct lctx *c, const char *s, size_t n, struct calc_val *out) {
    memset(out, 0, sizeof *out);
    const char *end = s + n;
    const char *paren = memchr(s, '(', n);
    if (paren && n && end[-1] == ')') {
        size_t fl = (size_t)(paren - s);
        const char *a = paren + 1, *ae = end - 1;
        if (word_eq(s, fl, "calc") || word_eq(s, fl, "-webkit-calc")) {
            if (!calc_expr(c, &a, ae, out, 0)) return 0;
            return skip_ws(a, ae) == ae;
        }
        int is_min = word_eq(s, fl, "min"), is_max = word_eq(s, fl, "max"), is_clamp = word_eq(s, fl, "clamp");
        if (is_min || is_max || is_clamp) {
            struct calc_val v[3];
            int k = 0;
            while (a < ae && k < 3) {
                const char *comma = find_at_depth(a, ae, ",");
                const char *q = a;
                if (!calc_expr(c, &q, comma, &v[k], 1) || skip_ws(q, comma) != comma) return 0;
                k++;
                a = comma < ae ? comma + 1 : ae;
            }
            if (!k || (is_clamp && k != 3)) return 0;
            // percentages can't be compared here: those use their first (or preferred) argument
            int mixed = 0;
            for (int i = 0; i < k; i++) mixed |= v[i].pct != 0;
            if (mixed) {
                *out = v[is_clamp ? 1 : 0];
                return 1;
            }
            if (is_clamp) {
                *out = v[1];
                if (out->px > v[2].px) out->px = v[2].px;
                if (out->px < v[0].px) out->px = v[0].px;
                return 1;
            }
            int pick = 0;
            for (int i = 1; i < k; i++) {
                float x = v[i].kind ? v[i].px : v[i].num, y = v[pick].kind ? v[pick].px : v[pick].num;
                if (is_min ? x < y : x > y) pick = i;
            }
            *out = v[pick];
            return 1;
        }
        return 0;
    }
    float v;
    const char *p = s;
    if (!parse_number(&p, end, &v)) return 0;
    size_t ul = (size_t)(end - p);
    if (!ul) {
        out->num = v;
        return 1;
    }
    out->kind = 1;
    const struct css_engine *e = c->e;
    float k;
    if (word_eq(p, ul, "px")) k = 1;
    else if (word_eq(p, ul, "%")) {
        if (c->pct_px >= 0) out->px = v * c->pct_px / 100;
        else out->pct = v;
        return 1;
    } else if (word_eq(p, ul, "em")) k = c->em;
    else if (word_eq(p, ul, "rem")) k = e->root_fs;
    else if (word_eq(p, ul, "ex") || word_eq(p, ul, "ch")) k = c->em / 2;
    else if (word_eq(p, ul, "pt")) k = 4.0f / 3;
    else if (word_eq(p, ul, "pc")) k = 16;
    else if (word_eq(p, ul, "in")) k = 96;
    else if (word_eq(p, ul, "cm")) k = 96 / 2.54f;
    else if (word_eq(p, ul, "mm")) k = 96 / 25.4f;
    else if (word_eq(p, ul, "q")) k = 96 / 101.6f;
    else if (word_eq(p, ul, "vw") || word_eq(p, ul, "dvw") || word_eq(p, ul, "svw") || word_eq(p, ul, "lvw"))
        k = (float)e->vw / 100;
    else if (word_eq(p, ul, "vh") || word_eq(p, ul, "dvh") || word_eq(p, ul, "svh") || word_eq(p, ul, "lvh"))
        k = (float)e->vh / 100;
    else if (word_eq(p, ul, "vmin")) k = (float)(e->vw < e->vh ? e->vw : e->vh) / 100;
    else if (word_eq(p, ul, "vmax")) k = (float)(e->vw > e->vh ? e->vw : e->vh) / 100;
    else return 0;
    out->px = v * k;
    return 1;
}

// A length token into css_len. 0 when it isn't one.
static int parse_len(const struct lctx *c, const char *s, size_t n, int flags, struct css_len *out) {
    if ((flags & L_AUTO) && word_eq(s, n, "auto")) {
        *out = (struct css_len){0, 0, CSS_LEN_AUTO};
        return 1;
    }
    if ((flags & L_NONE) && word_eq(s, n, "none")) {
        *out = (struct css_len){0, 0, CSS_LEN_NONE};
        return 1;
    }
    struct calc_val v;
    if (!parse_dimension(c, s, n, &v)) return 0;
    if (v.kind == 0 && v.num != 0) return 0; // unitless only for 0
    if (!(flags & L_NEG) && (v.px < 0 || v.pct < 0) && !memchr(s, '(', n)) return 0;
    *out = (struct css_len){v.px, v.pct, CSS_LEN};
    return 1;
}

static int parse_kw(const struct kw *k, const char *s, size_t n, uint8_t *out) {
    for (; k->name; k++)
        if (word_eq(s, n, k->name)) {
            *out = k->v;
            return 1;
        }
    return 0;
}

float css_resolve(struct css_len l, float ref, float fallback) {
    if (l.kind != CSS_LEN) return fallback;
    return l.px + l.pct * ref / 100;
}

// --- @media ------------------------------------------------------------------------

// One "(feature: value)"
static int media_feature(const struct css_engine *e, const char *p, const char *end) {
    p = skip_ws(p, end);
    while (end > p && is_ws(end[-1])) end--;
    const char *colon = find_at_depth(p, end, ":");
    const char *ne = colon;
    while (ne > p && is_ws(ne[-1])) ne--;
    size_t nl = (size_t)(ne - p);
    if (colon >= end) return word_eq(p, nl, "color") || word_eq(p, nl, "hover") || word_eq(p, nl, "pointer");
    const char *v = skip_ws(colon + 1, end);
    size_t vl = (size_t)(end - v);
    struct lctx l = {e, 16, -1};
    struct calc_val cv;
    float px = parse_dimension(&l, v, vl, &cv) ? (cv.kind ? cv.px : cv.num) : -1;
    if (word_eq(p, nl, "min-width")) return e->vw >= px;
    if (word_eq(p, nl, "max-width")) return e->vw <= px;
    if (word_eq(p, nl, "width")) return e->vw == px;
    if (word_eq(p, nl, "min-height")) return e->vh >= px;
    if (word_eq(p, nl, "max-height")) return e->vh <= px;
    if (word_eq(p, nl, "orientation")) return word_eq(v, vl, e->vw > e->vh ? "landscape" : "portrait");
    if (word_eq(p, nl, "prefers-color-scheme")) return word_eq(v, vl, "light");
    if (word_eq(p, nl, "prefers-reduced-motion") || word_eq(p, nl, "prefers-contrast"))
        return word_eq(v, vl, "no-preference");
    if (word_eq(p, nl, "hover") || word_eq(p, nl, "any-hover")) return word_eq(v, vl, "hover");
    if (word_eq(p, nl, "pointer") || word_eq(p, nl, "any-pointer")) return word_eq(v, vl, "fine");
    if (word_eq(p, nl, "min-resolution") || word_eq(p, nl, "min-device-pixel-ratio") ||
        word_eq(p, nl, "-webkit-min-device-pixel-ratio"))
        return px <= 1;
    return 0;
}

// A comma-separated media query list
static int media_eval(const struct css_engine *e, const char *q) {
    const char *end = q + strlen(q);
    if (skip_ws(q, end) == end) return 1;
    for (const char *p = q; p < end;) {
        const char *comma = find_at_depth(p, end, ",");
        int ok = 1, negate = 0, first = 1;
        for (const char *t = skip_ws(p, comma); t < comma; t = skip_ws(t, comma)) {
            if (*t == '(') {
                const char *close = find_at_depth(t + 1, comma, ")");
                ok &= media_feature(e, t + 1, close);
                t = close < comma ? close + 1 : comma;
                first = 0;
                continue;
            }
            const char *w = t;
            while (t < comma && !is_ws(*t) && *t != '(') t++;
            size_t n = (size_t)(t - w);
            if (word_eq(w, n, "not") && first) negate = 1;
            else if (word_eq(w, n, "only") || word_eq(w, n, "and")) continue;
            else if (word_eq(w, n, "screen") || word_eq(w, n, "all")) first = 0;
            else ok = 0, first = 0; // print, speech, or unknown
        }
        if (ok != negate) return 1;
        p = comma < end ? comma + 1 : end;
    }
    return 0;
}

// --- sheet parsing ------------------------------------------------------------------------

static void add_rule(struct css_engine *e, struct selector *sel, struct decl *d, int nd, struct media *m, int origin) {
    if (e->nrules == e->cap) {
        int cap = e->cap ? e->cap * 2 : 64;
        struct rule *r = realloc(e->rules, sizeof *r * (size_t)cap);
        if (!r) return;
        e->rules = r;
        e->cap = cap;
    }
    struct rule *r = &e->rules[e->nrules++];
    r->sel = sel;
    r->d = d;
    r->nd = nd;
    r->media = m;
    r->order = e->order++;
    r->origin = (uint8_t)origin;
}

static struct media *add_media(struct css_engine *e, const char *q, const char *qe, struct media *outer) {
    struct media *m = arena_alloc(&e->mem, sizeof *m);
    if (!m) return NULL;
    if (outer) { // nested @media: both must hold
        size_t a = strlen(outer->query), b = (size_t)(qe - q);
        char *s = arena_alloc(&e->mem, a + b + 8);
        if (!s) return NULL;
        memcpy(s, outer->query, a);
        memcpy(s + a, " and ", 5);
        memcpy(s + a + 5, q, b);
        s[a + 5 + b] = 0;
        m->query = s;
    } else {
        m->query = arena_strndup(&e->mem, q, (size_t)(qe - q));
    }
    if (!m->query) return NULL;
    if (e->nmedia == e->mcap) {
        int cap = e->mcap ? e->mcap * 2 : 8;
        struct media **mm = realloc(e->media, sizeof *mm * (size_t)cap);
        if (!mm) return NULL;
        e->media = mm;
        e->mcap = cap;
    }
    e->media[e->nmedia++] = m;
    m->match = media_eval(e, m->query);
    return m;
}

static int parse_rules(struct css_engine *e, const char *p, const char *end, struct media *m, int origin, int depth) {
    int count = 0;
    while (p < end) {
        p = skip_ws(p, end);
        if (p >= end) break;
        if (end - p >= 4 && !strncmp(p, "<!--", 4)) { p += 4; continue; }
        if (end - p >= 3 && !strncmp(p, "-->", 3)) { p += 3; continue; }
        if (*p == '}' || *p == ';') { p++; continue; }
        if (*p == '@') {
            const char *s = p + 1;
            char *name = read_ident(&e->mem, &s, end, 1);
            const char *stop = find_at_depth(s, end, ";{");
            if (stop >= end || *stop != '{') {
                p = stop < end ? stop + 1 : end; // @import, @charset, @namespace: skipped
                continue;
            }
            const char *body = stop + 1;
            const char *close = find_at_depth(body, end, "}");
            if (name && depth < 8) {
                if (!strcmp(name, "media")) {
                    struct media *mm = add_media(e, s, stop, m);
                    if (mm) count += parse_rules(e, body, close, mm, origin, depth + 1);
                } else if (!strcmp(name, "supports") || !strcmp(name, "layer") || !strcmp(name, "container") ||
                           !strcmp(name, "document") || !strcmp(name, "-moz-document") || !strcmp(name, "scope")) {
                    count += parse_rules(e, body, close, m, origin, depth + 1);
                }
                // @font-face, @keyframes, @page ... are skipped
            }
            p = close < end ? close + 1 : end;
            continue;
        }
        const char *open = find_at_depth(p, end, "{");
        if (open >= end || *open != '{') {
            p = open < end ? open + 1 : end;
            continue;
        }
        const char *close = find_at_depth(open + 1, end, "}");
        struct selector *sel = parse_selector_list(e, p, open, 0);
        if (sel) {
            struct decl *d;
            int nd = parse_decls(&e->mem, open + 1, close, &d);
            if (nd) {
                add_rule(e, sel, d, nd, m, origin);
                count++;
            }
        }
        p = close < end ? close + 1 : end;
    }
    return count;
}

static int add_sheet(struct css_engine *e, const char *text, size_t len, int origin) {
    size_t n;
    char *s = strip_comments(&e->mem, text, len, &n);
    if (!s) return 0;
    return parse_rules(e, s, s + n, NULL, origin, 0);
}

// --- value tokens ----------------------------------------------------------------------

// Next token of a value: a word, a function call with its arguments, a
// string, or one of "," and "/". Returns 0 at the end.
static int next_tok(const char **pp, const char **ts, size_t *tn) {
    const char *p = *pp;
    while (*p && is_ws(*p)) p++;
    if (!*p) return 0;
    const char *s = p;
    if (*p == ',' || *p == '/') {
        p++;
    } else if (*p == '"' || *p == '\'') {
        char q = *p++;
        while (*p && *p != q) p += (*p == '\\' && p[1]) ? 2 : 1;
        if (*p) p++;
    } else {
        int depth = 0;
        while (*p && (depth || (!is_ws(*p) && *p != ',' && *p != '/'))) {
            if (*p == '(') depth++;
            else if (*p == ')' && depth) depth--;
            else if ((*p == '"' || *p == '\'') && depth) {
                char q = *p++;
                while (*p && *p != q) p++;
                if (!*p) break;
            }
            p++;
        }
    }
    *ts = s;
    *tn = (size_t)(p - s);
    *pp = p;
    return 1;
}

static int split(const char *v, const char **ts, size_t *tn, int max) {
    int n = 0;
    const char *s;
    size_t l;
    while (n < max && next_tok(&v, &s, &l)) ts[n] = s, tn[n] = l, n++;
    return n;
}

// --- colours ------------------------------------------------------------------------

// Named colours: "name rrggbb " pairs
static const char named_colors[] =
    "aliceblue f0f8ff antiquewhite faebd7 aqua 00ffff aquamarine 7fffd4 azure f0ffff beige f5f5dc bisque ffe4c4 "
    "black 000000 blanchedalmond ffebcd blue 0000ff blueviolet 8a2be2 brown a52a2a burlywood deb887 "
    "cadetblue 5f9ea0 chartreuse 7fff00 chocolate d2691e coral ff7f50 cornflowerblue 6495ed cornsilk fff8dc "
    "crimson dc143c cyan 00ffff darkblue 00008b darkcyan 008b8b darkgoldenrod b8860b darkgray a9a9a9 "
    "darkgreen 006400 darkgrey a9a9a9 darkkhaki bdb76b darkmagenta 8b008b darkolivegreen 556b2f "
    "darkorange ff8c00 darkorchid 9932cc darkred 8b0000 darksalmon e9967a darkseagreen 8fbc8f "
    "darkslateblue 483d8b darkslategray 2f4f4f darkslategrey 2f4f4f darkturquoise 00ced1 darkviolet 9400d3 "
    "deeppink ff1493 deepskyblue 00bfff dimgray 696969 dimgrey 696969 dodgerblue 1e90ff firebrick b22222 "
    "floralwhite fffaf0 forestgreen 228b22 fuchsia ff00ff gainsboro dcdcdc ghostwhite f8f8ff gold ffd700 "
    "goldenrod daa520 gray 808080 green 008000 greenyellow adff2f grey 808080 honeydew f0fff0 hotpink ff69b4 "
    "indianred cd5c5c indigo 4b0082 ivory fffff0 khaki f0e68c lavender e6e6fa lavenderblush fff0f5 "
    "lawngreen 7cfc00 lemonchiffon fffacd lightblue add8e6 lightcoral f08080 lightcyan e0ffff "
    "lightgoldenrodyellow fafad2 lightgray d3d3d3 lightgreen 90ee90 lightgrey d3d3d3 lightpink ffb6c1 "
    "lightsalmon ffa07a lightseagreen 20b2aa lightskyblue 87cefa lightslategray 778899 lightslategrey 778899 "
    "lightsteelblue b0c4de lightyellow ffffe0 lime 00ff00 limegreen 32cd32 linen faf0e6 magenta ff00ff "
    "maroon 800000 mediumaquamarine 66cdaa mediumblue 0000cd mediumorchid ba55d3 mediumpurple 9370db "
    "mediumseagreen 3cb371 mediumslateblue 7b68ee mediumspringgreen 00fa9a mediumturquoise 48d1cc "
    "mediumvioletred c71585 midnightblue 191970 mintcream f5fffa mistyrose ffe4e1 moccasin ffe4b5 "
    "navajowhite ffdead navy 000080 oldlace fdf5e6 olive 808000 olivedrab 6b8e23 orange ffa500 "
    "orangered ff4500 orchid da70d6 palegoldenrod eee8aa palegreen 98fb98 paleturquoise afeeee "
    "palevioletred db7093 papayawhip ffefd5 peachpuff ffdab9 peru cd853f pink ffc0cb plum dda0dd "
    "powderblue b0e0e6 purple 800080 rebeccapurple 663399 red ff0000 rosybrown bc8f8f royalblue 4169e1 "
    "saddlebrown 8b4513 salmon fa8072 sandybrown f4a460 seagreen 2e8b57 seashell fff5ee sienna a0522d "
    "silver c0c0c0 skyblue 87ceeb slateblue 6a5acd slategray 708090 slategrey 708090 snow fffafa "
    "springgreen 00ff7f steelblue 4682b4 tan d2b48c teal 008080 thistle d8bfd8 tomato ff6347 "
    "turquoise 40e0d0 violet ee82ee wheat f5deb3 white ffffff whitesmoke f5f5f5 yellow ffff00 "
    "yellowgreen 9acd32 "
    // system colours
    "canvas ffffff canvastext 000000 linktext 0000ee visitedtext 551a8b activetext ff0000 buttonface efefef "
    "buttontext 000000 buttonborder 767676 field ffffff fieldtext 000000 highlight 3399ff highlighttext ffffff "
    "graytext 808080 ";

#define CURRENT_COLOR 0x00FFFFFEu // internal marker for currentColor, resolved at the end

static int clamp255(float v) { return v < 0 ? 0 : v > 255 ? 255 : (int)(v + 0.5f); }

static float hue_to_rgb(float p, float q, float t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0f / 6) return p + (q - p) * 6 * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3) return p + (q - p) * (2.0f / 3 - t) * 6;
    return p;
}

static int color_n(const char *s, size_t n, uint32_t *out) {
    while (n && is_ws(*s)) s++, n--;
    while (n && is_ws(s[n - 1])) n--;
    if (!n) return -1;
    if (s[0] == '#') {
        int d[8];
        size_t k = n - 1;
        if (k != 3 && k != 4 && k != 6 && k != 8) return -1;
        for (size_t i = 0; i < k; i++)
            if ((d[i] = hexval(s[1 + i])) < 0) return -1;
        unsigned r, g, b, a = 255;
        if (k <= 4) {
            r = (unsigned)d[0] * 17, g = (unsigned)d[1] * 17, b = (unsigned)d[2] * 17;
            if (k == 4) a = (unsigned)d[3] * 17;
        } else {
            r = (unsigned)(d[0] * 16 + d[1]), g = (unsigned)(d[2] * 16 + d[3]), b = (unsigned)(d[4] * 16 + d[5]);
            if (k == 8) a = (unsigned)(d[6] * 16 + d[7]);
        }
        *out = a << 24 | r << 16 | g << 8 | b;
        return 0;
    }
    const char *paren = memchr(s, '(', n);
    if (paren && s[n - 1] == ')') {
        size_t fl = (size_t)(paren - s);
        int hsl;
        if (word_eq(s, fl, "rgb") || word_eq(s, fl, "rgba")) hsl = 0;
        else if (word_eq(s, fl, "hsl") || word_eq(s, fl, "hsla")) hsl = 1;
        else return -1;
        float v[4] = {0, 0, 0, 1};
        int pct[4] = {0};
        int k = 0;
        const char *p = paren + 1, *end = s + n - 1;
        while (k < 4) {
            while (p < end && (*p == ',' || *p == '/' || is_ws(*p))) p++;
            if (p >= end) break;
            if (end - p >= 4 && !strncasecmp(p, "none", 4)) {
                p += 4;
                v[k++] = 0;
                continue;
            }
            if (!parse_number(&p, end, &v[k])) return -1;
            if (p < end && *p == '%') pct[k] = 1, p++;
            else if (end - p >= 3 && !strncasecmp(p, "deg", 3)) p += 3;
            else if (end - p >= 4 && !strncasecmp(p, "turn", 4)) v[k] *= 360, p += 4;
            else if (end - p >= 3 && !strncasecmp(p, "rad", 3)) v[k] *= 57.29578f, p += 3;
            k++;
        }
        if (k < 3 || skip_ws(p, end) != end) return -1;
        float a = pct[3] ? v[3] / 100 : v[3];
        if (a < 0) a = 0;
        if (a > 1) a = 1;
        int r, g, b;
        if (!hsl) {
            r = clamp255(pct[0] ? v[0] * 2.55f : v[0]);
            g = clamp255(pct[1] ? v[1] * 2.55f : v[1]);
            b = clamp255(pct[2] ? v[2] * 2.55f : v[2]);
        } else {
            float h = v[0] / 360;
            h -= (float)(int)h;
            if (h < 0) h += 1;
            float sat = v[1] / 100, l = v[2] / 100;
            sat = sat < 0 ? 0 : sat > 1 ? 1 : sat;
            l = l < 0 ? 0 : l > 1 ? 1 : l;
            float q = l < 0.5f ? l * (1 + sat) : l + sat - l * sat;
            float pp = 2 * l - q;
            r = clamp255(hue_to_rgb(pp, q, h + 1.0f / 3) * 255);
            g = clamp255(hue_to_rgb(pp, q, h) * 255);
            b = clamp255(hue_to_rgb(pp, q, h - 1.0f / 3) * 255);
        }
        *out = (uint32_t)clamp255(a * 255) << 24 | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
        return 0;
    }
    if (word_eq(s, n, "transparent")) {
        *out = 0;
        return 0;
    }
    if (word_eq(s, n, "currentcolor")) {
        *out = CURRENT_COLOR;
        return 0;
    }
    for (const char *p = named_colors; *p;) {
        const char *ne = strchr(p, ' ');
        if ((size_t)(ne - p) == n && !strncasecmp(p, s, n)) {
            uint32_t rgb = 0;
            for (int i = 1; i <= 6; i++) rgb = rgb << 4 | (uint32_t)hexval(ne[i]);
            *out = 0xFF000000u | rgb;
            return 0;
        }
        p = ne + 8;
    }
    return -1;
}

int css_parse_color(const char *text, uint32_t *out) {
    uint32_t c;
    if (!text || color_n(text, strlen(text), &c) || c == CURRENT_COLOR) return -1;
    *out = c;
    return 0;
}

// --- applying values -------------------------------------------------------------------

static struct css_style initial_style(void) {
    struct css_style s;
    memset(&s, 0, sizeof s);
    s.display = CSS_DISPLAY_INLINE;
    s.font_weight = 400;
    s.font_size = 16;
    s.line_height_mul = 1.2f;
    s.line_height = 16 * 1.2f;
    s.opacity = 1;
    s.color = 0xFF000000u;
    s.width = s.height = s.flex_basis = (struct css_len){0, 0, CSS_LEN_AUTO};
    s.min_width = s.min_height = (struct css_len){0, 0, CSS_LEN_AUTO};
    s.max_width = s.max_height = (struct css_len){0, 0, CSS_LEN_NONE};
    for (int i = 0; i < 4; i++) {
        s.inset[i] = (struct css_len){0, 0, CSS_LEN_AUTO};
        s.border[i].width = 3;
        s.border[i].color = CURRENT_COLOR;
    }
    s.flex_shrink = 1;
    s.z_auto = 1;
    return s;
}

static void copy_field(struct css_style *dst, const struct css_style *src, int p) {
    memcpy((char *)dst + props[p].off, (const char *)src + props[p].off, props[p].size);
    if (props[p].type == T_ZINDEX) dst->z_auto = src->z_auto;
    if (props[p].type == T_FAMILY) dst->font_name = src->font_name;
}

void css_inherit(const struct css_style *parent, struct css_style *out) {
    *out = initial_style();
    if (!parent) return;
    for (int i = 0; i < NPROPS; i++)
        if (props[i].inherited) copy_field(out, parent, i);
    out->vars = parent->vars;
    out->decorations = parent->decorations;
}

struct cctx {
    struct css_engine *e;
    const void *el;
    struct css_style *s;
    const struct css_style *parent;
    struct css_style init;
    int pass; // 0: font-size and color only; 1: everything
};

static int color_prop = -1, font_size_prop = -1;

// "inherit", "initial" and friends for one longhand; 1 when handled
static int apply_global(struct cctx *c, int p, const char *v, size_t n) {
    int inherit;
    if (word_eq(v, n, "inherit")) inherit = 1;
    else if (word_eq(v, n, "initial")) inherit = 0;
    else if (word_eq(v, n, "unset") || word_eq(v, n, "revert") || word_eq(v, n, "revert-layer"))
        inherit = props[p].inherited;
    else return 0;
    copy_field(c->s, inherit && c->parent ? c->parent : &c->init, p);
    return 1;
}

static float bwidth(const char *s, size_t n, const struct lctx *l, int *ok) {
    *ok = 1;
    if (word_eq(s, n, "thin")) return 1;
    if (word_eq(s, n, "medium")) return 3;
    if (word_eq(s, n, "thick")) return 5;
    struct css_len len;
    if (parse_len(l, s, n, 0, &len) && len.pct == 0) return len.px;
    *ok = 0;
    return 0;
}

// The generic family of a font-family list; *first gets the first name
static int family_kind(struct arena *a, const char *v, const char **first) {
    const char *ts[32];
    size_t tn[32];
    int n = split(v, ts, tn, 32);
    *first = NULL;
    for (int i = 0; i < n; i++) {
        if (tn[i] == 1 && ts[i][0] == ',') continue;
        // a name can be several words: take everything up to the comma
        int j = i;
        while (j + 1 < n && !(tn[j + 1] == 1 && ts[j + 1][0] == ',')) j++;
        const char *s = ts[i];
        size_t len = (size_t)(ts[j] + tn[j] - s);
        char low[64];
        size_t k = 0;
        for (size_t q = 0; q < len && k < sizeof low - 1; q++)
            if (s[q] != '"' && s[q] != '\'') low[k++] = (char)tolower((unsigned char)s[q]);
        low[k] = 0;
        if (!*first) *first = arena_strndup(a, low[0] && (*s == '"' || *s == '\'') ? s + 1 : s,
                                            (*s == '"' || *s == '\'') && len >= 2 ? len - 2 : len);
        i = j;
        if (!strcmp(low, "monospace") || !strcmp(low, "ui-monospace")) return CSS_FAMILY_MONO;
        if (!strcmp(low, "serif") || !strcmp(low, "ui-serif")) return CSS_FAMILY_SERIF;
        if (!strcmp(low, "sans-serif") || !strcmp(low, "system-ui") || !strcmp(low, "ui-sans-serif") ||
            !strcmp(low, "-apple-system") || !strcmp(low, "cursive") || !strcmp(low, "fantasy"))
            return CSS_FAMILY_SANS;
        // well-known names
        if (strstr(low, "mono") || strstr(low, "courier") || strstr(low, "consolas") || strstr(low, "menlo") ||
            strstr(low, "monaco") || strstr(low, "code"))
            return CSS_FAMILY_MONO;
        if (strstr(low, "sans") || strstr(low, "arial") || strstr(low, "helvetica") || strstr(low, "verdana") ||
            strstr(low, "segoe") || strstr(low, "roboto") || strstr(low, "tahoma") || strstr(low, "inter"))
            return CSS_FAMILY_SANS;
        if (strstr(low, "times") || strstr(low, "georgia") || strstr(low, "garamond") ||
            strstr(low, "palatino") || strstr(low, "cambria") || strstr(low, "baskerville") || strstr(low, "serif"))
            return CSS_FAMILY_SERIF;
    }
    return CSS_FAMILY_SANS;
}

static float font_size_value(const struct cctx *c, const char *s, size_t n, int *ok) {
    static const struct { const char *n; float px; } sizes[] = {
        {"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24},
        {"xx-large", 32}, {"xxx-large", 48},
    };
    float pfs = c->parent ? c->parent->font_size : 16;
    *ok = 1;
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++)
        if (word_eq(s, n, sizes[i].n)) return sizes[i].px;
    if (word_eq(s, n, "smaller")) return pfs / 1.2f;
    if (word_eq(s, n, "larger")) return pfs * 1.2f;
    struct lctx l = {c->e, pfs, pfs};
    struct css_len len;
    if (parse_len(&l, s, n, 0, &len)) return len.px;
    *ok = 0;
    return 0;
}

static void line_height_value(const struct cctx *c, const char *s, size_t n, struct css_style *out) {
    if (word_eq(s, n, "normal")) {
        out->line_height_mul = 1.2f;
        return;
    }
    struct lctx l = {c->e, c->s->font_size, c->s->font_size};
    struct calc_val v;
    if (!parse_dimension(&l, s, n, &v)) return;
    if (v.kind == 0) {
        if (v.num < 0) return;
        out->line_height_mul = v.num;
    } else {
        if (v.px < 0) return;
        out->line_height = v.px;
        out->line_height_mul = 0;
    }
}

// content: "text" attr(x) open-quote ... -> one string
static const char *content_value(struct cctx *c, const char *v) {
    const char *ts[32];
    size_t tn[32];
    int n = split(v, ts, tn, 32);
    if (n == 1 && (word_eq(ts[0], tn[0], "none") || word_eq(ts[0], tn[0], "normal"))) return NULL;
    size_t cap = 1;
    for (int i = 0; i < n; i++) cap += tn[i] * 4 + 8;
    const char *attrs[32] = {0};
    for (int i = 0; i < n; i++)
        if (tn[i] > 6 && !strncasecmp(ts[i], "attr(", 5) && ts[i][tn[i] - 1] == ')' && c->el) {
            char name[64];
            const char *a = skip_ws(ts[i] + 5, ts[i] + tn[i] - 1), *ae = ts[i] + tn[i] - 1;
            while (ae > a && is_ws(ae[-1])) ae--;
            size_t l = (size_t)(ae - a);
            if (l >= sizeof name) continue;
            for (size_t k = 0; k < l; k++) name[k] = (char)tolower((unsigned char)a[k]);
            name[l] = 0;
            attrs[i] = c->e->dom.attr(c->el, name);
            if (attrs[i]) cap += strlen(attrs[i]);
        }
    char *out = arena_alloc(&c->e->computed, cap);
    if (!out) return NULL;
    size_t j = 0;
    for (int i = 0; i < n; i++) {
        const char *s = ts[i];
        size_t l = tn[i];
        const char *add = NULL;
        if (*s == '"' || *s == '\'') {
            const char *p = s;
            add = read_string(&c->e->computed, &p, s + l);
        } else if (word_eq(s, l, "open-quote") || word_eq(s, l, "close-quote")) {
            add = "\"";
        } else if (attrs[i]) {
            add = attrs[i];
        } else if (tn[i] == 1 && *s == '/') {
            break; // alternative text follows
        }
        if (add) {
            size_t al = strlen(add);
            if (j + al < cap) memcpy(out + j, add, al), j += al;
        }
    }
    out[j] = 0;
    return out;
}

static void apply_longhand(struct cctx *c, int p, const char *v) {
    if (p < 0 || p >= NPROPS) return;
    if (c->pass == 0 && p != font_size_prop && p != color_prop) return;
    size_t vl = strlen(v);
    while (vl && is_ws(*v)) v++, vl--;
    while (vl && is_ws(v[vl - 1])) vl--;
    if (!vl || apply_global(c, p, v, vl)) return;
    const struct prop *pr = &props[p];
    struct css_style *s = c->s;
    struct lctx l = {c->e, s->font_size, -1};
    void *f = (char *)s + pr->off;
    int ok;
    switch (pr->type) {
    case T_KW: {
        uint8_t k;
        if (parse_kw(pr->kw, v, vl, &k)) *(uint8_t *)f = k;
        break;
    }
    case T_LEN: {
        struct css_len len;
        if (parse_len(&l, v, vl, pr->flags, &len)) *(struct css_len *)f = len;
        break;
    }
    case T_PXLEN:
    case T_GAP: {
        struct css_len len;
        if (pr->type == T_GAP && word_eq(v, vl, "normal")) *(float *)f = 0;
        else if (parse_len(&l, v, vl, 0, &len)) *(float *)f = len.px;
        break;
    }
    case T_COLOR: {
        uint32_t col;
        if (color_n(v, vl, &col) == 0) {
            if (col == CURRENT_COLOR && p == color_prop) col = c->parent ? c->parent->color : c->init.color;
            *(uint32_t *)f = col;
        }
        break;
    }
    case T_FONT_SIZE: {
        float px = font_size_value(c, v, vl, &ok);
        if (ok && px >= 0) s->font_size = px;
        break;
    }
    case T_LINE_HEIGHT:
        line_height_value(c, v, vl, s);
        break;
    case T_WEIGHT: {
        float pw = c->parent ? c->parent->font_weight : 400;
        float w = -1;
        if (word_eq(v, vl, "normal")) w = 400;
        else if (word_eq(v, vl, "bold")) w = 700;
        else if (word_eq(v, vl, "bolder")) w = pw < 350 ? 400 : pw < 550 ? 700 : 900;
        else if (word_eq(v, vl, "lighter")) w = pw < 550 ? 100 : pw < 750 ? 400 : 700;
        else {
            const char *q = v;
            float n;
            if (parse_number(&q, v + vl, &n) && q == v + vl && n >= 1 && n <= 1000) w = n;
        }
        if (w > 0) s->font_weight = (uint16_t)w;
        break;
    }
    case T_SPACING: {
        struct css_len len;
        if (word_eq(v, vl, "normal")) *(float *)f = 0;
        else if (parse_len(&l, v, vl, L_NEG, &len)) *(float *)f = len.px;
        break;
    }
    case T_BWIDTH: {
        float w = bwidth(v, vl, &l, &ok);
        if (ok && w >= 0) *(float *)f = w;
        break;
    }
    case T_NUM: {
        const char *q = v;
        float n;
        if (parse_number(&q, v + vl, &n) && q == v + vl && n >= 0) *(float *)f = n;
        break;
    }
    case T_OPACITY: {
        const char *q = v;
        float n;
        if (parse_number(&q, v + vl, &n)) {
            if (q < v + vl && *q == '%') n /= 100, q++;
            if (q == v + vl) *(float *)f = n < 0 ? 0 : n > 1 ? 1 : n;
        }
        break;
    }
    case T_ZINDEX:
    case T_INT: {
        if (pr->type == T_ZINDEX && word_eq(v, vl, "auto")) {
            s->z_auto = 1;
            s->z_index = 0;
            break;
        }
        const char *q = v;
        float n;
        if (parse_number(&q, v + vl, &n) && q == v + vl && n == (float)(int)n) {
            *(int *)f = (int)n;
            if (pr->type == T_ZINDEX) s->z_auto = 0;
        }
        break;
    }
    case T_URL:
        if (word_eq(v, vl, "none")) {
            s->background_image = NULL;
        } else if (vl > 5 && !strncasecmp(v, "url(", 4) && v[vl - 1] == ')') {
            const char *a = skip_ws(v + 4, v + vl - 1), *ae = v + vl - 1;
            while (ae > a && is_ws(ae[-1])) ae--;
            if (a < ae && (*a == '"' || *a == '\'')) {
                const char *q = a;
                s->background_image = read_string(&c->e->computed, &q, ae);
            } else {
                s->background_image = arena_strndup(&c->e->computed, a, (size_t)(ae - a));
            }
        }
        break;
    case T_CONTENT:
        s->content = content_value(c, v);
        break;
    case T_FAMILY:
        s->family = (uint8_t)family_kind(&c->e->computed, v, &s->font_name);
        break;
    case T_RADIUS: {
        const char *ts[1];
        size_t tn[1];
        struct css_len len;
        if (split(v, ts, tn, 1) == 1 && parse_len(&l, ts[0], tn[0], 0, &len)) s->border_radius = len.px;
        break;
    }
    case T_DECOR: {
        const char *ts[8];
        size_t tn[8];
        int n = split(v, ts, tn, 8);
        uint8_t d = 0;
        int any = 0;
        for (int i = 0; i < n; i++) {
            if (word_eq(ts[i], tn[i], "underline")) d |= CSS_UNDERLINE, any = 1;
            else if (word_eq(ts[i], tn[i], "overline")) d |= CSS_OVERLINE, any = 1;
            else if (word_eq(ts[i], tn[i], "line-through")) d |= CSS_LINE_THROUGH, any = 1;
            else if (word_eq(ts[i], tn[i], "none")) any = 1;
        }
        if (any) s->decoration = d;
        break;
    }
    }
}

// Copies token `i` into buf; 0 when it doesn't fit
static int tok_copy(char *buf, size_t cap, const char *s, size_t n) {
    if (n >= cap) return 0;
    memcpy(buf, s, n);
    buf[n] = 0;
    return 1;
}

static void apply_named(struct cctx *c, const char *name, const char *v) { apply_longhand(c, prop_index(name), v); }

// 1 to 4 values for top, right, bottom, left
static void set_sides(struct cctx *c, const char *const names[4], const char *v) {
    const char *ts[5];
    size_t tn[5];
    int n = split(v, ts, tn, 5);
    if (n < 1 || n > 4) return;
    static const int pick[4][4] = {{0, 0, 0, 0}, {0, 1, 0, 1}, {0, 1, 2, 1}, {0, 1, 2, 3}};
    char buf[4][128];
    for (int i = 0; i < 4; i++)
        if (!tok_copy(buf[i], sizeof buf[i], ts[pick[n - 1][i]], tn[pick[n - 1][i]])) return;
    for (int i = 0; i < 4; i++) apply_named(c, names[i], buf[i]);
}

// "1px solid red" in any order
static void apply_border_side(struct cctx *c, int side, const char *v) {
    static const char *const w[4] = {"border-top-width", "border-right-width", "border-bottom-width", "border-left-width"};
    static const char *const st[4] = {"border-top-style", "border-right-style", "border-bottom-style", "border-left-style"};
    static const char *const co[4] = {"border-top-color", "border-right-color", "border-bottom-color", "border-left-color"};
    const char *ts[8];
    size_t tn[8];
    int n = split(v, ts, tn, 8);
    char width[64] = "medium", style[32] = "none", color[128] = "currentcolor";
    struct lctx l = {c->e, c->s->font_size, -1};
    for (int i = 0; i < n; i++) {
        uint8_t k;
        uint32_t col;
        int ok;
        if (parse_kw(kw_border_style, ts[i], tn[i], &k)) ok = tok_copy(style, sizeof style, ts[i], tn[i]);
        else if (bwidth(ts[i], tn[i], &l, &ok), ok) ok = tok_copy(width, sizeof width, ts[i], tn[i]);
        else if (color_n(ts[i], tn[i], &col) == 0) ok = tok_copy(color, sizeof color, ts[i], tn[i]);
        else ok = 0;
        if (!ok) return; // invalid: the whole declaration is ignored
    }
    apply_named(c, w[side], width);
    apply_named(c, st[side], style);
    apply_named(c, co[side], color);
}

static void apply_font(struct cctx *c, const char *v) {
    const char *ts[32];
    size_t tn[32];
    int n = split(v, ts, tn, 32);
    static const char *const system_fonts[] = {"caption", "icon", "menu", "message-box", "small-caption", "status-bar"};
    for (unsigned i = 0; n == 1 && i < sizeof system_fonts / sizeof *system_fonts; i++)
        if (word_eq(ts[0], tn[0], system_fonts[i])) {
            apply_named(c, "font-family", "sans-serif");
            return;
        }
    char style[16] = "normal", variant[16] = "normal", weight[16] = "normal", size[64] = "", lh[64] = "normal";
    int i = 0;
    for (; i < n; i++) {
        uint8_t k;
        const char *s = ts[i];
        size_t l = tn[i];
        int ok;
        if (word_eq(s, l, "normal")) continue;
        if (parse_kw(kw_font_style, s, l, &k)) { tok_copy(style, sizeof style, s, l); continue; }
        if (parse_kw(kw_font_variant, s, l, &k)) { tok_copy(variant, sizeof variant, s, l); continue; }
        if (word_eq(s, l, "bold") || word_eq(s, l, "bolder") || word_eq(s, l, "lighter") ||
            (l == 3 && isdigit((unsigned char)s[0]) && s[1] == '0' && s[2] == '0')) {
            tok_copy(weight, sizeof weight, s, l);
            continue;
        }
        if (word_eq(s, l, "condensed") || word_eq(s, l, "expanded") || word_eq(s, l, "semi-condensed") ||
            word_eq(s, l, "semi-expanded"))
            continue;
        font_size_value(c, s, l, &ok);
        if (!ok || !tok_copy(size, sizeof size, s, l)) return;
        i++;
        break;
    }
    if (!size[0]) return;
    if (i < n && tn[i] == 1 && ts[i][0] == '/') {
        if (i + 1 >= n || !tok_copy(lh, sizeof lh, ts[i + 1], tn[i + 1])) return;
        i += 2;
    }
    if (i >= n) return; // the family is required
    apply_named(c, "font-size", size);
    if (c->pass == 0) return;
    apply_named(c, "font-style", style);
    apply_named(c, "font-variant", variant);
    apply_named(c, "font-weight", weight);
    apply_named(c, "line-height", lh);
    apply_named(c, "font-family", ts[i]);
}

static void apply_background(struct cctx *c, const char *v) {
    // the colour is in the last layer; layers are split by commas
    const char *last = v, *end = v + strlen(v);
    for (const char *p = v;;) {
        const char *comma = find_at_depth(p, end, ",");
        if (comma >= end) break;
        last = p = comma + 1;
    }
    const char *ts[16];
    size_t tn[16];
    int n = split(last, ts, tn, 16);
    char color[128] = "transparent", image[512] = "none", repeat[16] = "repeat";
    uint32_t col;
    uint8_t k;
    const char *gradient = NULL;
    for (int i = 0; i < n; i++) {
        if (color_n(ts[i], tn[i], &col) == 0) tok_copy(color, sizeof color, ts[i], tn[i]);
        else if (tn[i] > 4 && !strncasecmp(ts[i], "url(", 4)) tok_copy(image, sizeof image, ts[i], tn[i]);
        else if (parse_kw(kw_bg_repeat, ts[i], tn[i], &k)) tok_copy(repeat, sizeof repeat, ts[i], tn[i]);
        else if (memchr(ts[i], '(', tn[i]) && strstr(ts[i], "gradient(") && strstr(ts[i], "gradient(") < ts[i] + tn[i])
            gradient = ts[i];
        // positions and sizes are ignored
    }
    // a gradient and no colour: use the gradient's first colour so the box isn't blank
    if (gradient && !strcmp(color, "transparent")) {
        const char *g = strchr(gradient, '(') + 1;
        const char *ge = find_at_depth(g, g + strlen(g), ")");
        for (const char *p = g; p < ge;) {
            const char *comma = find_at_depth(p, ge, ",");
            char part[128];
            const char *pts[4];
            size_t ptn[4];
            if (tok_copy(part, sizeof part, p, (size_t)(comma - p))) {
                int pn = split(part, pts, ptn, 4);
                if (pn && color_n(pts[0], ptn[0], &col) == 0) {
                    tok_copy(color, sizeof color, pts[0], ptn[0]);
                    break;
                }
            }
            p = comma < ge ? comma + 1 : ge;
        }
    }
    apply_named(c, "background-color", color);
    apply_named(c, "background-image", image);
    apply_named(c, "background-repeat", repeat);
}

static void apply_flex(struct cctx *c, const char *v) {
    const char *ts[4];
    size_t tn[4];
    int n = split(v, ts, tn, 4);
    const char *grow = "1", *shrink = "1", *basis = "0px";
    char b[3][64];
    if (n == 1 && word_eq(ts[0], tn[0], "none")) grow = "0", shrink = "0", basis = "auto";
    else if (n == 1 && word_eq(ts[0], tn[0], "auto")) basis = "auto";
    else {
        int nums = 0;
        for (int i = 0; i < n && i < 3; i++) {
            const char *q = ts[i];
            float f;
            if (!tok_copy(b[i], sizeof b[i], ts[i], tn[i])) return;
            if (parse_number(&q, ts[i] + tn[i], &f) && q == ts[i] + tn[i] && nums < 2) {
                if (nums++) shrink = b[i];
                else grow = b[i];
            } else {
                basis = b[i];
            }
        }
    }
    apply_named(c, "flex-grow", grow);
    apply_named(c, "flex-shrink", shrink);
    apply_named(c, "flex-basis", basis);
}

static void apply_list_style(struct cctx *c, const char *v) {
    const char *ts[3];
    size_t tn[3];
    int n = split(v, ts, tn, 3);
    char buf[64];
    for (int i = 0; i < n; i++) {
        uint8_t k;
        if (!tok_copy(buf, sizeof buf, ts[i], tn[i])) continue;
        if (parse_kw(kw_list_position, ts[i], tn[i], &k)) apply_named(c, "list-style-position", buf);
        else if (parse_kw(kw_list_style, ts[i], tn[i], &k)) apply_named(c, "list-style-type", buf);
    }
}

static int is_global(const char *v) {
    while (is_ws(*v)) v++;
    size_t n = strlen(v);
    while (n && is_ws(v[n - 1])) n--;
    return word_eq(v, n, "inherit") || word_eq(v, n, "initial") || word_eq(v, n, "unset") ||
           word_eq(v, n, "revert") || word_eq(v, n, "revert-layer");
}

static void apply_decl(struct cctx *c, int prop, const char *v) {
    if (prop < SH_MARGIN) {
        apply_longhand(c, prop, v);
        return;
    }
    if (c->pass == 0 && prop != SH_FONT) return;
    if (is_global(v)) {
        char names[400];
        strncpy(names, shorthands[prop - SH_MARGIN].longhands, sizeof names - 1);
        names[sizeof names - 1] = 0;
        for (char *t = names; *t;) {
            char *sp = strchr(t, ' ');
            if (sp) *sp = 0;
            apply_named(c, t, v);
            if (!sp) break;
            t = sp + 1;
        }
        return;
    }
    static const char *const margin[4] = {"margin-top", "margin-right", "margin-bottom", "margin-left"};
    static const char *const padding[4] = {"padding-top", "padding-right", "padding-bottom", "padding-left"};
    static const char *const inset[4] = {"top", "right", "bottom", "left"};
    static const char *const bw[4] = {"border-top-width", "border-right-width", "border-bottom-width", "border-left-width"};
    static const char *const bs[4] = {"border-top-style", "border-right-style", "border-bottom-style", "border-left-style"};
    static const char *const bc[4] = {"border-top-color", "border-right-color", "border-bottom-color", "border-left-color"};
    const char *ts[3];
    size_t tn[3];
    char a[64], b[64];
    int n;
    switch (prop) {
    case SH_MARGIN: set_sides(c, margin, v); break;
    case SH_PADDING: set_sides(c, padding, v); break;
    case SH_INSET: set_sides(c, inset, v); break;
    case SH_BORDER_WIDTH: set_sides(c, bw, v); break;
    case SH_BORDER_STYLE: set_sides(c, bs, v); break;
    case SH_BORDER_COLOR: set_sides(c, bc, v); break;
    case SH_BORDER:
        for (int i = 0; i < 4; i++) apply_border_side(c, i, v);
        break;
    case SH_BORDER_TOP: case SH_BORDER_RIGHT: case SH_BORDER_BOTTOM: case SH_BORDER_LEFT:
        apply_border_side(c, prop - SH_BORDER_TOP, v);
        break;
    case SH_BACKGROUND: apply_background(c, v); break;
    case SH_FONT: apply_font(c, v); break;
    case SH_LIST_STYLE: apply_list_style(c, v); break;
    case SH_FLEX: apply_flex(c, v); break;
    case SH_FLEX_FLOW:
        n = split(v, ts, tn, 3);
        for (int i = 0; i < n && i < 2; i++) {
            uint8_t k;
            if (!tok_copy(a, sizeof a, ts[i], tn[i])) return;
            apply_named(c, parse_kw(kw_flex_direction, ts[i], tn[i], &k) ? "flex-direction" : "flex-wrap", a);
        }
        break;
    case SH_GAP:
        n = split(v, ts, tn, 3);
        if (n < 1 || n > 2 || !tok_copy(a, sizeof a, ts[0], tn[0]) || !tok_copy(b, sizeof b, ts[n - 1], tn[n - 1]))
            return;
        apply_named(c, "row-gap", a);
        apply_named(c, "column-gap", b);
        break;
    case SH_TEXT_DECORATION: apply_named(c, "text-decoration-line", v); break;
    case SH_OVERFLOW_X: case SH_OVERFLOW_Y: {
        // one field for both: the more clipping value wins
        uint8_t k;
        n = split(v, ts, tn, 1);
        if (n == 1 && parse_kw(kw_overflow, ts[0], tn[0], &k) && k > c->s->overflow) c->s->overflow = k;
        break;
    }
    case SH_PLACE_ITEMS:
        n = split(v, ts, tn, 1);
        if (n == 1 && tok_copy(a, sizeof a, ts[0], tn[0])) apply_named(c, "align-items", a);
        break;
    }
}

// --- var() ---------------------------------------------------------------------------

static const char *find_var(const struct css_var *v, const char *name, size_t n) {
    for (; v; v = v->next)
        if (strlen(v->name) == n && !strncmp(v->name, name, n)) return v->value;
    return NULL;
}

struct sbuf {
    char *p;
    size_t n, cap;
};

static int sb_add(struct sbuf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 2;
        char *p = realloc(b->p, cap);
        if (!p) return 0;
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
    return 1;
}

static int subst_into(const struct css_var *vars, const char *v, const char *end, struct sbuf *out, int depth) {
    if (depth > 16) return 0;
    while (v < end) {
        const char *hit = NULL;
        for (const char *q = v; q + 4 <= end; q++)
            if (!strncasecmp(q, "var(", 4) && (q == v || !is_name((unsigned char)q[-1]))) {
                hit = q;
                break;
            }
        if (!hit) return sb_add(out, v, (size_t)(end - v));
        if (!sb_add(out, v, (size_t)(hit - v))) return 0;
        const char *a = hit + 4;
        const char *close = find_at_depth(a, end, ")");
        if (close >= end) return 0;
        const char *comma = find_at_depth(a, close, ",");
        const char *ns = skip_ws(a, comma), *ne = comma;
        while (ne > ns && is_ws(ne[-1])) ne--;
        const char *val = find_var(vars, ns, (size_t)(ne - ns));
        if (val) {
            if (!subst_into(vars, val, val + strlen(val), out, depth + 1)) return 0;
        } else if (comma < close) {
            if (!subst_into(vars, comma + 1, close, out, depth + 1)) return 0;
        } else {
            return 0; // missing variable, no fallback
        }
        v = close + 1;
    }
    return 1;
}

// The value with var(--x, fallback) replaced; NULL when that fails (the
// declaration is then ignored)
static const char *subst_vars(struct cctx *c, const char *v) {
    if (!strstr(v, "var(") && !strstr(v, "VAR(")) return v;
    struct sbuf b = {0};
    const char *r = NULL;
    if (subst_into(c->s->vars, v, v + strlen(v), &b, 0) && b.p) r = arena_strndup(&c->e->computed, b.p, b.n);
    free(b.p);
    return r;
}

// --- presentational attributes ---------------------------------------------------------

// Appends "prop: value;" (value cut at characters that would end the declaration).
// With `len`, a bare number gets "px".
static void hint(char *buf, size_t cap, size_t *j, const char *prop, const char *v, int len) {
    char val[128];
    size_t k = 0;
    while (*v && is_ws(*v)) v++;
    for (; *v && k < sizeof val - 3 && !strchr(";{}!\\\"'", *v); v++) val[k++] = *v;
    while (k && is_ws(val[k - 1])) k--;
    if (!k) return;
    int number = 1;
    for (size_t i = 0; i < k; i++)
        if (!isdigit((unsigned char)val[i]) && val[i] != '.') number = 0;
    if (len && number) val[k++] = 'p', val[k++] = 'x';
    val[k] = 0;
    size_t pl = strlen(prop);
    if (*j + pl + k + 3 >= cap) return;
    memcpy(buf + *j, prop, pl);
    *j += pl;
    buf[(*j)++] = ':';
    memcpy(buf + *j, val, k);
    *j += k;
    buf[(*j)++] = ';';
    buf[*j] = 0;
}

static int tag_in(const char *tag, const char *list) {
    size_t n = strlen(tag);
    for (const char *p = list; *p;) {
        const char *e = strchr(p, ' ');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == n && !strncmp(p, tag, n)) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

static void hints(struct css_engine *e, const void *el, char *buf, size_t cap) {
    const struct css_dom *d = &e->dom;
    const char *tag = d->tag(el);
    size_t j = 0;
    buf[0] = 0;
    if (!tag) return;
    const char *v;
    int table_like = tag_in(tag, "table td th tr tbody thead tfoot");
    if ((v = d->attr(el, "bgcolor")) && (table_like || !strcmp(tag, "body"))) hint(buf, cap, &j, "background-color", v, 0);
    if ((v = d->attr(el, "background")) && (table_like || !strcmp(tag, "body"))) {
        char u[160] = "url(";
        size_t k = 4;
        for (; *v && k < sizeof u - 2 && !strchr("();{}\"' ", *v); v++) u[k++] = *v;
        u[k++] = ')';
        u[k] = 0;
        hint(buf, cap, &j, "background-image", u, 0);
    }
    if ((v = d->attr(el, "color")) && !strcmp(tag, "font")) hint(buf, cap, &j, "color", v, 0);
    if ((v = d->attr(el, "text")) && !strcmp(tag, "body")) hint(buf, cap, &j, "color", v, 0);
    if ((v = d->attr(el, "face")) && !strcmp(tag, "font")) hint(buf, cap, &j, "font-family", v, 0);
    if ((v = d->attr(el, "size")) && !strcmp(tag, "font")) {
        static const char *const sizes[] = {"x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large"};
        int n = atoi(*v == '+' ? v + 1 : v);
        if (*v == '+' || *v == '-') n += 3;
        n = n < 1 ? 1 : n > 7 ? 7 : n;
        hint(buf, cap, &j, "font-size", sizes[n - 1], 0);
    }
    if ((v = d->attr(el, "align"))) {
        if (tag_in(tag, "img iframe object embed video")) {
            if (!strcasecmp(v, "left") || !strcasecmp(v, "right")) hint(buf, cap, &j, "float", v, 0);
            else if (!strcasecmp(v, "middle") || !strcasecmp(v, "top") || !strcasecmp(v, "bottom"))
                hint(buf, cap, &j, "vertical-align", v, 0);
        } else if (!strcmp(tag, "table")) {
            if (!strcasecmp(v, "left") || !strcasecmp(v, "right")) hint(buf, cap, &j, "float", v, 0);
            else if (!strcasecmp(v, "center")) hint(buf, cap, &j, "margin-left", "auto", 0), hint(buf, cap, &j, "margin-right", "auto", 0);
        } else if (tag_in(tag, "div p h1 h2 h3 h4 h5 h6 td th tr tbody thead tfoot caption legend center")) {
            hint(buf, cap, &j, "text-align", v, 0);
        }
    }
    if ((v = d->attr(el, "valign")) && table_like) hint(buf, cap, &j, "vertical-align", v, 0);
    if (tag_in(tag, "img table td th col canvas video iframe embed object hr")) {
        if ((v = d->attr(el, "width"))) hint(buf, cap, &j, "width", v, 1);
        if ((v = d->attr(el, "height")) && strcmp(tag, "hr")) hint(buf, cap, &j, "height", v, 1);
    }
    if ((v = d->attr(el, "border")) && (!strcmp(tag, "table") || !strcmp(tag, "img"))) {
        int n = *v ? atoi(v) : 1;
        if (n > 0 && n < 100) {
            char b[32];
            b[0] = (char)(n >= 10 ? '0' + n / 10 : '0' + n);
            b[1] = (char)(n >= 10 ? '0' + n % 10 : 0);
            b[2] = 0;
            strcat(b, strcmp(tag, "img") ? "px outset gray" : "px solid");
            hint(buf, cap, &j, "border", b, 0);
        }
    }
    if ((v = d->attr(el, "cellspacing")) && !strcmp(tag, "table")) hint(buf, cap, &j, "border-spacing", v, 1);
    if (tag_in(tag, "td th")) {
        // cellpadding and border on the enclosing table
        const void *t = d->parent(el);
        while (t && d->tag(t) && strcmp(d->tag(t), "table")) t = d->parent(t);
        if (t) {
            if ((v = d->attr(t, "cellpadding"))) hint(buf, cap, &j, "padding", v, 1);
            const char *b = d->attr(t, "border");
            if (b && (*b == 0 || atoi(b) > 0)) hint(buf, cap, &j, "border", "1px inset gray", 0);
        }
        if (d->attr(el, "nowrap")) hint(buf, cap, &j, "white-space", "nowrap", 0);
    }
}

// --- the cascade -------------------------------------------------------------------------

struct match {
    uint64_t key;
    const struct decl *d;
};

struct matches {
    struct match *m;
    int n, cap;
};

static void push_match(struct matches *ms, uint64_t key, const struct decl *d) {
    if (ms->n == ms->cap) {
        int cap = ms->cap ? ms->cap * 2 : 64;
        struct match *m = realloc(ms->m, sizeof *m * (size_t)cap);
        if (!m) return;
        ms->m = m;
        ms->cap = cap;
    }
    ms->m[ms->n++] = (struct match){key, d};
}

static int cmp_match(const void *a, const void *b) {
    uint64_t x = ((const struct match *)a)->key, y = ((const struct match *)b)->key;
    return x < y ? -1 : x > y;
}

// Origins: 0 user agent, 1 presentational hints, 2 author, 3 style attribute.
// Ranks, lowest first: UA, hints, author, style attribute, author
// !important, style attribute !important, UA !important.
static void add_decls(struct matches *ms, const struct decl *d, int nd, int origin, uint32_t spec, uint32_t order) {
    for (int i = 0; i < nd; i++) {
        int rank;
        if (origin == 0) rank = d[i].important ? 6 : 0;
        else if (origin == 1) rank = 1;
        else if (origin == 2) rank = d[i].important ? 4 : 2;
        else rank = d[i].important ? 5 : 3;
        uint64_t key = (uint64_t)rank << 56 | (uint64_t)(spec & 0xFFFFFF) << 32 | (order + (uint32_t)i);
        push_match(ms, key, &d[i]);
    }
}

static void collect(struct css_engine *e, const void *el, int pseudo, struct matches *ms) {
    for (int i = 0; i < e->nrules; i++) {
        const struct rule *r = &e->rules[i];
        if (r->media && !r->media->match) continue;
        uint32_t best = 0;
        int hit = 0;
        for (const struct selector *s = r->sel; s; s = s->next) {
            if (s->pseudo != pseudo || (hit && s->spec <= best)) continue;
            if (match_complex(e, s, s->n - 1, el)) {
                hit = 1;
                best = s->spec;
            }
        }
        // declarations of one rule get consecutive numbers after the rule's
        if (hit) add_decls(ms, r->d, r->nd, r->origin, best, r->order << 10);
    }
}

static uint8_t blockify(uint8_t d) {
    switch (d) {
    case CSS_DISPLAY_INLINE_TABLE: return CSS_DISPLAY_TABLE;
    case CSS_DISPLAY_INLINE_FLEX: return CSS_DISPLAY_FLEX;
    case CSS_DISPLAY_INLINE_GRID: return CSS_DISPLAY_GRID;
    case CSS_DISPLAY_INLINE: case CSS_DISPLAY_INLINE_BLOCK: case CSS_DISPLAY_TABLE_ROW:
    case CSS_DISPLAY_TABLE_CELL: case CSS_DISPLAY_TABLE_ROW_GROUP: case CSS_DISPLAY_TABLE_HEADER_GROUP:
    case CSS_DISPLAY_TABLE_FOOTER_GROUP: case CSS_DISPLAY_TABLE_COLUMN: case CSS_DISPLAY_TABLE_COLUMN_GROUP:
    case CSS_DISPLAY_TABLE_CAPTION: return CSS_DISPLAY_BLOCK;
    }
    return d;
}

static int compute(struct css_engine *e, const void *el, const struct css_style *parent, struct css_style *out,
                   int pseudo) {
    if (color_prop < 0) {
        color_prop = prop_index("color");
        font_size_prop = prop_index("font-size");
    }
    struct matches ms = {0};
    collect(e, el, pseudo, &ms);
    if (pseudo && !ms.n) return 0;
    if (!pseudo) {
        char hbuf[1024];
        hints(e, el, hbuf, sizeof hbuf);
        struct decl *d;
        int nd;
        if (hbuf[0] && (nd = parse_decls(&e->computed, hbuf, hbuf + strlen(hbuf), &d))) add_decls(&ms, d, nd, 1, 0, 0);
        const char *style = e->dom.attr(el, "style");
        if (style && (nd = parse_decls(&e->computed, style, style + strlen(style), &d))) add_decls(&ms, d, nd, 3, 0, 0);
    }
    if (ms.n) qsort(ms.m, (size_t)ms.n, sizeof *ms.m, cmp_match);

    if (!parent) e->root_fs = 16;
    struct cctx c = {e, el, out, parent, initial_style(), 0};
    css_inherit(parent, out);
    // custom properties first: other values may use them
    for (int i = 0; i < ms.n; i++) {
        const struct decl *d = ms.m[i].d;
        if (d->prop != P_CUSTOM) continue;
        struct css_var *v = arena_alloc(&e->computed, sizeof *v);
        const char *val = subst_vars(&c, d->value);
        if (!v || !val) continue;
        v->name = d->name;
        v->value = val;
        v->next = out->vars;
        out->vars = v;
    }
    // then the font size and colour (em and currentColor depend on them), then everything
    for (c.pass = 0; c.pass < 2; c.pass++)
        for (int i = 0; i < ms.n; i++) {
            const struct decl *d = ms.m[i].d;
            if (d->prop == P_CUSTOM) continue;
            const char *v = subst_vars(&c, d->value);
            if (v) apply_decl(&c, d->prop, v);
        }
    free(ms.m);

    // the computed values
    if (out->line_height_mul > 0) out->line_height = out->line_height_mul * out->font_size;
    if (!parent && !pseudo) e->root_fs = out->font_size;
    for (int i = 0; i < 4; i++) {
        if (out->border[i].color == CURRENT_COLOR) out->border[i].color = out->color;
        if (out->border[i].style == CSS_BORDER_NONE || out->border[i].style == CSS_BORDER_HIDDEN)
            out->border[i].width = 0;
    }
    if (out->background_color == CURRENT_COLOR) out->background_color = out->color;
    if (out->position == CSS_POS_ABSOLUTE || out->position == CSS_POS_FIXED) out->float_ = CSS_FLOAT_NONE;
    if (out->display != CSS_DISPLAY_NONE && out->display != CSS_DISPLAY_CONTENTS &&
        (out->float_ != CSS_FLOAT_NONE || out->position == CSS_POS_ABSOLUTE || out->position == CSS_POS_FIXED ||
         (!parent && !pseudo)))
        out->display = blockify(out->display);
    // text decorations reach in-flow descendants, but not inline blocks, floats or positioned boxes
    int atomic = out->display == CSS_DISPLAY_INLINE_BLOCK || out->float_ != CSS_FLOAT_NONE ||
                 out->position == CSS_POS_ABSOLUTE || out->position == CSS_POS_FIXED;
    out->decorations = (uint8_t)(out->decoration | (atomic || !parent ? 0 : parent->decorations));
    if (pseudo && (!out->content || out->display == CSS_DISPLAY_NONE)) return 0;
    return 1;
}

void css_compute(struct css_engine *css, const void *el, const struct css_style *parent, struct css_style *out) {
    compute(css, el, parent, out, 0);
    out->content = NULL;
}

int css_compute_pseudo(struct css_engine *css, const void *el, const struct css_style *el_style, int which,
                       struct css_style *out) {
    if (which != CSS_BEFORE && which != CSS_AFTER) return 0;
    return compute(css, el, el_style, out, which);
}

// --- the user-agent sheet ----------------------------------------------------------------

static const char ua_sheet[] =
    "html,address,blockquote,body,dd,div,dl,dt,fieldset,form,frame,frameset,h1,h2,h3,h4,h5,h6,noframes,"
    "ol,p,ul,center,dir,hr,menu,pre,header,footer,nav,section,article,aside,main,figure,figcaption,details,"
    "summary,legend,hgroup,search,listing,xmp,plaintext,optgroup{display:block}"
    "head,script,style,link,meta,title,template,noscript,area,base,basefont,datalist,param,source,track,"
    "[hidden],input[type=hidden]{display:none}"
    "li{display:list-item}"
    "table{display:table;border-spacing:2px;border-collapse:separate;box-sizing:border-box;text-indent:0}"
    "caption{display:table-caption;text-align:center}"
    "thead{display:table-header-group;vertical-align:middle}"
    "tbody{display:table-row-group;vertical-align:middle}"
    "tfoot{display:table-footer-group;vertical-align:middle}"
    "tr{display:table-row;vertical-align:inherit}"
    "col{display:table-column}colgroup{display:table-column-group}"
    "td,th{display:table-cell;padding:1px;vertical-align:inherit}"
    "th{font-weight:bold;text-align:center}"
    "body{margin:8px;line-height:normal}"
    "h1{font-size:2em;margin:.67em 0;font-weight:bold}"
    "h2{font-size:1.5em;margin:.83em 0;font-weight:bold}"
    "h3{font-size:1.17em;margin:1em 0;font-weight:bold}"
    "h4{margin:1.33em 0;font-weight:bold}"
    "h5{font-size:.83em;margin:1.67em 0;font-weight:bold}"
    "h6{font-size:.67em;margin:2.33em 0;font-weight:bold}"
    "p,dl,ul,ol,menu,dir{margin:1em 0}"
    "blockquote,figure{margin:1em 40px}"
    "ul,ol,menu,dir{padding-left:40px}"
    "ol{list-style-type:decimal}"
    "ul ul,ol ul,menu ul,ul menu{list-style-type:circle}"
    "ul ul ul,ul ol ul,ol ul ul,ol ol ul{list-style-type:square}"
    "ul ul,ul ol,ol ul,ol ol,ul menu,menu ul{margin-top:0;margin-bottom:0}"
    "dd{margin-left:40px}"
    "b,strong{font-weight:bolder}"
    "i,cite,em,var,dfn,address{font-style:italic}"
    "pre,code,kbd,samp,tt,listing,xmp,plaintext{font-family:monospace}"
    "pre,listing,xmp,plaintext{white-space:pre;margin:1em 0}"
    "u,ins{text-decoration:underline}"
    "s,strike,del{text-decoration:line-through}"
    "big{font-size:larger}small{font-size:smaller}"
    "sub{vertical-align:sub;font-size:smaller}sup{vertical-align:super;font-size:smaller}"
    "a:link{color:#0000ee;text-decoration:underline;cursor:pointer}"
    "a:visited{color:#551a8b;text-decoration:underline;cursor:pointer}"
    "a:link:active,a:visited:active{color:#ff0000}"
    "center{text-align:center}"
    "hr{color:gray;border-style:inset;border-width:1px;margin:.5em auto;overflow:hidden}"
    "input,button,select,textarea{display:inline-block;font-size:13.33px;letter-spacing:normal;"
    "word-spacing:normal;text-transform:none;text-indent:0;text-align:start}"
    "input,textarea{border:2px inset #767676;padding:1px 2px;background-color:white}"
    "textarea{font-family:monospace;white-space:pre-wrap}"
    "button,input[type=button],input[type=submit],input[type=reset]{padding:1px 6px;"
    "border:2px outset #767676;background-color:#efefef;color:black;text-align:center}"
    "select{border:1px solid #767676;background-color:white}"
    "fieldset{margin:0 2px;padding:.35em .75em .625em;border:2px groove #c0c0c0}"
    "legend{padding:0 2px}"
    "mark{background-color:yellow;color:black}"
    "abbr[title],acronym[title]{text-decoration:underline}"
    "q::before{content:open-quote}q::after{content:close-quote}"
    "iframe{border:2px inset #767676}"
    "img{display:inline}"
    "summary{display:list-item;list-style-type:disc}"
    "nobr{white-space:nowrap}"
    "rt{display:none}"
    ":focus-visible{outline:auto}";

// --- the engine ------------------------------------------------------------------------

struct css_engine *css_new(const struct css_dom *dom, int viewport_w, int viewport_h) {
    if (!dom || !dom->tag || !dom->attr || !dom->parent || !dom->prev || !dom->next) return NULL;
    struct css_engine *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    e->dom = *dom;
    e->vw = viewport_w;
    e->vh = viewport_h;
    e->root_fs = 16;
    add_sheet(e, ua_sheet, sizeof ua_sheet - 1, 0);
    return e;
}

void css_free(struct css_engine *css) {
    if (!css) return;
    arena_free(&css->mem);
    arena_free(&css->computed);
    free(css->rules);
    free(css->media);
    free(css);
}

void css_set_viewport(struct css_engine *css, int w, int h) {
    css->vw = w;
    css->vh = h;
    for (int i = 0; i < css->nmedia; i++) css->media[i]->match = media_eval(css, css->media[i]->query);
}

int css_add_sheet_text(struct css_engine *css, const char *text, size_t len) {
    if (!css || !text) return 0;
    return add_sheet(css, text, len, 2);
}

void css_clear_computed(struct css_engine *css) { arena_free(&css->computed); }
