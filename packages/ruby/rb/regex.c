// Regular expressions: a parser to a small tree, a compiler to a program, and
// a backtracking matcher with an explicit stack (no C recursion per
// character). Supports groups, named groups, alternation, greedy and lazy
// quantifiers, {n,m}, classes with ranges, POSIX brackets and \p{...},
// anchors, \b, backreferences, lookahead and lookbehind, and the i/m/x flags.
#include "ruby.h"

enum {
    I_CHAR, I_CHARI, I_ANY, I_ANYNL, I_CLASS, I_SPLIT, I_JMP, I_SAVE, I_MATCH, I_BOL, I_EOL, I_BOS, I_EOS,
    I_EOSNL, I_WORDB, I_NWORDB, I_BACKREF, I_MARK, I_CHK, I_LOOK, I_LBEND, I_FAIL,
};
enum { R_CHAR, R_ANY, R_CLASS, R_CAT, R_ALT, R_REP, R_GROUP, R_NCGROUP, R_ASSERT, R_LOOK, R_BACKREF, R_EMPTY };

typedef struct {
    uint8_t bits[16]; // ASCII
    bool neg;
    int nr;
    uint32_t (*r)[2]; // ranges of code points >= 128
    bool icase;
} Class;

typedef struct RNode {
    int type, a, b, c; // R_CHAR: a=byte b=icase; R_ANY: a=multiline; R_REP: a=min b=max c=greedy;
                       // R_GROUP: a=index; R_ASSERT: a=I_* ; R_LOOK: a=ahead b=neg; R_BACKREF: a=index b=icase
    struct RNode **k;
    int nk;
} RNode;

struct Regex {
    int *code;
    int len, cap;
    Class *cls;
    int ncls;
    int ngroups; // including group 0
    int nmarks;
    ID *names; // per group, 0 if unnamed
    int first; // a byte every match starts with, or -1
    bool anchored;
};

typedef struct {
    const char *s;
    long n, i;
    int flags;
    int ngroups;
    ID *names;
    int cnames;
    char *err;
    int errlen;
    bool failed;
    RNode **all;
    int nall, call;
    Regex *re;
} RP;

static RNode *rnode(RP *p, int type) {
    RNode *n = calloc(1, sizeof(RNode));
    n->type = type;
    if (p->nall == p->call) {
        p->call = p->call ? p->call * 2 : 32;
        p->all = realloc(p->all, p->call * sizeof(RNode *));
    }
    p->all[p->nall++] = n;
    return n;
}

static void radd(RNode *n, RNode *k) {
    n->k = realloc(n->k, (n->nk + 1) * sizeof(RNode *));
    n->k[n->nk++] = k;
}

static void rerr(RP *p, const char *msg) {
    if (!p->failed) snprintf(p->err, p->errlen, "%s: /%.*s/", msg, (int)p->n, p->s);
    p->failed = true;
}

static int peekc(RP *p) { return p->i < p->n ? (unsigned char)p->s[p->i] : -1; }

static void skip_x(RP *p) {
    if (!(p->flags & RE_EXTENDED)) return;
    for (;;) {
        int c = peekc(p);
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->i++;
        else if (c == '#') {
            while (p->i < p->n && p->s[p->i] != '\n') p->i++;
        } else break;
    }
}

static int new_class(RP *p) {
    Regex *re = p->re;
    re->cls = realloc(re->cls, (re->ncls + 1) * sizeof(Class));
    memset(&re->cls[re->ncls], 0, sizeof(Class));
    re->cls[re->ncls].icase = p->flags & RE_IGNORECASE;
    return re->ncls++;
}

static void cls_set(Class *c, uint32_t cp) {
    if (cp < 128) c->bits[cp >> 3] |= 1 << (cp & 7);
    else {
        c->r = realloc(c->r, (c->nr + 1) * sizeof *c->r);
        c->r[c->nr][0] = c->r[c->nr][1] = cp;
        c->nr++;
    }
}

static void cls_range(Class *c, uint32_t a, uint32_t b) {
    for (uint32_t x = a; x <= b && x < 128; x++) cls_set(c, x);
    if (b >= 128) {
        if (a < 128) a = 128;
        c->r = realloc(c->r, (c->nr + 1) * sizeof *c->r);
        c->r[c->nr][0] = a;
        c->r[c->nr][1] = b;
        c->nr++;
    }
}

static bool cls_has(const Class *c, uint32_t cp) {
    bool in = false;
    if (cp < 128) {
        in = c->bits[cp >> 3] & (1 << (cp & 7));
        if (!in && c->icase && isalpha((int)cp)) {
            uint32_t o = isupper((int)cp) ? (uint32_t)tolower((int)cp) : (uint32_t)toupper((int)cp);
            in = c->bits[o >> 3] & (1 << (o & 7));
        }
    } else {
        for (int i = 0; i < c->nr; i++)
            if (cp >= c->r[i][0] && cp <= c->r[i][1]) {
                in = true;
                break;
            }
    }
    return in != c->neg;
}

// Adds a named or escaped set (d w s h, D W S H, alpha...) into c.
static void add_set(Class *c, int kind, bool neg) {
    Class t;
    memset(&t, 0, sizeof t);
    switch (kind) {
    case 'd': cls_range(&t, '0', '9'); break;
    case 'w':
        cls_range(&t, 'a', 'z');
        cls_range(&t, 'A', 'Z');
        cls_range(&t, '0', '9');
        cls_set(&t, '_');
        break;
    case 's':
        cls_set(&t, ' '), cls_set(&t, '\t'), cls_set(&t, '\n'), cls_set(&t, '\r'), cls_set(&t, '\f'), cls_set(&t, '\v');
        break;
    case 'h':
        cls_range(&t, '0', '9');
        cls_range(&t, 'a', 'f');
        cls_range(&t, 'A', 'F');
        break;
    case 'a': // alpha (letters, including non-ASCII)
        cls_range(&t, 'a', 'z');
        cls_range(&t, 'A', 'Z');
        cls_range(&t, 0xC0, 0x10FFFF);
        break;
    case 'n': // alnum
        add_set(&t, 'a', false);
        cls_range(&t, '0', '9');
        break;
    case 'u': cls_range(&t, 'A', 'Z'); break;
    case 'l': cls_range(&t, 'a', 'z'); break;
    case 'p': // punct
        for (int x = 33; x < 127; x++)
            if (ispunct(x)) cls_set(&t, x);
        break;
    case 'c': cls_range(&t, 0, 31), cls_set(&t, 127); break;
    case 'g': cls_range(&t, 33, 126); break;
    case 'r': cls_range(&t, 32, 126); break;
    case 'b': cls_set(&t, ' '), cls_set(&t, '\t'); break;
    case 'x': cls_range(&t, 0, 127); break;
    }
    for (int x = 0; x < 128; x++) {
        bool in = (t.bits[x >> 3] >> (x & 7)) & 1;
        if (in != neg) cls_set(c, x);
    }
    if (!neg) {
        for (int i = 0; i < t.nr; i++) cls_range(c, t.r[i][0], t.r[i][1]);
    } else {
        // complement of t's high ranges (t has at most one)
        uint32_t lo = 128;
        for (int i = 0; i < t.nr; i++) {
            if (t.r[i][0] > lo) cls_range(c, lo, t.r[i][0] - 1);
            lo = t.r[i][1] + 1;
        }
        if (lo <= 0x10FFFF) cls_range(c, lo, 0x10FFFF);
    }
    free(t.r);
}

