// Regular expressions for grepl, sub, gsub, regexpr, strsplit, ...: POSIX
// extended syntax plus the common Perl extras (\d \w \s \b, lazy quantifiers,
// (?:...), (?i)), compiled to a small backtracking machine. Works on UTF-8.
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "r.h"

enum { I_CHAR, I_ANY, I_CLASS, I_SPLIT, I_JMP, I_SAVE, I_MATCH, I_BOL, I_EOL, I_WORDB, I_NWORDB, I_BACKREF, I_ANYNL };

typedef struct { int op, x, y; } Ins;

typedef struct {
    int neg;
    int n;
    int (*r)[2];   // codepoint ranges
} Class;

struct Regex {
    Ins *ins;
    int n, cap;
    Class *cls;
    int ncls;
    int ngroups;
    int icase;
    int fixed;
    char *lit;
    size_t litlen;
    long steps;
};

typedef struct {
    const char *p;
    Regex *re;
    char *err;
    size_t errsz;
    int failed;
    int perl;
} C;

static int emit(Regex *re, int op, int x, int y) {
    if (re->n == re->cap) {
        re->cap = re->cap ? re->cap * 2 : 64;
        re->ins = xrealloc(re->ins, sizeof(Ins) * (size_t)re->cap);
    }
    re->ins[re->n] = (Ins){op, x, y};
    return re->n++;
}

static void fail(C *c, const char *msg) {
    if (!c->failed) snprintf(c->err, c->errsz, "%s", msg);
    c->failed = 1;
}

static void cls_add(Class *k, int lo, int hi) {
    k->r = xrealloc(k->r, sizeof(int[2]) * (size_t)(k->n + 1));
    k->r[k->n][0] = lo;
    k->r[k->n][1] = hi;
    k->n++;
}

static void cls_add_named(Class *k, const char *name, int neg_escape) {
    // used for \d \w \s and [:name:]; negated escapes are handled by the caller
    (void)neg_escape;
    if (!strcmp(name, "digit")) cls_add(k, '0', '9');
    else if (!strcmp(name, "alpha")) { cls_add(k, 'a', 'z'); cls_add(k, 'A', 'Z'); cls_add(k, 0xC0, 0x24F); }
    else if (!strcmp(name, "alnum")) { cls_add(k, 'a', 'z'); cls_add(k, 'A', 'Z'); cls_add(k, '0', '9'); cls_add(k, 0xC0, 0x24F); }
    else if (!strcmp(name, "word")) { cls_add(k, 'a', 'z'); cls_add(k, 'A', 'Z'); cls_add(k, '0', '9'); cls_add(k, '_', '_'); cls_add(k, 0xC0, 0x24F); }
    else if (!strcmp(name, "space")) { cls_add(k, ' ', ' '); cls_add(k, '\t', '\r'); }
    else if (!strcmp(name, "blank")) { cls_add(k, ' ', ' '); cls_add(k, '\t', '\t'); }
    else if (!strcmp(name, "upper")) cls_add(k, 'A', 'Z');
    else if (!strcmp(name, "lower")) cls_add(k, 'a', 'z');
    else if (!strcmp(name, "xdigit")) { cls_add(k, '0', '9'); cls_add(k, 'a', 'f'); cls_add(k, 'A', 'F'); }
    else if (!strcmp(name, "punct")) { cls_add(k, '!', '/'); cls_add(k, ':', '@'); cls_add(k, '[', '`'); cls_add(k, '{', '~'); }
    else if (!strcmp(name, "cntrl")) { cls_add(k, 0, 31); cls_add(k, 127, 127); }
    else if (!strcmp(name, "print")) { cls_add(k, 32, 126); cls_add(k, 0xA0, 0x10FFFF); }
    else if (!strcmp(name, "graph")) { cls_add(k, 33, 126); cls_add(k, 0xA1, 0x10FFFF); }
}

