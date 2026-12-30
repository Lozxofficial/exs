// A backtracking regular expression engine for preg_*: the commonly used
// parts of PCRE (classes, groups, named groups, alternation, greedy, lazy and
// counted quantifiers, anchors, \b, back references, lookaround, flags imsxuU).
#include "php.h"

enum {
    R_CHAR, R_ANY, R_CLASS, R_BOL, R_EOL, R_WORDB, R_NWORDB, R_SBEGIN, R_SEND, R_SENDNL, R_GSTART, R_GEND, R_ALT,
    R_REP, R_REPEND, R_BACKREF, R_LOOK, R_SUCCEED, R_END, R_EMPTY,
};

typedef struct RNode {
    int type;
    struct RNode *next;
    int c;
    bool icase, dotall, multi, utf8;
    uint8_t bits[32]; // classes: bytes < 256 (in utf8 mode, < 128)
    uint32_t *ranges; // classes in utf8 mode: code point ranges >= 128
    int nranges;
    bool neg;
    int group;
    struct RNode **alts;
    int nalts;
    struct RNode *body;
    int min, max;
    bool lazy, simple;
    int id;
    struct RNode *rep;
    bool behind;
} RNode;

struct Regex {
    RNode *head;
    int ngroups; // including group 0
    char **names;
    int nreps;
    bool anchored;
    int flags;
    RNode **all;
    int nall, capall;
};

typedef struct Ctx {
    Regex *re;
    const uint8_t *s;
    int n;
    int *caps, *open;
    int *cnt, *iter;
    int end;
    long steps;
    bool error;
    int target;
} Ctx;

typedef struct Frag {
    RNode *head, *tail;
} Frag;

typedef struct RP {
    const char *p;
    size_t i, n;
    Regex *re;
    bool icase, dotall, multi, ext, utf8, ungreedy;
    char *err;
    size_t errn;
    bool failed;
} RP;

static RNode *rnode(RP *P, int type) {
    RNode *n = xcalloc(1, sizeof(RNode));
    n->type = type;
    n->icase = P->icase;
    n->dotall = P->dotall;
    n->multi = P->multi;
    n->utf8 = P->utf8;
    Regex *re = P->re;
    if (re->nall == re->capall) {
        re->capall = re->capall ? re->capall * 2 : 32;
        re->all = xrealloc(re->all, sizeof(RNode *) * re->capall);
    }
    re->all[re->nall++] = n;
    return n;
}

static void rfail(RP *P, const char *msg) {
    if (!P->failed) snprintf(P->err, P->errn, "%s at offset %zu", msg, P->i);
    P->failed = true;
}

static Frag frag1(RNode *n) { return (Frag){n, n}; }

static void setbit(uint8_t *b, int c) { b[c >> 3] |= 1 << (c & 7); }
static bool getbit(const uint8_t *b, int c) { return b[c >> 3] & (1 << (c & 7)); }

static bool is_word(int c) { return isalnum(c) || c == '_'; }

static void class_add(RNode *n, uint32_t lo, uint32_t hi, bool icase) {
    for (uint32_t c = lo; c <= hi && c < (n->utf8 ? 128u : 256u); c++) {
        setbit(n->bits, c);
        if (icase && c < 128) {
            setbit(n->bits, tolower((int)c));
            setbit(n->bits, toupper((int)c));
        }
    }
    if (n->utf8 && hi >= 128) {
        if (lo < 128) lo = 128;
        n->ranges = xrealloc(n->ranges, sizeof(uint32_t) * 2 * (n->nranges + 1));
        n->ranges[2 * n->nranges] = lo;
        n->ranges[2 * n->nranges + 1] = hi;
        n->nranges++;
    }
}

static void class_escape(RNode *n, char e) {
    uint8_t tmp[32] = {0};
    bool neg = isupper((uint8_t)e);
    char l = (char)tolower((uint8_t)e);
    for (int c = 0; c < 128; c++) {
        bool in = l == 'd' ? isdigit(c) : l == 'w' ? is_word(c) : l == 's' ? (c == ' ' || (c >= 9 && c <= 13)) :
                  l == 'h' ? (c == ' ' || c == '\t') : l == 'v' ? (c >= 10 && c <= 13) : false;
        if (in) setbit(tmp, c);
    }
    int top = n->utf8 ? 128 : 256;
    for (int c = 0; c < top; c++)
        if (neg ? !getbit(tmp, c) : getbit(tmp, c)) setbit(n->bits, c);
    if (neg && n->utf8) class_add(n, 128, 0x10FFFF, false);
}