static int prop_kind(const char *s, long n) {
    static const struct { const char *name; int k; } props[] = {
        {"alpha", 'a'}, {"l", 'a'}, {"letter", 'a'}, {"digit", 'd'}, {"nd", 'd'}, {"alnum", 'n'}, {"word", 'w'},
        {"space", 's'}, {"upper", 'u'}, {"lu", 'u'}, {"lower", 'l'}, {"ll", 'l'}, {"punct", 'p'}, {"p", 'p'},
        {"cntrl", 'c'}, {"graph", 'g'}, {"print", 'r'}, {"blank", 'b'}, {"xdigit", 'h'}, {"ascii", 'x'},
    };
    for (size_t i = 0; i < sizeof props / sizeof *props; i++)
        if ((long)strlen(props[i].name) == n && !strncasecmp(props[i].name, s, n)) return props[i].k;
    return 0;
}

static uint32_t utf8_dec(const char *s, long n, long *len) {
    unsigned char c = s[0];
    if (c < 0x80 || n < 2) {
        *len = 1;
        return c;
    }
    int k = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if (k > n) k = 1;
    if (k == 1) {
        *len = 1;
        return c;
    }
    uint32_t cp = c & (0x7F >> k);
    for (int i = 1; i < k; i++) cp = (cp << 6) | (s[i] & 0x3F);
    *len = k;
    return cp;
}

static int hexv(int c) { return isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10); }

// An escape that stands for one code point; -1 if it isn't one.
static long esc_char(RP *p, int c) {
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'v': return '\v';
    case 'a': return 7;
    case 'e': return 27;
    case '0': return 0;
    case 'x': {
        long v = 0;
        for (int k = 0; k < 2 && isxdigit(peekc(p)); k++) v = v * 16 + hexv(p->s[p->i++]);
        return v;
    }
    case 'u': {
        long v = 0;
        if (peekc(p) == '{') {
            p->i++;
            while (isxdigit(peekc(p))) v = v * 16 + hexv(p->s[p->i++]);
            if (peekc(p) == '}') p->i++;
        } else
            for (int k = 0; k < 4 && isxdigit(peekc(p)); k++) v = v * 16 + hexv(p->s[p->i++]);
        return v;
    }
    }
    if (strchr("dDwWsShHpPbBAzZGk123456789", c)) return -1;
    return c;
}

static RNode *lit_cp(RP *p, uint32_t cp) {
    char buf[4];
    int n;
    if (cp < 0x80) buf[0] = cp, n = 1;
    else if (cp < 0x800) buf[0] = 0xC0 | (cp >> 6), buf[1] = 0x80 | (cp & 0x3F), n = 2;
    else if (cp < 0x10000)
        buf[0] = 0xE0 | (cp >> 12), buf[1] = 0x80 | ((cp >> 6) & 0x3F), buf[2] = 0x80 | (cp & 0x3F), n = 3;
    else
        buf[0] = 0xF0 | (cp >> 18), buf[1] = 0x80 | ((cp >> 12) & 0x3F), buf[2] = 0x80 | ((cp >> 6) & 0x3F),
        buf[3] = 0x80 | (cp & 0x3F), n = 4;
    if (n == 1) {
        RNode *r = rnode(p, R_CHAR);
        r->a = (unsigned char)buf[0];
        r->b = (p->flags & RE_IGNORECASE) != 0;
        return r;
    }
    RNode *cat = rnode(p, R_CAT);
    for (int i = 0; i < n; i++) {
        RNode *r = rnode(p, R_CHAR);
        r->a = (unsigned char)buf[i];
        radd(cat, r);
    }
    return cat;
}

static RNode *set_node(RP *p, int kind, bool neg) {
    RNode *r = rnode(p, R_CLASS);
    r->a = new_class(p);
    add_set(&p->re->cls[r->a], kind, neg);
    return r;
}

static RNode *parse_alt(RP *p);

static void parse_bracket(RP *p, Class *c) {
    // after '[' ; handles ^, ranges, escapes, POSIX [:name:], nested [..] and &&
    if (peekc(p) == '^') {
        c->neg = true;
        p->i++;
    }
    bool first = true;
    while (p->i < p->n) {
        int ch = peekc(p);
        if (ch == ']' && !first) {
            p->i++;
            return;
        }
        first = false;
        if (ch == '[' && p->i + 1 < p->n && p->s[p->i + 1] == ':') {
            long e = p->i + 2;
            bool neg = false;
            if (e < p->n && p->s[e] == '^') neg = true, e++;
            long st = e;
            while (e < p->n && p->s[e] != ':') e++;
            int k = prop_kind(p->s + st, e - st);
            if (k && e + 1 < p->n && p->s[e + 1] == ']') {
                add_set(c, k, neg);
                p->i = e + 2;
                continue;
            }
        }
        if (ch == '[') { // nested class: union
            p->i++;
            Class sub;
            memset(&sub, 0, sizeof sub);
            parse_bracket(p, &sub);
            for (int x = 0; x < 128; x++)
                if (cls_has(&sub, x)) cls_set(c, x);
            if (!sub.neg)
                for (int i = 0; i < sub.nr; i++) cls_range(c, sub.r[i][0], sub.r[i][1]);
            free(sub.r);
            continue;
        }
        uint32_t lo;
        long len;
        if (ch == '\\') {
            p->i++;
            int e = peekc(p);
            p->i++;
            if (strchr("dDwWsShH", e)) {
                add_set(c, tolower(e), isupper(e));
                continue;
            }
            if (e == 'p' || e == 'P') {
                bool neg = e == 'P';
                if (peekc(p) == '{') {
                    long st = ++p->i;
                    if (peekc(p) == '^') neg = !neg, st++, p->i++;
                    while (p->i < p->n && p->s[p->i] != '}') p->i++;
                    int k = prop_kind(p->s + st, p->i - st);
                    p->i++;
                    if (!k) {
                        rerr(p, "invalid character property name");
                        return;
                    }
                    add_set(c, k, neg);
                }
                continue;
            }
            if (e == 'b') lo = 8;
            else {
                long v = esc_char(p, e);
                lo = v < 0 ? (uint32_t)e : (uint32_t)v;
            }
        } else {
            lo = utf8_dec(p->s + p->i, p->n - p->i, &len);
            p->i += len;
        }
        if (peekc(p) == '-' && p->i + 1 < p->n && p->s[p->i + 1] != ']') {
            p->i++;
            uint32_t hi;
            if (peekc(p) == '\\') {
                p->i++;
                int e = p->s[p->i++];
                long v = esc_char(p, e);
                hi = v < 0 ? (uint32_t)e : (uint32_t)v;
            } else {
                hi = utf8_dec(p->s + p->i, p->n - p->i, &len);
                p->i += len;
            }
            if (hi < lo) {
                rerr(p, "empty range in char class");
                return;
            }
            cls_range(c, lo, hi);
        } else cls_set(c, lo);
    }
    rerr(p, "premature end of char-class");
}