static int new_class(Regex *re) {
    re->cls = xrealloc(re->cls, sizeof(Class) * (size_t)(re->ncls + 1));
    memset(&re->cls[re->ncls], 0, sizeof(Class));
    return re->ncls++;
}

static int next_cp(C *c) {
    int cp;
    c->p += utf8_decode(c->p, &cp);
    return cp;
}

// a negated escape class (\D, \W, \S) as its own class
static int escape_class(C *c, int e) {
    int k = new_class(c->re);
    Class *cl = &c->re->cls[k];
    switch (tolower(e)) {
    case 'd': cls_add_named(cl, "digit", 0); break;
    case 'w': cls_add_named(cl, "word", 0); break;
    case 's': cls_add_named(cl, "space", 0); break;
    }
    cl->neg = isupper(e) != 0;
    return k;
}

static int escape_char(int e) {
    switch (e) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'v': return '\v';
    case 'a': return 7;
    case 'e': return 27;
    default: return e;
    }
}

static void parse_bracket(C *c) {
    int k = new_class(c->re);
    if (*c->p == '^') { c->re->cls[k].neg = 1; c->p++; }
    int first = 1;
    while (*c->p && (*c->p != ']' || first)) {
        first = 0;
        Class *cl = &c->re->cls[k];
        if (c->p[0] == '[' && c->p[1] == ':') {
            const char *e = strstr(c->p + 2, ":]");
            if (!e) { fail(c, "invalid character class"); return; }
            char name[32];
            size_t n = (size_t)(e - (c->p + 2));
            if (n >= sizeof name) n = sizeof name - 1;
            memcpy(name, c->p + 2, n);
            name[n] = 0;
            cls_add_named(cl, name, 0);
            c->p = e + 2;
            continue;
        }
        int lo;
        if (*c->p == '\\' && c->p[1]) {
            int e = (unsigned char)c->p[1];
            if (strchr("dwsDWS", e)) {
                c->p += 2;
                if (islower(e)) cls_add_named(cl, e == 'd' ? "digit" : e == 'w' ? "word" : "space", 0);
                else {
                    // [\D] etc: approximate with the complement ranges
                    Class tmp = {0};
                    cls_add_named(&tmp, e == 'D' ? "digit" : e == 'W' ? "word" : "space", 0);
                    int prev = 0;
                    // ranges sorted enough for the small built-in sets
                    for (int cp = 0; cp < 0x110000;) {
                        int in = 0, end = 0x10FFFF;
                        for (int i = 0; i < tmp.n; i++) if (cp >= tmp.r[i][0] && cp <= tmp.r[i][1]) { in = 1; end = tmp.r[i][1]; }
                        if (in) { cp = end + 1; continue; }
                        int nxt = 0x110000;
                        for (int i = 0; i < tmp.n; i++) if (tmp.r[i][0] > cp && tmp.r[i][0] < nxt) nxt = tmp.r[i][0];
                        cls_add(cl, cp, nxt - 1);
                        cp = nxt;
                        prev = cp;
                    }
                    (void)prev;
                    free(tmp.r);
                }
                continue;
            }
            c->p += 2;
            lo = escape_char(e);
            // in POSIX brackets a backslash is literal, but R users write [\\.] meaning '.'
        } else lo = next_cp(c);
        int hi = lo;
        if (c->p[0] == '-' && c->p[1] && c->p[1] != ']') {
            c->p++;
            if (*c->p == '\\' && c->p[1]) { hi = escape_char((unsigned char)c->p[1]); c->p += 2; }
            else hi = next_cp(c);
        }
        cls_add(cl, lo, hi);
    }
    if (*c->p != ']') { fail(c, "brackets ([ ]) not balanced"); return; }
    c->p++;
    emit(c->re, I_CLASS, k, 0);
}

static void parse_alt(C *c);

// copy instructions [from, to) to the end, fixing jump targets