static uint32_t read_utf8(const char *p, size_t n, size_t *i) {
    uint8_t c = (uint8_t)p[*i];
    if (c < 0x80) {
        (*i)++;
        return c;
    }
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    uint32_t cp = extra == 3 ? c & 7 : extra == 2 ? c & 15 : extra == 1 ? c & 31 : c;
    (*i)++;
    for (int k = 0; k < extra && *i < n; k++) cp = (cp << 6) | ((uint8_t)p[(*i)++] & 63);
    return cp;
}

// an escape outside a class: returns a literal code point, or -1 if it made a node
static int parse_escape_char(RP *P, char e, bool *is_class) {
    *is_class = false;
    switch (e) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'v': return 11;
    case 'e': return 27;
    case 'a': return 7;
    case '0': return 0;
    case 'x': {
        int v = 0;
        if (P->i < P->n && P->p[P->i] == '{') {
            P->i++;
            while (P->i < P->n && P->p[P->i] != '}') v = v * 16 + (isdigit((uint8_t)P->p[P->i]) ? P->p[P->i] - '0' : (tolower((uint8_t)P->p[P->i]) - 'a' + 10)), P->i++;
            P->i++;
            return v;
        }
        for (int k = 0; k < 2 && P->i < P->n && isxdigit((uint8_t)P->p[P->i]); k++) {
            char c = P->p[P->i++];
            v = v * 16 + (isdigit((uint8_t)c) ? c - '0' : tolower((uint8_t)c) - 'a' + 10);
        }
        return v;
    }
    case 'd': case 'D': case 'w': case 'W': case 's': case 'S': case 'h': case 'H': case 'v' + 256:
        *is_class = true;
        return e;
    default: return (uint8_t)e;
    }
}

static Frag parse_alt(RP *P);

static RNode *parse_class(RP *P) {
    RNode *n = rnode(P, R_CLASS);
    bool neg = false;
    if (P->i < P->n && P->p[P->i] == '^') {
        neg = true;
        P->i++;
    }
    bool first = true;
    while (P->i < P->n && (P->p[P->i] != ']' || first)) {
        first = false;
        uint32_t lo;
        if (P->p[P->i] == '[' && P->i + 1 < P->n && P->p[P->i + 1] == ':') {
            // POSIX class
            const char *end = strstr(P->p + P->i, ":]");
            if (end) {
                size_t len = end - (P->p + P->i + 2);
                char name[16] = {0};
                bool pneg = false;
                const char *nm = P->p + P->i + 2;
                if (*nm == '^') {
                    pneg = true;
                    nm++;
                    len--;
                }
                if (len < sizeof(name)) memcpy(name, nm, len);
                for (int c = 0; c < 128; c++) {
                    bool in = !strcmp(name, "alpha") ? isalpha(c) : !strcmp(name, "digit") ? isdigit(c) :
                              !strcmp(name, "alnum") ? isalnum(c) : !strcmp(name, "space") ? isspace(c) :
                              !strcmp(name, "upper") ? isupper(c) : !strcmp(name, "lower") ? islower(c) :
                              !strcmp(name, "punct") ? ispunct(c) : !strcmp(name, "xdigit") ? isxdigit(c) :
                              !strcmp(name, "word") ? is_word(c) : !strcmp(name, "blank") ? (c == ' ' || c == '\t') :
                              !strcmp(name, "cntrl") ? iscntrl(c) : !strcmp(name, "print") ? isprint(c) :
                              !strcmp(name, "graph") ? isgraph(c) : false;
                    if (in != pneg) setbit(n->bits, c);
                }
                P->i = end - P->p + 2;
                continue;
            }
        }
        if (P->p[P->i] == '\\' && P->i + 1 < P->n) {
            char e = P->p[P->i + 1];
            P->i += 2;
            if (strchr("dDwWsShHvV", e) && e != 'v') {
                class_escape(n, e);
                continue;
            }
            bool isc;
            lo = (uint32_t)parse_escape_char(P, e, &isc);
            if (e == 'b') lo = 8;
        } else if (P->utf8)
            lo = read_utf8(P->p, P->n, &P->i);
        else
            lo = (uint8_t)P->p[P->i++];
        uint32_t hi = lo;
        if (P->i + 1 < P->n && P->p[P->i] == '-' && P->p[P->i + 1] != ']') {
            P->i++;
            if (P->p[P->i] == '\\' && P->i + 1 < P->n) {
                char e = P->p[P->i + 1];
                P->i += 2;
                bool isc;
                hi = (uint32_t)parse_escape_char(P, e, &isc);
            } else if (P->utf8)
                hi = read_utf8(P->p, P->n, &P->i);
            else
                hi = (uint8_t)P->p[P->i++];
        }
        class_add(n, lo, hi, P->icase);
    }
    if (P->i >= P->n) {
        rfail(P, "missing terminating ] for character class");
        return n;
    }
    P->i++;
    n->neg = neg;
    return n;
}