static RNode *parse_atom(RP *p) {
    skip_x(p);
    int c = peekc(p);
    if (c < 0) return NULL;
    if (c == '(') {
        p->i++;
        int kind = R_GROUP, look = 0;
        bool neg = false, ahead = true;
        int saved = p->flags;
        ID name = 0;
        if (peekc(p) == '?') {
            p->i++;
            int d = peekc(p);
            if (d == ':') p->i++, kind = R_NCGROUP;
            else if (d == '=' || d == '!') p->i++, kind = R_LOOK, look = 1, neg = d == '!';
            else if (d == '>') p->i++, kind = R_NCGROUP;
            else if (d == '#') {
                while (p->i < p->n && p->s[p->i] != ')') p->i++;
                p->i++;
                return rnode(p, R_EMPTY);
            } else if (d == '<' && p->i + 1 < p->n && (p->s[p->i + 1] == '=' || p->s[p->i + 1] == '!')) {
                neg = p->s[p->i + 1] == '!';
                p->i += 2;
                kind = R_LOOK, look = 1, ahead = false;
            } else if (d == '<' || d == '\'') {
                int close = d == '<' ? '>' : '\'';
                long st = ++p->i;
                while (p->i < p->n && p->s[p->i] != close) p->i++;
                name = intern2(p->s + st, p->i - st);
                p->i++;
            } else {
                // inline flags (?imx-imx) or (?imx-imx:...)
                bool on = true;
                int fl = p->flags;
                while (p->i < p->n && strchr("imx-", p->s[p->i])) {
                    char f = p->s[p->i++];
                    int bit = f == 'i' ? RE_IGNORECASE : f == 'm' ? RE_MULTILINE : f == 'x' ? RE_EXTENDED : 0;
                    if (f == '-') on = false;
                    else if (on) fl |= bit;
                    else fl &= ~bit;
                }
                if (peekc(p) == ')') {
                    p->i++;
                    p->flags = fl; // to the end of the enclosing group
                    return rnode(p, R_EMPTY);
                }
                if (peekc(p) != ':') {
                    rerr(p, "undefined group option");
                    return NULL;
                }
                p->i++;
                p->flags = fl;
                kind = R_NCGROUP;
            }
        }
        int idx = 0;
        if (kind == R_GROUP) {
            idx = p->ngroups++;
            if (idx >= p->cnames) {
                p->cnames = p->cnames ? p->cnames * 2 : 16;
                p->names = realloc(p->names, p->cnames * sizeof(ID));
            }
            p->names[idx] = name;
        }
        RNode *in = parse_alt(p);
        p->flags = saved;
        if (peekc(p) != ')') {
            rerr(p, "end pattern with unmatched parenthesis");
            return NULL;
        }
        p->i++;
        RNode *g = rnode(p, kind);
        radd(g, in);
        if (kind == R_GROUP) g->a = idx;
        if (look) g->a = ahead, g->b = neg;
        return g;
    }
    if (c == '[') {
        p->i++;
        RNode *r = rnode(p, R_CLASS);
        r->a = new_class(p);
        Class tmp;
        memset(&tmp, 0, sizeof tmp);
        tmp.icase = p->flags & RE_IGNORECASE;
        parse_bracket(p, &tmp);
        p->re->cls[r->a] = tmp;
        return r;
    }
    if (c == '.') {
        p->i++;
        RNode *r = rnode(p, R_ANY);
        r->a = (p->flags & RE_MULTILINE) != 0;
        return r;
    }
    if (c == '^' || c == '$') {
        p->i++;
        RNode *r = rnode(p, R_ASSERT);
        r->a = c == '^' ? I_BOL : I_EOL;
        return r;
    }
    if (c == '\\') {
        p->i++;
        int e = peekc(p);
        if (e < 0) {
            rerr(p, "too short escape sequence");
            return NULL;
        }
        p->i++;
        if (strchr("dDwWsShH", e)) return set_node(p, tolower(e), isupper(e));
        if (e == 'p' || e == 'P') {
            bool neg = e == 'P';
            if (peekc(p) != '{') {
                rerr(p, "invalid character property name");
                return NULL;
            }
            long st = ++p->i;
            if (peekc(p) == '^') neg = !neg, st++, p->i++;
            while (p->i < p->n && p->s[p->i] != '}') p->i++;
            int k = prop_kind(p->s + st, p->i - st);
            p->i++;
            if (!k) {
                rerr(p, "invalid character property name");
                return NULL;
            }
            return set_node(p, k, neg);
        }
        int as = e == 'b' ? I_WORDB : e == 'B' ? I_NWORDB : e == 'A' ? I_BOS : e == 'z' ? I_EOS : e == 'Z' ? I_EOSNL : -1;
        if (e == 'G') return rnode(p, R_EMPTY);
        if (as >= 0) {
            RNode *r = rnode(p, R_ASSERT);
            r->a = as;
            return r;
        }
        if (e >= '1' && e <= '9') {
            int v = e - '0';
            while (isdigit(peekc(p)) && v * 10 + (peekc(p) - '0') < p->ngroups) v = v * 10 + (p->s[p->i++] - '0');
            RNode *r = rnode(p, R_BACKREF);
            r->a = v;
            r->b = (p->flags & RE_IGNORECASE) != 0;
            return r;
        }
        if (e == 'k' && peekc(p) == '<') {
            long st = ++p->i;
            while (p->i < p->n && p->s[p->i] != '>') p->i++;
            ID nm = intern2(p->s + st, p->i - st);
            p->i++;
            for (int g = p->ngroups - 1; g > 0; g--)
                if (p->names[g] == nm) {
                    RNode *r = rnode(p, R_BACKREF);
                    r->a = g;
                    r->b = (p->flags & RE_IGNORECASE) != 0;
                    return r;
                }
            rerr(p, "undefined name reference");
            return NULL;
        }
        long v = esc_char(p, e);
        return lit_cp(p, v < 0 ? (uint32_t)e : (uint32_t)v);
    }
    if (c == ')' || c == '|') return NULL;
    if (c == '*' || c == '+' || c == '?') {
        rerr(p, "target of repeat operator is not specified");
        return NULL;
    }
    long len;
    uint32_t cp = utf8_dec(p->s + p->i, p->n - p->i, &len);
    p->i += len;
    return lit_cp(p, cp);
}