static void parse_atom(C *c) {
    Regex *re = c->re;
    int ch = (unsigned char)*c->p;
    switch (ch) {
    case '(': {
        c->p++;
        int capture = 1;
        if (c->p[0] == '?') {
            if (c->p[1] == ':') { capture = 0; c->p += 2; }
            else if (c->p[1] == 'i' && c->p[2] == ')') { re->icase = 1; c->p += 3; return; }
            else if (c->p[1] == '=' || c->p[1] == '!' || c->p[1] == '<') { fail(c, "lookaround assertions are not supported"); return; }
            else { capture = 0; c->p += 2; }
        }
        int g = 0;
        if (capture) { g = ++re->ngroups; emit(re, I_SAVE, 2 * g, 0); }
        parse_alt(c);
        if (*c->p != ')') { fail(c, "parentheses not balanced"); return; }
        c->p++;
        if (capture) emit(re, I_SAVE, 2 * g + 1, 0);
        return;
    }
    case '[': c->p++; parse_bracket(c); return;
    case '.': c->p++; emit(re, I_ANY, 0, 0); return;
    case '^': c->p++; emit(re, I_BOL, 0, 0); return;
    case '$': c->p++; emit(re, I_EOL, 0, 0); return;
    case '\\': {
        int e = (unsigned char)c->p[1];
        if (!e) { fail(c, "trailing backslash"); return; }
        c->p += 2;
        if (strchr("dwsDWS", e)) { emit(re, I_CLASS, escape_class(c, e), 0); return; }
        if (e == 'b') { emit(re, I_WORDB, 0, 0); return; }
        if (e == 'B') { emit(re, I_NWORDB, 0, 0); return; }
        if (e == '<' || e == '>') { emit(re, I_WORDB, 0, 0); return; }
        if (e >= '1' && e <= '9') { emit(re, I_BACKREF, e - '0', 0); return; }
        emit(re, I_CHAR, escape_char(e), 0);
        return;
    }
    default: {
        int cp = next_cp(c);
        emit(re, I_CHAR, cp, 0);
        return;
    }
    }
}

static void parse_piece(C *c) {
    Regex *re = c->re;
    int start = re->n;
    parse_atom(c);
    if (c->failed) return;
    for (;;) {
        int ch = *c->p;
        int min, max;
        if (ch == '*') { min = 0; max = -1; c->p++; }
        else if (ch == '+') { min = 1; max = -1; c->p++; }
        else if (ch == '?') { min = 0; max = 1; c->p++; }
        else if (ch == '{' && (isdigit((unsigned char)c->p[1]) || c->p[1] == ',')) {
            const char *q = c->p + 1;
            min = (int)strtol(q, (char **)&q, 10);
            max = min;
            if (*q == ',') { q++; max = isdigit((unsigned char)*q) ? (int)strtol(q, (char **)&q, 10) : -1; }
            if (*q != '}') { fail(c, "invalid repetition count(s)"); return; }
            c->p = q + 1;
        } else break;
        int lazy = 0;
        if (*c->p == '?') { lazy = 1; c->p++; }
        else if (*c->p == '+') c->p++; // possessive: treated as greedy
        int end = re->n;
        // move the atom out, then lay out min copies + optional ones
        int len = end - start;
        Ins *atom = xmalloc(sizeof(Ins) * (size_t)(len ? len : 1));
        memcpy(atom, re->ins + start, sizeof(Ins) * (size_t)len);
        re->n = start;
        // helper to append the atom with jumps fixed for its new position
        #define PUT_ATOM() do { int at = re->n; for (int i_ = 0; i_ < len; i_++) { Ins in = atom[i_]; \
            if (in.op == I_SPLIT || in.op == I_JMP) { in.x += at - start; if (in.op == I_SPLIT) in.y += at - start; } \
            emit(re, in.op, in.x, in.y); } } while (0)
        for (int k = 0; k < min; k++) PUT_ATOM();
        if (max < 0) {
            int l1 = emit(re, I_SPLIT, 0, 0);
            PUT_ATOM();
            emit(re, I_JMP, l1, 0);
            int out = re->n;
            re->ins[l1].x = lazy ? out : l1 + 1;
            re->ins[l1].y = lazy ? l1 + 1 : out;
        } else {
            int nopt = max - min;
            int *fix = xmalloc(sizeof(int) * (size_t)(nopt ? nopt : 1));
            for (int k = 0; k < nopt; k++) {
                fix[k] = emit(re, I_SPLIT, 0, 0);
                PUT_ATOM();
            }
            int out = re->n;
            for (int k = 0; k < nopt; k++) {
                re->ins[fix[k]].x = lazy ? out : fix[k] + 1;
                re->ins[fix[k]].y = lazy ? fix[k] + 1 : out;
            }
            free(fix);
        }
        #undef PUT_ATOM
        free(atom);
        start = start; // a quantifier applies to the result again (a**)
    }
}