static Frag literal(RP *P, uint32_t c) {
    if (c < 128 || !P->utf8) {
        RNode *n = rnode(P, R_CHAR);
        n->c = (int)c;
        return frag1(n);
    }
    // a multibyte character: a sequence of byte nodes
    uint8_t b[4];
    int k;
    if (c < 0x800) { b[0] = 0xC0 | (c >> 6); b[1] = 0x80 | (c & 63); k = 2; }
    else if (c < 0x10000) { b[0] = 0xE0 | (c >> 12); b[1] = 0x80 | ((c >> 6) & 63); b[2] = 0x80 | (c & 63); k = 3; }
    else { b[0] = 0xF0 | (c >> 18); b[1] = 0x80 | ((c >> 12) & 63); b[2] = 0x80 | ((c >> 6) & 63); b[3] = 0x80 | (c & 63); k = 4; }
    Frag f = {0};
    for (int i = 0; i < k; i++) {
        RNode *n = rnode(P, R_CHAR);
        n->c = b[i];
        n->icase = false;
        if (!f.head) f.head = n;
        else f.tail->next = n;
        f.tail = n;
    }
    return f;
}

static int group_index(Regex *re, const char *name, size_t len) {
    for (int i = 1; i < re->ngroups; i++)
        if (re->names[i] && strlen(re->names[i]) == len && !strncmp(re->names[i], name, len)) return i;
    return -1;
}