static bool parse_count(RP *p, int *mn, int *mx) {
    long save = p->i;
    p->i++; // {
    int a = -1, b = -1;
    if (isdigit(peekc(p))) {
        a = 0;
        while (isdigit(peekc(p))) a = a * 10 + (p->s[p->i++] - '0');
    }
    if (peekc(p) == ',') {
        p->i++;
        if (isdigit(peekc(p))) {
            b = 0;
            while (isdigit(peekc(p))) b = b * 10 + (p->s[p->i++] - '0');
        }
    } else b = a;
    if (peekc(p) != '}' || (a < 0 && b < 0)) {
        p->i = save;
        return false;
    }
    p->i++;
    *mn = a < 0 ? 0 : a;
    *mx = b;
    return true;
}

static RNode *parse_seq(RP *p) {
    RNode *cat = rnode(p, R_CAT);
    for (;;) {
        skip_x(p);
        RNode *a = parse_atom(p);
        if (!a || p->failed) break;
        for (;;) {
            skip_x(p);
            int c = peekc(p), mn, mx;
            if (c == '*') mn = 0, mx = -1, p->i++;
            else if (c == '+') mn = 1, mx = -1, p->i++;
            else if (c == '?') mn = 0, mx = 1, p->i++;
            else if (c == '{' && parse_count(p, &mn, &mx)) {
            } else break;
            RNode *r = rnode(p, R_REP);
            r->a = mn, r->b = mx, r->c = 1;
            if (peekc(p) == '?') r->c = 0, p->i++;
            else if (peekc(p) == '+') p->i++; // possessive: treated as greedy
            radd(r, a);
            a = r;
        }
        radd(cat, a);
    }
    return cat;
}

static RNode *parse_alt(RP *p) {
    RNode *first = parse_seq(p);
    if (peekc(p) != '|') return first;
    RNode *alt = rnode(p, R_ALT);
    radd(alt, first);
    while (peekc(p) == '|') {
        p->i++;
        radd(alt, parse_seq(p));
    }
    return alt;
}

// --- code generation ---
static int re_emit(Regex *re, int op) {
    if (re->len + 4 > re->cap) {
        re->cap = re->cap ? re->cap * 2 : 64;
        re->code = realloc(re->code, re->cap * sizeof(int));
    }
    re->code[re->len] = op;
    return re->len++;
}

static int re_arg(Regex *re, int v) { return re_emit(re, v); }

static int oplen(int op) {
    switch (op) {
    case I_CHAR: case I_CHARI: case I_CLASS: case I_JMP: case I_SAVE: case I_MARK: case I_CHK: return 2;
    case I_SPLIT: case I_BACKREF: return 3;
    case I_LOOK: return 4;
    default: return 1;
    }
}
static bool can_be_empty(RNode *n);

static void gen(Regex *re, RNode *n) {
    switch (n->type) {
    case R_EMPTY: break;
    case R_CHAR:
        if (n->b && isalpha(n->a)) re_emit(re, I_CHARI), re_arg(re, tolower(n->a));
        else re_emit(re, I_CHAR), re_arg(re, n->a);
        break;
    case R_ANY: re_emit(re, n->a ? I_ANYNL : I_ANY); break;
    case R_CLASS: re_emit(re, I_CLASS), re_arg(re, n->a); break;
    case R_CAT:
        for (int i = 0; i < n->nk; i++) gen(re, n->k[i]);
        break;
    case R_ALT: {
        int *jumps = malloc(n->nk * sizeof(int));
        for (int i = 0; i < n->nk; i++) {
            if (i < n->nk - 1) {
                int sp = re_emit(re, I_SPLIT);
                re_arg(re, sp + 3);
                int alt = re_arg(re, 0);
                gen(re, n->k[i]);
                re_emit(re, I_JMP);
                jumps[i] = re_arg(re, 0);
                re->code[alt] = re->len;
            } else gen(re, n->k[i]);
        }
        for (int i = 0; i < n->nk - 1; i++) re->code[jumps[i]] = re->len;
        free(jumps);
        break;
    }
    case R_GROUP:
        re_emit(re, I_SAVE), re_arg(re, n->a * 2);
        gen(re, n->k[0]);
        re_emit(re, I_SAVE), re_arg(re, n->a * 2 + 1);
        break;
    case R_NCGROUP: gen(re, n->k[0]); break;
    case R_ASSERT: re_emit(re, n->a); break;
    case R_BACKREF: re_emit(re, I_BACKREF), re_arg(re, n->a), re_arg(re, n->b); break;
    case R_LOOK: {
        int at = re_emit(re, I_LOOK);
        re_arg(re, n->a);
        re_arg(re, n->b);
        int end = re_arg(re, 0);
        gen(re, n->k[0]);
        re_emit(re, n->a ? I_MATCH : I_LBEND);
        re->code[end] = re->len;
        (void)at;
        break;
    }
    case R_REP: {
        RNode *k = n->k[0];
        int mn = n->a, mx = n->b;
        bool greedy = n->c;
        if (mn > 1000 || mx > 1000) mn = mn > 1000 ? 1000 : mn, mx = mx > 1000 ? 1000 : mx;
        for (int i = 0; i < mn; i++) gen(re, k);
        if (mx < 0) {
            bool guard = can_be_empty(k);
            int mark = guard ? re->nmarks++ : 0;
            int top = re_emit(re, I_SPLIT);
            int a1 = re_arg(re, 0), a2 = re_arg(re, 0);
            int body = re->len;
            if (guard) re_emit(re, I_MARK), re_arg(re, mark);
            gen(re, k);
            if (guard) re_emit(re, I_CHK), re_arg(re, mark);
            re_emit(re, I_JMP), re_arg(re, top);
            re->code[a1] = greedy ? body : re->len;
            re->code[a2] = greedy ? re->len : body;
        } else {
            int *ends = malloc((mx - mn + 1) * sizeof(int));
            int ne = 0;
            for (int i = mn; i < mx; i++) {
                re_emit(re, I_SPLIT);
                int a1 = re_arg(re, 0), a2 = re_arg(re, 0);
                int body = re->len;
                re->code[greedy ? a1 : a2] = body;
                ends[ne++] = greedy ? a2 : a1;
                gen(re, k);
            }
            for (int i = 0; i < ne; i++) re->code[ends[i]] = re->len;
            free(ends);
        }
        break;
    }
    }
}

static bool can_be_empty(RNode *n) {
    switch (n->type) {
    case R_CHAR: case R_ANY: case R_CLASS: return false;
    case R_CAT:
        for (int i = 0; i < n->nk; i++)
            if (!can_be_empty(n->k[i])) return false;
        return true;
    case R_ALT:
        for (int i = 0; i < n->nk; i++)
            if (can_be_empty(n->k[i])) return true;
        return false;
    case R_REP: return n->a == 0 || can_be_empty(n->k[0]);
    case R_GROUP: case R_NCGROUP: return can_be_empty(n->k[0]);
    default: return true;
    }
}