static void parse_seq(C *c) {
    while (*c->p && *c->p != '|' && *c->p != ')' && !c->failed) parse_piece(c);
}

static void parse_alt(C *c) {
    Regex *re = c->re;
    int start = re->n;
    parse_seq(c);
    if (*c->p != '|') return;
    // start: SPLIT L1, L2 ; L1: seq1; JMP end; L2: rest
    int len = re->n - start;
    Ins *first = xmalloc(sizeof(Ins) * (size_t)(len ? len : 1));
    memcpy(first, re->ins + start, sizeof(Ins) * (size_t)len);
    re->n = start;
    int sp = emit(re, I_SPLIT, 0, 0);
    int at = re->n;
    for (int i = 0; i < len; i++) {
        Ins in = first[i];
        if (in.op == I_SPLIT || in.op == I_JMP) { in.x += at - start; if (in.op == I_SPLIT) in.y += at - start; }
        emit(re, in.op, in.x, in.y);
    }
    free(first);
    int j = emit(re, I_JMP, 0, 0);
    re->ins[sp].x = sp + 1;
    re->ins[sp].y = re->n;
    c->p++;
    parse_alt(c);
    re->ins[j].x = re->n;
}

Regex *regex_compile(const char *pat, int icase, int fixed, int perl, char *err, size_t errsz) {
    Regex *re = calloc(1, sizeof(Regex));
    re->icase = icase;
    if (fixed) {
        re->fixed = 1;
        re->lit = xstrdup(pat);
        re->litlen = strlen(pat);
        return re;
    }
    C c = {pat, re, err, errsz, 0, perl};
    emit(re, I_SAVE, 0, 0);
    parse_alt(&c);
    if (!c.failed && *c.p) fail(&c, *c.p == ')' ? "parentheses not balanced" : "invalid regular expression");
    emit(re, I_SAVE, 1, 0);
    emit(re, I_MATCH, 0, 0);
    if (c.failed) { regex_free(re); return NULL; }
    return re;
}

int regex_ngroups(Regex *re) { return re->ngroups; }

void regex_free(Regex *re) {
    if (!re) return;
    for (int i = 0; i < re->ncls; i++) free(re->cls[i].r);
    free(re->cls);
    free(re->ins);
    free(re->lit);
    free(re);
}

static int fold(int c) { return c < 128 ? tolower(c) : c; }

static int is_word(int c) { return isalnum(c) || c == '_' || c >= 0x80; }

static int class_has(Regex *re, Class *k, int cp) {
    int in = 0;
    for (int i = 0; i < k->n && !in; i++) {
        if (cp >= k->r[i][0] && cp <= k->r[i][1]) in = 1;
        else if (re->icase && cp < 128) {
            int a = tolower(cp), b = toupper(cp);
            if ((a >= k->r[i][0] && a <= k->r[i][1]) || (b >= k->r[i][0] && b <= k->r[i][1])) in = 1;
        }
    }
    return k->neg ? !in : in;
}

typedef struct {
    Regex *re;
    const char *s;
    size_t len;
    size_t *caps;
    int depth;
} M;