static Frag parse_atom(RP *P) {
    char c = P->p[P->i];
    if (c == '(') {
        P->i++;
        int group = -1;
        char *gname = NULL;
        if (P->i < P->n && P->p[P->i] == '?') {
            P->i++;
            char k = P->i < P->n ? P->p[P->i] : 0;
            if (k == ':') {
                P->i++;
            } else if (k == '=' || k == '!' || (k == '<' && P->i + 1 < P->n && (P->p[P->i + 1] == '=' || P->p[P->i + 1] == '!'))) {
                RNode *n = rnode(P, R_LOOK);
                if (k == '<') {
                    n->behind = true;
                    P->i++;
                    k = P->p[P->i];
                }
                n->neg = k == '!';
                P->i++;
                Frag in = parse_alt(P);
                RNode *s = rnode(P, R_SUCCEED);
                in.tail->next = s;
                n->body = in.head;
                if (P->i >= P->n || P->p[P->i] != ')') rfail(P, "missing )");
                P->i++;
                return frag1(n);
            } else if (k == '<' || k == 'P' || k == '\'') {
                if (k == 'P') P->i++;
                char close = P->p[P->i] == '\'' ? '\'' : '>';
                P->i++;
                size_t st = P->i;
                while (P->i < P->n && P->p[P->i] != close) P->i++;
                gname = strndup(P->p + st, P->i - st);
                P->i++;
                group = P->re->ngroups++;
            } else if (k == '>') { // atomic group: treated as a plain group
                P->i++;
            } else {
                // inline flags (?i) (?im-sx) or (?i:...)
                bool on = true;
                bool *saved[4] = {&P->icase, &P->multi, &P->dotall, &P->ext};
                bool old[4] = {P->icase, P->multi, P->dotall, P->ext};
                while (P->i < P->n && P->p[P->i] != ')' && P->p[P->i] != ':') {
                    char f = P->p[P->i++];
                    if (f == '-') on = false;
                    else if (f == 'i') P->icase = on;
                    else if (f == 'm') P->multi = on;
                    else if (f == 's') P->dotall = on;
                    else if (f == 'x') P->ext = on;
                    else if (f == 'U') P->ungreedy = on;
                }
                if (P->i < P->n && P->p[P->i] == ')') {
                    P->i++;
                    RNode *e = rnode(P, R_EMPTY);
                    return frag1(e);
                }
                P->i++;
                Frag in = parse_alt(P);
                for (int j = 0; j < 4; j++) *saved[j] = old[j];
                if (P->i >= P->n || P->p[P->i] != ')') rfail(P, "missing )");
                P->i++;
                return in;
            }
        } else
            group = P->re->ngroups++;
        if (group >= 0) {
            P->re->names = xrealloc(P->re->names, sizeof(char *) * (P->re->ngroups + 1));
            P->re->names[group] = gname;
        }
        Frag in = parse_alt(P);
        if (P->i >= P->n || P->p[P->i] != ')') rfail(P, "missing closing parenthesis");
        P->i++;
        if (group < 0) return in;
        RNode *gs = rnode(P, R_GSTART), *ge = rnode(P, R_GEND);
        gs->group = ge->group = group;
        gs->next = in.head;
        in.tail->next = ge;
        return (Frag){gs, ge};
    }
    if (c == '[') {
        P->i++;
        return frag1(parse_class(P));
    }
    if (c == '.') {
        P->i++;
        return frag1(rnode(P, R_ANY));
    }
    if (c == '^') {
        P->i++;
        return frag1(rnode(P, R_BOL));
    }
    if (c == '$') {
        P->i++;
        return frag1(rnode(P, R_EOL));
    }
    if (c == '\\' && P->i + 1 < P->n) {
        char e = P->p[P->i + 1];
        P->i += 2;
        switch (e) {
        case 'b': return frag1(rnode(P, R_WORDB));
        case 'B': return frag1(rnode(P, R_NWORDB));
        case 'A': return frag1(rnode(P, R_SBEGIN));
        case 'z': return frag1(rnode(P, R_SEND));
        case 'Z': return frag1(rnode(P, R_SENDNL));
        case 'G': return frag1(rnode(P, R_EMPTY));
        case 'K': return frag1(rnode(P, R_EMPTY));
        case 'Q': {
            Frag f = {0};
            while (P->i < P->n && !(P->p[P->i] == '\\' && P->i + 1 < P->n && P->p[P->i + 1] == 'E')) {
                Frag l = literal(P, (uint8_t)P->p[P->i++]);
                if (!f.head) f = l;
                else {
                    f.tail->next = l.head;
                    f.tail = l.tail;
                }
            }
            if (P->i < P->n) P->i += 2;
            return f.head ? f : frag1(rnode(P, R_EMPTY));
        }
        case 'k': {
            char open = P->p[P->i];
            char close = open == '{' ? '}' : open == '<' ? '>' : '\'';
            size_t st = ++P->i;
            while (P->i < P->n && P->p[P->i] != close) P->i++;
            int g = group_index(P->re, P->p + st, P->i - st);
            P->i++;
            RNode *n = rnode(P, R_BACKREF);
            n->group = g;
            return frag1(n);
        }
        default: break;
        }
        if (e >= '1' && e <= '9') {
            int g = e - '0';
            while (P->i < P->n && isdigit((uint8_t)P->p[P->i]) && g * 10 + (P->p[P->i] - '0') < P->re->ngroups)
                g = g * 10 + (P->p[P->i++] - '0');
            RNode *n = rnode(P, R_BACKREF);
            n->group = g;
            return frag1(n);
        }
        if (strchr("dDwWsShHV", e)) {
            RNode *n = rnode(P, R_CLASS);
            class_escape(n, e);
            return frag1(n);
        }
        if (e == 'p' || e == 'P') {
            // \p{L} etc: letters / numbers, approximately
            char name[16] = {0};
            if (P->p[P->i] == '{') {
                size_t st = ++P->i;
                while (P->i < P->n && P->p[P->i] != '}') P->i++;
                size_t len = P->i - st < 15 ? P->i - st : 15;
                memcpy(name, P->p + st, len);
                P->i++;
            } else
                name[0] = P->p[P->i++];
            RNode *n = rnode(P, R_CLASS);
            for (int ch = 0; ch < 128; ch++) {
                bool in = name[0] == 'L' ? isalpha(ch) : name[0] == 'N' ? isdigit(ch) : name[0] == 'P' ? ispunct(ch) :
                          name[0] == 'Z' ? ch == ' ' : name[0] == 'S' ? (ispunct(ch) && strchr("$+<=>^`|~", ch)) : false;
                if (name[0] == 'L' && name[1] == 'u') in = isupper(ch);
                if (name[0] == 'L' && name[1] == 'l') in = islower(ch);
                if (in) setbit(n->bits, ch);
            }
            if (P->utf8 && (name[0] == 'L')) class_add(n, 0xC0, 0x24F, false), class_add(n, 0x370, 0x1FFF, false),
                                                class_add(n, 0x3040, 0x9FFF, false);
            n->neg = e == 'P';
            return frag1(n);
        }
        bool isc;
        int lit = parse_escape_char(P, e, &isc);
        return literal(P, (uint32_t)lit);
    }
    uint32_t cp = P->utf8 ? read_utf8(P->p, P->n, &P->i) : (uint8_t)P->p[P->i++];
    return literal(P, cp);
}