static int first_byte(RNode *n) {
    switch (n->type) {
    case R_CHAR: return n->b && isalpha(n->a) ? -1 : n->a;
    case R_CAT:
        for (int i = 0; i < n->nk; i++) {
            RNode *k = n->k[i];
            if (k->type == R_EMPTY) continue;
            if (k->type == R_GROUP || k->type == R_NCGROUP) return first_byte(k->k[0]);
            return first_byte(k);
        }
        return -1;
    case R_GROUP: case R_NCGROUP: return first_byte(n->k[0]);
    case R_REP: return n->a > 0 ? first_byte(n->k[0]) : -1;
    }
    return -1;
}

static bool starts_bos(RNode *n) {
    if (n->type == R_ASSERT) return n->a == I_BOS;
    if (n->type == R_CAT && n->nk) return starts_bos(n->k[0]);
    if (n->type == R_GROUP || n->type == R_NCGROUP) return starts_bos(n->k[0]);
    return false;
}

Regex *regex_compile(const char *src, long n, int opts, char *err, int errlen) {
    RP p;
    memset(&p, 0, sizeof p);
    p.s = src, p.n = n, p.flags = opts, p.err = err, p.errlen = errlen;
    p.re = calloc(1, sizeof(Regex));
    p.ngroups = 1;
    p.cnames = 16;
    p.names = calloc(16, sizeof(ID));
    RNode *root = parse_alt(&p);
    if (!p.failed && p.i < p.n) rerr(&p, p.s[p.i] == ')' ? "unmatched close parenthesis" : "invalid pattern");
    Regex *re = p.re;
    if (!p.failed) {
        re_emit(re, I_SAVE), re_arg(re, 0);
        gen(re, root);
        re_emit(re, I_SAVE), re_arg(re, 1);
        re_emit(re, I_MATCH);
        re->ngroups = p.ngroups;
        re->names = p.names;
        re->first = first_byte(root);
        re->anchored = starts_bos(root);
    }
    for (int i = 0; i < p.nall; i++) {
        free(p.all[i]->k);
        free(p.all[i]);
    }
    free(p.all);
    if (p.failed) {
        free(p.names);
        re->names = NULL;
        regex_free(re);
        return NULL;
    }
    return re;
}

void regex_free(Regex *re) {
    if (!re) return;
    for (int i = 0; i < re->ncls; i++) free(re->cls[i].r);
    free(re->cls);
    free(re->code);
    free(re->names);
    free(re);
}

int regex_ngroups(Regex *re) { return re->ngroups; }

long regex_names(Regex *re, ID *names, int max) {
    long k = 0;
    for (int g = 1; g < re->ngroups; g++)
        if (re->names[g]) {
            bool dup = false;
            for (long j = 0; j < k; j++) dup |= names[j] == re->names[g];
            if (!dup && k < max) names[k++] = re->names[g];
        }
    return k;
}

int regex_name_index(Regex *re, const char *name, long n) {
    for (int g = re->ngroups - 1; g > 0; g--)
        if (re->names[g] && id_len(re->names[g]) == n && !memcmp(id_name(re->names[g]), name, n)) return g;
    return -1;
}

// --- matching ---
typedef struct { int kind; long a, b; } BT; // kind 0: resume at pc a, pos b; 1: restore reg a to b
static BT *bts;
static long nbt, cbt;

static void bt_push(int kind, long a, long b) {
    if (nbt == cbt) {
        cbt = cbt ? cbt * 2 : 256;
        bts = realloc(bts, cbt * sizeof(BT));
    }
    bts[nbt++] = (BT){kind, a, b};
}

static bool is_word(const char *s, long n, long i) {
    if (i < 0 || i >= n) return false;
    unsigned char c = s[i];
    return isalnum(c) || c == '_' || c >= 0x80;
}

static bool run(Regex *re, const char *s, long n, int pc, long sp, long *regs, long target) {
    long base = nbt;
    const int *code = re->code;
    long steps = 0;
    for (;;) {
        if (++steps > 50000000) goto fail_all;
        switch (code[pc]) {
        case I_CHAR:
            if (sp < n && (unsigned char)s[sp] == code[pc + 1]) {
                sp++, pc += 2;
                continue;
            }
            goto fail;
        case I_CHARI:
            if (sp < n && tolower((unsigned char)s[sp]) == code[pc + 1]) {
                sp++, pc += 2;
                continue;
            }
            goto fail;
        case I_ANY:
        case I_ANYNL: {
            if (sp >= n || (code[pc] == I_ANY && s[sp] == '\n')) goto fail;
            long len;
            utf8_dec(s + sp, n - sp, &len);
            sp += len, pc++;
            continue;
        }
        case I_CLASS: {
            if (sp >= n) goto fail;
            long len;
            uint32_t cp = utf8_dec(s + sp, n - sp, &len);
            if (!cls_has(&re->cls[code[pc + 1]], cp)) goto fail;
            sp += len, pc += 2;
            continue;
        }
        case I_SPLIT:
            bt_push(0, code[pc + 2], sp);
            pc = code[pc + 1];
            continue;
        case I_JMP: pc = code[pc + 1]; continue;
        case I_SAVE:
        case I_MARK: {
            int r = code[pc] == I_SAVE ? code[pc + 1] : re->ngroups * 2 + code[pc + 1];
            bt_push(1, r, regs[r]);
            regs[r] = sp;
            pc += 2;
            continue;
        }
        case I_CHK:
            if (regs[re->ngroups * 2 + code[pc + 1]] == sp) goto fail;
            pc += 2;
            continue;
        case I_MATCH:
            if (target >= 0 && sp != target) goto fail;
            nbt = base;
            return true;
        case I_LBEND:
            if (sp != target) goto fail;
            nbt = base;
            return true;
        case I_FAIL: goto fail;
        case I_BOL:
            if (sp == 0 || s[sp - 1] == '\n') {
                pc++;
                continue;
            }
            goto fail;
        case I_EOL:
            if (sp == n || s[sp] == '\n') {
                pc++;
                continue;
            }
            goto fail;
        case I_BOS:
            if (sp == 0) {
                pc++;
                continue;
            }
            goto fail;
        case I_EOS:
            if (sp == n) {
                pc++;
                continue;
            }
            goto fail;
        case I_EOSNL:
            if (sp == n || (sp == n - 1 && s[sp] == '\n')) {
                pc++;
                continue;
            }
            goto fail;
        case I_WORDB:
        case I_NWORDB: {
            bool b = is_word(s, n, sp - 1) != is_word(s, n, sp);
            if (b == (code[pc] == I_WORDB)) {
                pc++;
                continue;
            }
            goto fail;
        }
        case I_BACKREF: {
            int g = code[pc + 1];
            long bs = regs[g * 2], be = regs[g * 2 + 1];
            if (bs < 0 || be < 0) goto fail;
            long len = be - bs;
            if (sp + len > n) goto fail;
            bool ok = code[pc + 2] ? !strncasecmp(s + bs, s + sp, len) : !memcmp(s + bs, s + sp, len);
            if (!ok) goto fail;
            sp += len, pc += 3;
            continue;
        }
        case I_LOOK: {
            bool ahead = code[pc + 1], neg = code[pc + 2];
            int end = code[pc + 3], sub = pc + 4;
            bool found = false;
            if (ahead) found = run(re, s, n, sub, sp, regs, -1);
            else
                for (long st = sp; st >= 0 && !found; st--) found = run(re, s, n, sub, st, regs, sp);
            if (found == neg) goto fail;
            pc = end;
            continue;
        }
        }
    fail:
        for (;;) {
            if (nbt == base) return false;
            BT b = bts[--nbt];
            if (b.kind == 1) {
                regs[b.a] = b.b;
                continue;
            }
            pc = (int)b.a, sp = b.b;
            break;
        }
        continue;
    fail_all:
        while (nbt > base) {
            BT b = bts[--nbt];
            if (b.kind == 1) regs[b.a] = b.b;
        }
        return false;
    }
}