static int run(M *m, int pc, size_t sp) {
    Regex *re = m->re;
    if (++m->depth > 200000 || ++re->steps > 50000000) { m->depth--; return 0; }
    for (;;) {
        Ins *in = &re->ins[pc];
        switch (in->op) {
        case I_CHAR: {
            if (sp >= m->len) goto no;
            int cp;
            int n = utf8_decode(m->s + sp, &cp);
            if (cp != in->x && !(re->icase && fold(cp) == fold(in->x))) goto no;
            sp += (size_t)n;
            pc++;
            continue;
        }
        case I_ANY: {
            if (sp >= m->len) goto no;
            int cp;
            sp += (size_t)utf8_decode(m->s + sp, &cp);
            pc++;
            continue;
        }
        case I_CLASS: {
            if (sp >= m->len) goto no;
            int cp;
            int n = utf8_decode(m->s + sp, &cp);
            if (!class_has(re, &re->cls[in->x], cp)) goto no;
            sp += (size_t)n;
            pc++;
            continue;
        }
        case I_SPLIT:
            if (run(m, in->x, sp)) { m->depth--; return 1; }
            pc = in->y;
            continue;
        case I_JMP: pc = in->x; continue;
        case I_SAVE: {
            size_t old = m->caps[in->x];
            m->caps[in->x] = sp;
            if (run(m, pc + 1, sp)) { m->depth--; return 1; }
            m->caps[in->x] = old;
            goto no;
        }
        case I_MATCH: m->depth--; return 1;
        case I_BOL: if (sp != 0) goto no; pc++; continue;
        case I_EOL: if (sp != m->len) goto no; pc++; continue;
        case I_WORDB: case I_NWORDB: {
            int a = sp > 0 && is_word((unsigned char)m->s[sp - 1]);
            int b = sp < m->len && is_word((unsigned char)m->s[sp]);
            if ((a != b) != (in->op == I_WORDB)) goto no;
            pc++;
            continue;
        }
        case I_BACKREF: {
            size_t a = m->caps[2 * in->x], b = m->caps[2 * in->x + 1];
            if (a == (size_t)-1 || b == (size_t)-1) goto no;
            size_t n = b - a;
            if (sp + n > m->len) goto no;
            if (re->icase) { for (size_t i = 0; i < n; i++) if (fold((unsigned char)m->s[a + i]) != fold((unsigned char)m->s[sp + i])) goto no; }
            else if (memcmp(m->s + a, m->s + sp, n)) goto no;
            sp += n;
            pc++;
            continue;
        }
        default: goto no;
        }
    }
no:
    m->depth--;
    return 0;
}

// find the first match at or after start; returns 1 and the match/group spans
int regex_exec(Regex *re, const char *s, size_t len, size_t start, size_t *ms, size_t *me, size_t *gs, size_t *ge, int ngroups) {
    if (re->fixed) {
        if (re->litlen == 0) { *ms = *me = start; return start <= len; }
        for (size_t i = start; i + re->litlen <= len; i++)
            if (!memcmp(s + i, re->lit, re->litlen)) { *ms = i; *me = i + re->litlen; return 1; }
        return 0;
    }
    int nc = 2 * (re->ngroups + 1);
    size_t caps[nc];
    re->steps = 0;
    for (size_t i = start; i <= len;) {
        for (int k = 0; k < nc; k++) caps[k] = (size_t)-1;
        M m = {re, s, len, caps, 0};
        if (run(&m, 0, i)) {
            *ms = caps[0];
            *me = caps[1];
            for (int g = 0; g < ngroups && g < re->ngroups; g++) { gs[g] = caps[2 * g + 2]; ge[g] = caps[2 * g + 3]; }
            for (int g = re->ngroups; g < ngroups; g++) gs[g] = ge[g] = (size_t)-1;
            return 1;
        }
        if (i >= len) break;
        // next UTF-8 character
        i++;
        while (i < len && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
        // a pattern starting with ^ can only match at 0
        if (re->ins[1].op == I_BOL) break;
    }
    return 0;
}