static bool parse_quant(RP *P, int *min, int *max) {
    if (P->i >= P->n) return false;
    char c = P->p[P->i];
    if (c == '*') { *min = 0; *max = -1; P->i++; return true; }
    if (c == '+') { *min = 1; *max = -1; P->i++; return true; }
    if (c == '?') { *min = 0; *max = 1; P->i++; return true; }
    if (c == '{') {
        size_t j = P->i + 1;
        if (j >= P->n || !isdigit((uint8_t)P->p[j])) {
            if (!(j < P->n && P->p[j] == ',')) return false;
        }
        int a = 0, b;
        while (j < P->n && isdigit((uint8_t)P->p[j])) a = a * 10 + (P->p[j++] - '0');
        if (j < P->n && P->p[j] == '}') {
            b = a;
        } else if (j < P->n && P->p[j] == ',') {
            j++;
            if (j < P->n && P->p[j] == '}') b = -1;
            else {
                b = 0;
                if (!isdigit((uint8_t)P->p[j])) return false;
                while (j < P->n && isdigit((uint8_t)P->p[j])) b = b * 10 + (P->p[j++] - '0');
            }
            if (j >= P->n || P->p[j] != '}') return false;
        } else
            return false;
        P->i = j + 1;
        *min = a;
        *max = b;
        return true;
    }
    return false;
}

static void skip_ext(RP *P) {
    if (!P->ext) return;
    for (;;) {
        while (P->i < P->n && isspace((uint8_t)P->p[P->i])) P->i++;
        if (P->i < P->n && P->p[P->i] == '#') {
            while (P->i < P->n && P->p[P->i] != '\n') P->i++;
            continue;
        }
        break;
    }
}

static Frag parse_seq(RP *P) {
    Frag f = {0};
    for (;;) {
        skip_ext(P);
        if (P->i >= P->n || P->p[P->i] == '|' || P->p[P->i] == ')') break;
        Frag a = parse_atom(P);
        if (P->failed) return frag1(rnode(P, R_EMPTY));
        skip_ext(P);
        int min, max;
        while (parse_quant(P, &min, &max)) {
            bool lazy = P->ungreedy;
            if (P->i < P->n && P->p[P->i] == '?') {
                lazy = !lazy;
                P->i++;
            } else if (P->i < P->n && P->p[P->i] == '+')
                P->i++; // possessive: treated as greedy
            RNode *r = rnode(P, R_REP);
            RNode *e = rnode(P, R_REPEND);
            r->min = min;
            r->max = max;
            r->lazy = lazy;
            r->body = a.head;
            r->id = P->re->nreps++;
            e->rep = r;
            r->simple = a.head == a.tail && (a.head->type == R_CHAR || a.head->type == R_ANY || a.head->type == R_CLASS);
            a.tail->next = e;
            a = frag1(r);
            skip_ext(P);
        }
        if (!f.head) f = a;
        else {
            f.tail->next = a.head;
            f.tail = a.tail;
        }
    }
    if (!f.head) f = frag1(rnode(P, R_EMPTY));
    return f;
}