// caps: 2 * ngroups longs (byte offsets, -1 unset)
bool regex_search(Regex *re, const char *s, long n, long start, long *caps) {
    int nregs = re->ngroups * 2 + re->nmarks;
    long *regs = malloc(nregs * sizeof(long));
    for (long st = start; st <= n; st++) {
        if (re->anchored && st > 0) break;
        if (re->first >= 0) {
            const char *f = memchr(s + st, re->first, n - st);
            if (!f) break;
            st = f - s;
        }
        for (int i = 0; i < nregs; i++) regs[i] = -1;
        nbt = 0;
        if (run(re, s, n, 0, st, regs, -1)) {
            memcpy(caps, regs, re->ngroups * 2 * sizeof(long));
            free(regs);
            return true;
        }
        if (st < n && ((unsigned char)s[st] & 0xC0) == 0xC0) // don't start inside a UTF-8 character
            while (st + 1 < n && ((unsigned char)s[st + 1] & 0xC0) == 0x80) st++;
    }
    free(regs);
    return false;
}

// ===================== Regexp and MatchData =====================
#define NARGS VALUE self, int argc, VALUE *argv, VALUE blk
#define UNUSED (void)argc, (void)argv, (void)blk

VALUE regexp_new(VALUE src, int opts) {
    char err[512];
    Regex *re = regex_compile(RSTR(src)->ptr, RSTR(src)->len, opts, err, sizeof err);
    if (!re) return raise(cRegexpError, "%s", err);
    VALUE r = obj_alloc(T_REGEXP, cRegexp);
    RREGEXP(r)->re = re;
    RREGEXP(r)->src = str_dup(src);
    RREGEXP(r)->opts = opts;
    return r;
}

VALUE regexp_escape(VALUE s) {
    VALUE out = str_buf(RSTR(s)->len + 8);
    for (long i = 0; i < RSTR(s)->len; i++) {
        char c = RSTR(s)->ptr[i];
        switch (c) {
        case '\n': str_cats(out, "\\n"); continue;
        case '\t': str_cats(out, "\\t"); continue;
        case '\r': str_cats(out, "\\r"); continue;
        case '\f': str_cats(out, "\\f"); continue;
        case '\v': str_cats(out, "\\v"); continue;
        case ' ': str_cats(out, "\\ "); continue;
        }
        if (strchr(".*?+^$|()[]{}\\/-#", c) && c) str_cat(out, "\\", 1);
        str_cat(out, &c, 1);
    }
    return out;
}

static VALUE as_regexp(VALUE re) {
    if (IS_T(re, T_REGEXP)) return re;
    if (STRING_P(re)) return regexp_new(regexp_escape(re), 0);
    return raise(cTypeError, "wrong argument type %s (expected Regexp)", obj_cname(re));
}

VALUE reg_match_at(VALUE re, VALUE str, long pos, bool set_last) {
    re = as_regexp(re);
    CK(re);
    if (SYMBOL_P(str)) str = str_new(id_name(SYM2ID(str)), id_len(SYM2ID(str)));
    if (!STRING_P(str)) {
        VALUE s = to_str(str);
        CK(s);
        str = s;
    }
    Regex *r = RREGEXP(re)->re;
    if (pos < 0 || pos > RSTR(str)->len) {
        if (set_last) last_match = Qnil;
        return Qnil;
    }
    long *caps = malloc(r->ngroups * 2 * sizeof(long));
    if (!regex_search(r, RSTR(str)->ptr, RSTR(str)->len, pos, caps)) {
        free(caps);
        if (set_last) last_match = Qnil;
        return Qnil;
    }
    VALUE m = obj_alloc(T_MATCH, cMatchData);
    VALUE frozen = str;
    if (!(RBASIC(str)->flags & FL_FROZEN)) {
        frozen = str_dup(str);
        RBASIC(frozen)->flags |= FL_FROZEN;
    }
    RMATCH(m)->str = frozen;
    RMATCH(m)->re = re;
    RMATCH(m)->caps = caps;
    RMATCH(m)->n = r->ngroups;
    if (set_last) last_match = m;
    return m;
}

VALUE match_group(VALUE m, int i) {
    if (i < 0 || i >= RMATCH(m)->n) return Qnil;
    long b = RMATCH(m)->caps[i * 2], e = RMATCH(m)->caps[i * 2 + 1];
    if (b < 0 || e < 0) return Qnil;
    return str_new(RSTR(RMATCH(m)->str)->ptr + b, e - b);
}

static VALUE re_s_new(NARGS) {
    (void)blk;
    VALUE src = argv[0];
    if (IS_T(src, T_REGEXP)) return regexp_new(RREGEXP(src)->src, RREGEXP(src)->opts);
    src = to_str(src);
    CK(src);
    int opts = 0;
    if (argc > 1) {
        VALUE o = argv[1];
        if (FIXNUM_P(o)) opts = (int)FIX2LONG(o);
        else if (STRING_P(o)) {
            for (long i = 0; i < RSTR(o)->len; i++) {
                char c = RSTR(o)->ptr[i];
                opts |= c == 'i' ? RE_IGNORECASE : c == 'x' ? RE_EXTENDED : c == 'm' ? RE_MULTILINE : 0;
            }
        } else if (RTEST(o)) opts = RE_IGNORECASE;
    }
    VALUE r = regexp_new(src, opts);
    if (r != Qundef && self != cRegexp) RBASIC(r)->klass = self;
    return r;
}

static VALUE re_s_escape(NARGS) {
    UNUSED;
    VALUE s = argv[0];
    if (SYMBOL_P(s)) s = str_new(id_name(SYM2ID(s)), id_len(SYM2ID(s)));
    s = to_str(s);
    CK(s);
    return regexp_escape(s);
}

static VALUE re_s_union(NARGS) {
    (void)blk;
    VALUE list = argc == 1 && ARRAY_P(argv[0]) ? argv[0] : ary_from(argc, argv);
    VALUE src = str_new("", 0);
    for (long i = 0; i < RARY(list)->len; i++) {
        if (i) str_cats(src, "|");
        VALUE e = RARY(list)->ptr[i];
        if (IS_T(e, T_REGEXP)) {
            VALUE s = funcall(e, id_to_s, 0);
            CK(s);
            str_append(src, s);
        } else {
            VALUE s = to_str(e);
            CK(s);
            str_append(src, regexp_escape(s));
        }
    }
    if (!RARY(list)->len) str_cats(src, "(?!)");
    return regexp_new(src, 0);
}

static VALUE re_s_last_match(NARGS) {
    (void)self, (void)blk;
    if (argc && last_match != Qnil) return match_group(last_match, (int)FIX2LONG(argv[0]));
    return last_match;
}

static long char_pos(VALUE str, long byte) { return utf8_len(RSTR(str)->ptr, byte); }

static VALUE re_match_op(NARGS) {
    UNUSED;
    if (argv[0] == Qnil) {
        last_match = Qnil;
        return Qnil;
    }
    VALUE m = reg_match_at(self, argv[0], 0, true);
    if (m == Qnil || m == Qundef) return m;
    return INT2FIX(char_pos(RMATCH(m)->str, RMATCH(m)->caps[0]));
}

static VALUE re_match(NARGS) {
    if (argv[0] == Qnil) {
        last_match = Qnil;
        return Qnil;
    }
    long pos = 0;
    VALUE s = argv[0];
    if (SYMBOL_P(s)) s = str_new(id_name(SYM2ID(s)), id_len(SYM2ID(s)));
    s = to_str(s);
    CK(s);
    if (argc > 1) {
        long cp = FIX2LONG(argv[1]);
        long cl = utf8_len(RSTR(s)->ptr, RSTR(s)->len);
        if (cp < 0) cp += cl;
        pos = cp < 0 || cp > cl ? -1 : utf8_offset(RSTR(s)->ptr, RSTR(s)->len, cp);
        if (cp == cl) pos = RSTR(s)->len;
    }
    VALUE m = reg_match_at(self, s, pos, true);
    if (m != Qnil && m != Qundef && blk != Qnil) return yield1(blk, m);
    return m;
}

static VALUE re_match_p(NARGS) {
    UNUSED;
    if (argv[0] == Qnil) return Qfalse;
    VALUE m = reg_match_at(self, argv[0], 0, false);
    CK(m);
    return BOOL(m != Qnil);
}

static VALUE re_eqq(NARGS) {
    UNUSED;
    VALUE s = argv[0];
    if (!STRING_P(s) && !SYMBOL_P(s)) return Qfalse;
    VALUE m = reg_match_at(self, s, 0, true);
    CK(m);
    return BOOL(m != Qnil);
}

static VALUE re_source(NARGS) { UNUSED; return str_dup(RREGEXP(self)->src); }

static void opt_chars(VALUE s, int o) {
    if (o & RE_MULTILINE) str_cats(s, "m");
    if (o & RE_IGNORECASE) str_cats(s, "i");
    if (o & RE_EXTENDED) str_cats(s, "x");
}

static VALUE re_inspect(NARGS) {
    UNUSED;
    VALUE s = str_new("/", 1);
    VALUE src = RREGEXP(self)->src;
    for (long i = 0; i < RSTR(src)->len; i++) {
        char c = RSTR(src)->ptr[i];
        if (c == '\\' && i + 1 < RSTR(src)->len) {
            str_cat(s, RSTR(src)->ptr + i, 2);
            i++;
            continue;
        }
        if (c == '/') str_cats(s, "\\/");
        else if (c == '\n') str_cats(s, "\\n");
        else str_cat(s, &c, 1);
    }
    str_cats(s, "/");
    opt_chars(s, RREGEXP(self)->opts);
    return s;
}

static VALUE re_to_s(NARGS) {
    UNUSED;
    int o = RREGEXP(self)->opts;
    VALUE s = str_new("(?", 2);
    opt_chars(s, o);
    if ((o & 7) != 7) {
        str_cats(s, "-");
        if (!(o & RE_MULTILINE)) str_cats(s, "m");
        if (!(o & RE_IGNORECASE)) str_cats(s, "i");
        if (!(o & RE_EXTENDED)) str_cats(s, "x");
    }
    str_cats(s, ":");
    str_append(s, RREGEXP(self)->src);
    str_cats(s, ")");
    return s;
}

static VALUE re_options(NARGS) { UNUSED; return INT2FIX(RREGEXP(self)->opts); }
static VALUE re_casefold(NARGS) { UNUSED; return BOOL(RREGEXP(self)->opts & RE_IGNORECASE); }

static VALUE re_names(NARGS) {
    UNUSED;
    ID names[64];
    long k = regex_names(RREGEXP(self)->re, names, 64);
    VALUE a = ary_new();
    for (long i = 0; i < k; i++) ary_push(a, str_cstr(id_name(names[i])));
    return a;
}

static VALUE re_eq(NARGS) {
    UNUSED;
    VALUE o = argv[0];
    if (!IS_T(o, T_REGEXP)) return Qfalse;
    return BOOL(str_eq(RREGEXP(self)->src, RREGEXP(o)->src) && RREGEXP(self)->opts == RREGEXP(o)->opts);
}

static VALUE re_hash(NARGS) { UNUSED; return INT2FIX((intptr_t)(str_hash(RREGEXP(self)->src) >> 3) + RREGEXP(self)->opts); }

// --- MatchData ---
static int group_index(VALUE m, VALUE k) {
    if (FIXNUM_P(k)) {
        long i = FIX2LONG(k);
        if (i < 0) i += RMATCH(m)->n;
        return (int)i;
    }
    const char *s;
    long n;
    if (SYMBOL_P(k)) s = id_name(SYM2ID(k)), n = id_len(SYM2ID(k));
    else if (STRING_P(k)) s = RSTR(k)->ptr, n = RSTR(k)->len;
    else return -2;
    Regex *re = RREGEXP(RMATCH(m)->re)->re;
    // the last group of that name that matched
    for (int g = re->ngroups - 1; g > 0; g--)
        if (re->names[g] && id_len(re->names[g]) == n && !memcmp(id_name(re->names[g]), s, n) &&
            RMATCH(m)->caps[g * 2] >= 0)
            return g;
    int g = regex_name_index(re, s, n);
    return g < 0 ? -3 : g;
}

static VALUE md_aref(NARGS) {
    (void)blk;
    if (argc == 2 || RANGE_P(argv[0])) {
        VALUE a = funcall(self, id_to_a, 0);
        CK(a);
        return funcallv(a, id_aref, argc, argv, Qnil);
    }
    int g = group_index(self, argv[0]);
    if (g == -3) {
        VALUE s = obj_to_s(argv[0]);
        CK(s);
        return raise(cIndexError, "undefined group name reference: %s", str_cz(s));
    }
    return match_group(self, g);
}

static VALUE md_to_a(NARGS) {
    UNUSED;
    VALUE a = ary_new();
    for (int i = 0; i < RMATCH(self)->n; i++) ary_push(a, match_group(self, i));
    return a;
}