static Frag parse_alt(RP *P) {
    Frag first = parse_seq(P);
    if (P->i >= P->n || P->p[P->i] != '|') return first;
    RNode *alt = rnode(P, R_ALT);
    RNode *join = rnode(P, R_EMPTY);
    RNode **alts = xmalloc(sizeof(RNode *));
    int n = 0;
    alts[n++] = first.head;
    first.tail->next = join;
    while (P->i < P->n && P->p[P->i] == '|') {
        P->i++;
        Frag f = parse_seq(P);
        f.tail->next = join;
        alts = xrealloc(alts, sizeof(RNode *) * (n + 1));
        alts[n++] = f.head;
    }
    alt->alts = alts;
    alt->nalts = n;
    alt->next = NULL;
    // the alternation node continues at join
    RNode *wrap = alt;
    (void)wrap;
    return (Frag){alt, join};
}

Regex *re_compile(const char *pat, size_t n, char *err, size_t errn) {
    if (!n) {
        snprintf(err, errn, "Empty regular expression");
        return NULL;
    }
    size_t i = 0;
    while (i < n && isspace((uint8_t)pat[i])) i++;
    char d = pat[i];
    if (isalnum((uint8_t)d) || d == '\\') {
        snprintf(err, errn, "Delimiter must not be alphanumeric, backslash, or NUL");
        return NULL;
    }
    char close = d == '(' ? ')' : d == '[' ? ']' : d == '{' ? '}' : d == '<' ? '>' : d;
    size_t end = n;
    while (end > i + 1 && pat[end - 1] != close) end--;
    if (end <= i + 1) {
        snprintf(err, errn, "No ending delimiter '%c' found", close);
        return NULL;
    }
    Regex *re = xcalloc(1, sizeof(Regex));
    re->ngroups = 1;
    re->names = xcalloc(2, sizeof(char *));
    RP P = {0};
    P.re = re;
    P.err = err;
    P.errn = errn;
    for (size_t f = end; f < n; f++) {
        switch (pat[f]) {
        case 'i': P.icase = true; break;
        case 'm': P.multi = true; break;
        case 's': P.dotall = true; break;
        case 'x': P.ext = true; break;
        case 'u': P.utf8 = true; break;
        case 'U': P.ungreedy = true; break;
        case 'D': case 'A': case 'S': case 'X': case 'J': case '\n': case '\r': case ' ': break;
        default:
            snprintf(err, errn, "Unknown modifier '%c'", pat[f]);
            free(re);
            return NULL;
        }
        if (pat[f] == 'A') re->anchored = true;
    }
    P.p = pat + i + 1;
    P.n = end - 1 - (i + 1);
    Frag f = parse_alt(&P);
    if (!P.failed && P.i < P.n) rfail(&P, "unmatched closing parenthesis");
    if (P.failed) {
        re_free(re);
        return NULL;
    }
    RNode *e = rnode(&P, R_END);
    f.tail->next = e;
    re->head = f.head;
    if (f.head->type == R_SBEGIN || (f.head->type == R_BOL && !f.head->multi)) re->anchored = true;
    return re;
}

void re_free(Regex *re) {
    if (!re) return;
    for (int i = 0; i < re->nall; i++) {
        free(re->all[i]->ranges);
        free(re->all[i]->alts);
        free(re->all[i]);
    }
    free(re->all);
    for (int i = 0; i < re->ngroups; i++) free(re->names[i]);
    free(re->names);
    free(re);
}

int re_ngroups(Regex *re) { return re->ngroups; }
const char *re_group_name(Regex *re, int i) { return i < re->ngroups ? re->names[i] : NULL; }

// --- matching -----------------------------------------------------------------------------------