static VALUE md_captures(NARGS) {
    UNUSED;
    VALUE a = ary_new();
    for (int i = 1; i < RMATCH(self)->n; i++) ary_push(a, match_group(self, i));
    return a;
}

static VALUE md_named_captures(NARGS) {
    UNUSED;
    VALUE h = hash_new();
    Regex *re = RREGEXP(RMATCH(self)->re)->re;
    bool sym = false;
    if (argc && HASH_P(argv[0])) {
        VALUE v;
        if (hash_lookup(argv[0], SYM("symbolize_names"), &v)) sym = RTEST(v);
    }
    for (int g = 1; g < re->ngroups; g++)
        if (re->names[g]) {
            VALUE k = sym ? ID2SYM(re->names[g]) : str_cstr(id_name(re->names[g]));
            VALUE v = match_group(self, g), old;
            if (v == Qnil && hash_lookup(h, k, &old)) continue;
            hash_aset(h, k, v);
        }
    return h;
}

static VALUE md_names(NARGS) {
    UNUSED;
    return re_names(RMATCH(self)->re, 0, 0, Qnil);
}

static VALUE md_pre(NARGS) {
    UNUSED;
    return str_new(RSTR(RMATCH(self)->str)->ptr, RMATCH(self)->caps[0]);
}

static VALUE md_post(NARGS) {
    UNUSED;
    VALUE s = RMATCH(self)->str;
    long e = RMATCH(self)->caps[1];
    return str_new(RSTR(s)->ptr + e, RSTR(s)->len - e);
}

static VALUE md_begin(NARGS) {
    UNUSED;
    int g = group_index(self, argv[0]);
    if (g < 0 || g >= RMATCH(self)->n) return raise(cIndexError, "index %ld out of matches", FIXNUM_P(argv[0]) ? FIX2LONG(argv[0]) : 0L);
    long b = RMATCH(self)->caps[g * 2];
    return b < 0 ? Qnil : INT2FIX(char_pos(RMATCH(self)->str, b));
}

static VALUE md_end(NARGS) {
    UNUSED;
    int g = group_index(self, argv[0]);
    if (g < 0 || g >= RMATCH(self)->n) return raise(cIndexError, "index %ld out of matches", FIXNUM_P(argv[0]) ? FIX2LONG(argv[0]) : 0L);
    long e = RMATCH(self)->caps[g * 2 + 1];
    return e < 0 ? Qnil : INT2FIX(char_pos(RMATCH(self)->str, e));
}

static VALUE md_offset(NARGS) {
    VALUE b = md_begin(self, argc, argv, blk);
    CK(b);
    return ary_new2(b, md_end(self, argc, argv, blk));
}

static VALUE md_to_s(NARGS) { UNUSED; return match_group(self, 0); }
static VALUE md_size(NARGS) { UNUSED; return INT2FIX(RMATCH(self)->n); }
static VALUE md_string(NARGS) { UNUSED; return RMATCH(self)->str; }
static VALUE md_regexp(NARGS) { UNUSED; return RMATCH(self)->re; }

static VALUE md_values_at(NARGS) {
    (void)blk;
    VALUE a = ary_new();
    for (int i = 0; i < argc; i++) {
        VALUE v = md_aref(self, 1, argv + i, Qnil);
        CK(v);
        ary_push(a, v);
    }
    return a;
}

static VALUE md_inspect(NARGS) {
    UNUSED;
    VALUE s = str_cstr("#<MatchData ");
    Regex *re = RREGEXP(RMATCH(self)->re)->re;
    for (int g = 0; g < RMATCH(self)->n; g++) {
        if (g) {
            str_cats(s, " ");
            if (re->names[g]) str_cats(s, id_name(re->names[g]));
            else {
                char b[16];
                snprintf(b, sizeof b, "%d", g);
                str_cats(s, b);
            }
            str_cats(s, ":");
        }
        VALUE v = match_group(self, g);
        str_append(s, v == Qnil ? str_cstr("nil") : str_inspect(v));
    }
    str_cats(s, ">");
    return s;
}

static VALUE md_deconstruct_keys(NARGS) {
    (void)argc, (void)argv;
    VALUE a[1] = {Qnil};
    VALUE h = hash_new();
    VALUE opts = hash_new();
    hash_aset(opts, SYM("symbolize_names"), Qtrue);
    a[0] = opts;
    h = md_named_captures(self, 1, a, blk);
    return h;
}

void init_regexp(void) {
    cRegexp = class_new(cObject, "Regexp", 0);
    CX(cRegexp)->itype = T_REGEXP;
    cMatchData = class_new(cObject, "MatchData", 0);
    VALUE c = cRegexp;
    defconst(c, "IGNORECASE", INT2FIX(RE_IGNORECASE));
    defconst(c, "EXTENDED", INT2FIX(RE_EXTENDED));
    defconst(c, "MULTILINE", INT2FIX(RE_MULTILINE));
    defs(c, "new", re_s_new, 1, 3);
    defs(c, "compile", re_s_new, 1, 3);
    defs(c, "escape", re_s_escape, 1, 1);
    defs(c, "quote", re_s_escape, 1, 1);
    defs(c, "union", re_s_union, 0, -1);
    defs(c, "last_match", re_s_last_match, 0, 1);
    defm(c, "=~", re_match_op, 1, 1);
    defm(c, "match", re_match, 1, 2);
    defm(c, "match?", re_match_p, 1, 2);
    defm(c, "===", re_eqq, 1, 1);
    defm(c, "source", re_source, 0, 0);
    defm(c, "inspect", re_inspect, 0, 0);
    defm(c, "to_s", re_to_s, 0, 0);
    defm(c, "options", re_options, 0, 0);
    defm(c, "casefold?", re_casefold, 0, 0);
    defm(c, "names", re_names, 0, 0);
    defm(c, "==", re_eq, 1, 1);
    defm(c, "eql?", re_eq, 1, 1);
    defm(c, "hash", re_hash, 0, 0);
    c = cMatchData;
    defm(c, "[]", md_aref, 1, 2);
    defm(c, "to_a", md_to_a, 0, 0);
    defm(c, "captures", md_captures, 0, 0);
    defm(c, "deconstruct", md_captures, 0, 0);
    defm(c, "named_captures", md_named_captures, 0, 1);
    defm(c, "deconstruct_keys", md_deconstruct_keys, 1, 1);
    defm(c, "names", md_names, 0, 0);
    defm(c, "pre_match", md_pre, 0, 0);
    defm(c, "post_match", md_post, 0, 0);
    defm(c, "begin", md_begin, 1, 1);
    defm(c, "end", md_end, 1, 1);
    defm(c, "offset", md_offset, 1, 1);
    defm(c, "to_s", md_to_s, 0, 0);
    defm(c, "size", md_size, 0, 0);
    defm(c, "length", md_size, 0, 0);
    defm(c, "string", md_string, 0, 0);
    defm(c, "regexp", md_regexp, 0, 0);
    defm(c, "values_at", md_values_at, 0, -1);
    defm(c, "inspect", md_inspect, 0, 0);
}