static int fold(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

// does node n (a single-character node) match at i? returns the length or 0
static int one(Ctx *x, RNode *n, int i) {
    if (i >= x->n) return 0;
    int c = x->s[i];
    switch (n->type) {
    case R_CHAR:
        if (c == n->c || (n->icase && fold(c) == fold(n->c))) return 1;
        return 0;
    case R_ANY:
        if (!n->dotall && c == '\n') return 0;
        if (n->utf8 && c >= 0xC0) {
            int len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
            return i + len <= x->n ? len : 1;
        }
        return 1;
    case R_CLASS: {
        if (n->utf8 && c >= 0x80) {
            size_t j = i;
            uint32_t cp = read_utf8((const char *)x->s, x->n, &j);
            bool in = false;
            for (int k = 0; k < n->nranges; k++)
                if (cp >= n->ranges[2 * k] && cp <= n->ranges[2 * k + 1]) in = true;
            return in != n->neg ? (int)(j - i) : 0;
        }
        bool in = getbit(n->bits, c);
        return in != n->neg ? 1 : 0;
    }
    }
    return 0;
}

static bool m(Ctx *x, RNode *n, int i);

static bool rep_loop(Ctx *x, RNode *r, int i) {
    int id = r->id;
    int c = x->cnt[id];
    if (c < r->min) {
        x->cnt[id] = c + 1;
        int saved = x->iter[id];
        x->iter[id] = i;
        bool ok = m(x, r->body, i);
        x->cnt[id] = c;
        x->iter[id] = saved;
        return ok;
    }
    if (r->lazy) {
        if (m(x, r->next, i)) return true;
        if (r->max >= 0 && c >= r->max) return false;
        x->cnt[id] = c + 1;
        int saved = x->iter[id];
        x->iter[id] = i;
        bool ok = m(x, r->body, i);
        x->cnt[id] = c;
        x->iter[id] = saved;
        return ok;
    }
    if (r->max < 0 || c < r->max) {
        x->cnt[id] = c + 1;
        int saved = x->iter[id];
        x->iter[id] = i;
        bool ok = m(x, r->body, i);
        x->cnt[id] = c;
        x->iter[id] = saved;
        if (ok) return true;
    }
    return m(x, r->next, i);
}

static bool m(Ctx *x, RNode *n, int i) {
    for (;;) {
        if (++x->steps > 20000000) {
            x->error = true;
            return false;
        }
        if (x->error) return false;
        switch (n->type) {
        case R_CHAR:
        case R_ANY:
        case R_CLASS: {
            int len = one(x, n, i);
            if (!len) return false;
            i += len;
            n = n->next;
            continue;
        }
        case R_EMPTY: n = n->next; continue;
        case R_BOL:
            if (i == 0 || (n->multi && x->s[i - 1] == '\n')) {
                n = n->next;
                continue;
            }
            return false;
        case R_EOL:
            if (i == x->n || (n->multi && x->s[i] == '\n') || (!n->multi && i == x->n - 1 && x->s[i] == '\n')) {
                n = n->next;
                continue;
            }
            return false;
        case R_SBEGIN:
            if (i != 0) return false;
            n = n->next;
            continue;
        case R_SEND:
            if (i != x->n) return false;
            n = n->next;
            continue;
        case R_SENDNL:
            if (!(i == x->n || (i == x->n - 1 && x->s[i] == '\n'))) return false;
            n = n->next;
            continue;
        case R_WORDB:
        case R_NWORDB: {
            bool a = i > 0 && is_word(x->s[i - 1]), b = i < x->n && is_word(x->s[i]);
            if ((a != b) != (n->type == R_WORDB)) return false;
            n = n->next;
            continue;
        }
        case R_GSTART: {
            int old = x->open[n->group];
            x->open[n->group] = i;
            if (m(x, n->next, i)) return true;
            x->open[n->group] = old;
            return false;
        }
        case R_GEND: {
            int g = n->group;
            int os = x->caps[2 * g], oe = x->caps[2 * g + 1];
            x->caps[2 * g] = x->open[g];
            x->caps[2 * g + 1] = i;
            if (m(x, n->next, i)) return true;
            x->caps[2 * g] = os;
            x->caps[2 * g + 1] = oe;
            return false;
        }
        case R_ALT:
            for (int k = 0; k < n->nalts; k++)
                if (m(x, n->alts[k], i)) return true;
            return false;
        case R_REP: {
            if (n->simple) {
                // a single-character body: count matches, then back off
                int max = n->max < 0 ? INT32_MAX : n->max;
                int stack_pos[64];
                int *pos = stack_pos;
                int cap = 64, k = 0;
                pos[0] = i;
                int j = i;
                while (k < max) {
                    int len = one(x, n->body, j);
                    if (!len) break;
                    j += len;
                    k++;
                    if (k >= cap) {
                        int *np = xmalloc(sizeof(int) * cap * 2);
                        memcpy(np, pos, sizeof(int) * cap);
                        if (pos != stack_pos) free(pos);
                        pos = np;
                        cap *= 2;
                    }
                    pos[k] = j;
                }
                bool ok = false;
                if (k >= n->min) {
                    if (n->lazy) {
                        for (int c = n->min; c <= k && !ok; c++) ok = m(x, n->next, pos[c]);
                    } else {
                        for (int c = k; c >= n->min && !ok; c--) ok = m(x, n->next, pos[c]);
                    }
                }
                if (pos != stack_pos) free(pos);
                return ok;
            }
            int id = n->id;
            int oc = x->cnt[id], oi = x->iter[id];
            x->cnt[id] = 0;
            x->iter[id] = -1;
            bool ok = rep_loop(x, n, i);
            x->cnt[id] = oc;
            x->iter[id] = oi;
            return ok;
        }
        case R_REPEND: {
            RNode *r = n->rep;
            if (x->iter[r->id] == i && x->cnt[r->id] > r->min) return false; // an empty iteration: stop looping
            if (x->iter[r->id] == i && x->cnt[r->id] >= r->min) return m(x, r->next, i);
            return rep_loop(x, r, i);
        }
        case R_BACKREF: {
            int g = n->group;
            if (g < 0 || g >= x->re->ngroups || x->caps[2 * g] < 0) return false;
            int s = x->caps[2 * g], len = x->caps[2 * g + 1] - s;
            if (i + len > x->n) return false;
            for (int k = 0; k < len; k++) {
                int a = x->s[s + k], b = x->s[i + k];
                if (a != b && !(n->icase && fold(a) == fold(b))) return false;
            }
            i += len;
            n = n->next;
            continue;
        }
        case R_LOOK: {
            bool found = false;
            int save_target = x->target;
            if (!n->behind) {
                x->target = -1;
                found = m(x, n->body, i);
            } else {
                x->target = i;
                for (int j = i; j >= 0 && !found; j--) found = m(x, n->body, j);
            }
            x->target = save_target;
            if (found == n->neg) return false;
            n = n->next;
            continue;
        }
        case R_SUCCEED: return x->target < 0 || i == x->target;
        case R_END: x->end = i; return true;
        }
        return false;
    }
}

int re_match(Regex *re, const char *s, size_t n, size_t start, int *caps) {
    Ctx x = {0};
    x.re = re;
    x.s = (const uint8_t *)s;
    x.n = (int)n;
    x.caps = caps;
    int ng = re->ngroups;
    int open_buf[32], cnt_buf[32], iter_buf[32];
    x.open = ng <= 32 ? open_buf : xmalloc(sizeof(int) * ng);
    x.cnt = re->nreps <= 32 ? cnt_buf : xmalloc(sizeof(int) * re->nreps);
    x.iter = re->nreps <= 32 ? iter_buf : xmalloc(sizeof(int) * re->nreps);
    x.target = -1;
    int result = 0;
    RNode *h = re->head;
    for (size_t pos = start; pos <= n; pos++) {
        if (re->anchored && pos != start) break;
        if (h->type == R_CHAR && !h->icase) {
            const void *p = memchr(s + pos, h->c, n - pos);
            if (!p) break;
            pos = (const char *)p - s;
        }
        for (int g = 0; g < 2 * ng; g++) caps[g] = -1;
        for (int g = 0; g < ng; g++) x.open[g] = -1;
        for (int r = 0; r < re->nreps; r++) x.cnt[r] = 0, x.iter[r] = -1;
        if (m(&x, h, (int)pos)) {
            caps[0] = (int)pos;
            caps[1] = x.end;
            result = 1;
            break;
        }
        if (x.error) {
            result = -1;
            break;
        }
    }
    if (x.open != open_buf) free(x.open);
    if (x.cnt != cnt_buf) free(x.cnt);
    if (x.iter != iter_buf) free(x.iter);
    return result;
}

// compiled patterns are cached by their text
Regex *re_cached(VM *vm, Str *pattern) {
    static Arr *cache;
    if (!cache) cache = arr_new(16);
    Value *v = arr_get_str(cache, pattern);
    if (v) return v->p;
    char err[200];
    Regex *re = re_compile(pattern->data, pattern->len, err, sizeof(err));
    if (!re) {
        php_warning(vm, "preg_match(): %s", err);
        return NULL;
    }
    if (cache->count > 4096) {
        decref(v_arr(cache));
        cache = arr_new(16);
    }
    arr_set_str(cache, pattern, v_ptr(re));
    return re;
}
