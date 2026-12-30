// Regular expressions with Perl's syntax: a pattern is parsed to a tree, the
// tree compiled to instructions, and the instructions run by a backtracking
// matcher with an explicit stack.
//
// Supported: literals, . [...] [^...] POSIX classes, \d \w \s \h \v \N and
// their negations, ^ $ \A \z \Z \b \B \G, groups (...) (?:...) (?<name>...)
// (?i) (?^i:...) (?#...), alternation, * + ? {n,m} and their lazy and
// possessive forms, backreferences \1 \g{1} \k<name>, lookahead (?= ...)
// (?! ...) and lookbehind (?<= ...) (?<! ...), and the flags i m s x g.

enum {
    RX_CHAR, RX_ANY, RX_ANYNL, RX_CLASS, RX_BOL, RX_EOL, RX_MBOL, RX_MEOL, RX_BOS, RX_EOS, RX_EOSNL, RX_WORDB,
    RX_NWORDB, RX_GPOS, RX_SPLIT, RX_JMP, RX_SAVE, RX_BACKREF, RX_BACKREFI, RX_LOOK, RX_STAR, RX_MARK, RX_CHECK,
    RX_MATCH, RX_FAIL, RX_KEEP,
};

typedef struct RxInst {
    uint8_t op;
    uint8_t greedy;
    int16_t look; // lookaround: 0 (?=  1 (?!  2 (?<=  3 (?<!
    int x, y;     // jump targets, slot numbers, counts
    int min, max; // RX_STAR
    int item;     // RX_STAR: the instruction it repeats
    uint8_t c;
} RxInst;

typedef struct Regex {
    RxInst *code;
    int ncode, cap;
    uint8_t (*sets)[32];
    int nsets;
    int ngroups;   // capture groups, not counting group 0
    char **names;  // group names (NULL for unnamed), index = group number
    char *src;     // the pattern as written
    size_t srclen;
    int flags;
    // a literal every match starts with (for a quick scan), or none
    char *prefix;
    size_t prefixlen;
    bool anchored; // starts with \A or ^ (without /m)
} Regex;

#define RXF_I 1
#define RXF_M 2
#define RXF_S 4
#define RXF_X 8
#define RXF_N 16

// --- the tree ---

enum { RN_CHAR, RN_ANY, RN_CLASS, RN_ASSERT, RN_CAT, RN_ALT, RN_GROUP, RN_REPEAT, RN_BACKREF, RN_LOOK, RN_EMPTY, RN_KEEP };

typedef struct RNode {
    int t;
    int c;       // char, assertion op, group number (-1 non-capturing), backref number
    int set;     // class index
    int min, max; // repeat; max -1 for unlimited
    int greedy;   // 1 greedy, 0 lazy, 2 possessive
    int look;
    bool icase, dotall;
    struct RNode **k;
    int nk, capk;
} RNode;

typedef struct RxParser {
    const char *s;
    size_t n, i;
    int flags;
    Regex *re;
    char err[128];
    RNode **all; // for freeing
    int nall, capall;
} RxParser;

static RNode *rn_new(RxParser *R, int t) {
    RNode *n = xcalloc(1, sizeof *n);
    n->t = t;
    if (R->nall == R->capall) {
        R->capall = R->capall ? R->capall * 2 : 64;
        R->all = xrealloc(R->all, R->capall * sizeof(RNode *));
    }
    R->all[R->nall++] = n;
    return n;
}

static void rn_add(RNode *p, RNode *k) {
    if (p->nk == p->capk) {
        p->capk = p->capk ? p->capk * 2 : 4;
        p->k = xrealloc(p->k, p->capk * sizeof(RNode *));
    }
    p->k[p->nk++] = k;
}

static int rx_new_set(Regex *re) {
    re->sets = xrealloc(re->sets, (re->nsets + 1) * 32);
    memset(re->sets[re->nsets], 0, 32);
    return re->nsets++;
}

static void set_add(uint8_t *set, int c) { set[(c & 255) >> 3] |= 1 << (c & 7); }
static bool set_has(const uint8_t *set, int c) { return set[(c & 255) >> 3] & (1 << (c & 7)); }

static bool is_wordc(int c) { return isalnum(c) || c == '_'; }

static void set_add_class(uint8_t *set, char cls) {
    for (int c = 0; c < 256; c++) {
        bool in;
        switch (cls) {
        case 'd': in = isdigit(c); break;
        case 'D': in = !isdigit(c); break;
        case 'w': in = is_wordc(c); break;
        case 'W': in = !is_wordc(c); break;
        case 's': in = c == ' ' || (c >= 9 && c <= 13); break;
        case 'S': in = !(c == ' ' || (c >= 9 && c <= 13)); break;
        case 'h': in = c == ' ' || c == '\t'; break;
        case 'H': in = !(c == ' ' || c == '\t'); break;
        case 'v': in = c >= 10 && c <= 13; break;
        case 'V': in = !(c >= 10 && c <= 13); break;
        case 'N': in = c != '\n'; break;
        default: in = false;
        }
        if (in) set_add(set, c);
    }
}

static bool posix_class(const char *name, size_t n, uint8_t *set, bool neg) {
    static const char *names[] = {"alpha", "digit", "alnum", "space", "upper", "lower", "punct", "xdigit", "word", "blank", "cntrl", "print", "graph", NULL};
    int which = -1;
    for (int i = 0; names[i]; i++)
        if (strlen(names[i]) == n && !strncmp(names[i], name, n)) which = i;
    if (which < 0) return false;
    for (int c = 0; c < 256; c++) {
        bool in;
        switch (which) {
        case 0: in = isalpha(c); break;
        case 1: in = isdigit(c); break;
        case 2: in = isalnum(c); break;
        case 3: in = isspace(c); break;
        case 4: in = isupper(c); break;
        case 5: in = islower(c); break;
        case 6: in = ispunct(c); break;
        case 7: in = isxdigit(c); break;
        case 8: in = is_wordc(c); break;
        case 9: in = c == ' ' || c == '\t'; break;
        case 10: in = iscntrl(c); break;
        case 11: in = isprint(c); break;
        default: in = isgraph(c); break;
        }
        if (in != neg) set_add(set, c);
    }
    return true;
}

static RNode *rx_alt(RxParser *R);

static int rx_peek(RxParser *R) { return R->i < R->n ? (unsigned char)R->s[R->i] : -1; }

static void rx_skip_x(RxParser *R) {
    if (!(R->flags & RXF_X)) return;
    for (;;) {
        while (R->i < R->n && isspace((unsigned char)R->s[R->i])) R->i++;
        if (R->i < R->n && R->s[R->i] == '#') {
            while (R->i < R->n && R->s[R->i] != '\n') R->i++;
            continue;
        }
        break;
    }
}

// an escape that stands for one character: \n \t \x41 \x{263A} \0 \cA
static int rx_char_escape(RxParser *R, char c) {
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'e': return 27;
    case 'a': return 7;
    case '0': {
        int v = 0;
        for (int k = 0; k < 2 && R->i < R->n && R->s[R->i] >= '0' && R->s[R->i] <= '7'; k++) v = v * 8 + (R->s[R->i++] - '0');
        return v;
    }
    case 'x': {
        int v = 0;
        if (R->i < R->n && R->s[R->i] == '{') {
            R->i++;
            while (R->i < R->n && R->s[R->i] != '}') {
                if (isxdigit((unsigned char)R->s[R->i])) v = v * 16 + hexval(R->s[R->i]);
                R->i++;
            }
            R->i++;
        } else
            for (int k = 0; k < 2 && R->i < R->n && isxdigit((unsigned char)R->s[R->i]); k++) v = v * 16 + hexval(R->s[R->i++]);
        return v & 255;
    }
    case 'c':
        if (R->i < R->n) return toupper((unsigned char)R->s[R->i++]) ^ 64;
        return 'c';
    }
    return (unsigned char)c;
}

static void set_add_icase(uint8_t *set, int c, bool icase) {
    set_add(set, c);
    if (icase && isalpha(c)) {
        set_add(set, tolower(c));
        set_add(set, toupper(c));
    }
}

static RNode *rx_class(RxParser *R) {
    // after [
    RNode *n = rn_new(R, RN_CLASS);
    n->set = rx_new_set(R->re);
    uint8_t set[32] = {0};
    bool neg = false;
    bool icase = R->flags & RXF_I;
    if (rx_peek(R) == '^') {
        neg = true;
        R->i++;
    }
    bool first = true;
    for (;;) {
        if (R->i >= R->n) {
            snprintf(R->err, sizeof R->err, "Unmatched [ in regex");
            return n;
        }
        int c = (unsigned char)R->s[R->i];
        if (c == ']' && !first) {
            R->i++;
            break;
        }
        first = false;
        int lo;
        if (c == '[' && R->i + 1 < R->n && R->s[R->i + 1] == ':') {
            const char *e = strstr(R->s + R->i + 2, ":]");
            if (e && e < R->s + R->n) {
                const char *nm = R->s + R->i + 2;
                bool pneg = *nm == '^';
                if (pneg) nm++;
                if (posix_class(nm, e - nm, set, pneg)) {
                    R->i = e - R->s + 2;
                    continue;
                }
            }
        }
        R->i++;
        if (c == '\\' && R->i < R->n) {
            char d = R->s[R->i++];
            if (strchr("dDwWsShHvVN", d)) {
                set_add_class(set, d);
                continue;
            }
            lo = rx_char_escape(R, d);
            if (d == 'b') lo = '\b';
        } else
            lo = c;
        // a range a-z
        if (R->i + 1 < R->n && R->s[R->i] == '-' && R->s[R->i + 1] != ']') {
            R->i++;
            int hi = (unsigned char)R->s[R->i++];
            if (hi == '\\' && R->i < R->n) hi = rx_char_escape(R, R->s[R->i++]);
            for (int x = lo; x <= hi; x++) set_add_icase(set, x, icase);
            continue;
        }
        set_add_icase(set, lo, icase);
    }
    if (neg)
        for (int i = 0; i < 32; i++) set[i] = ~set[i];
    memcpy(R->re->sets[n->set], set, 32);
    return n;
}

static RNode *rx_char_node(RxParser *R, int c) {
    if ((R->flags & RXF_I) && isalpha(c)) {
        RNode *n = rn_new(R, RN_CLASS);
        n->set = rx_new_set(R->re);
        set_add(R->re->sets[n->set], tolower(c));
        set_add(R->re->sets[n->set], toupper(c));
        return n;
    }
    RNode *n = rn_new(R, RN_CHAR);
    n->c = c;
    return n;
}

static RNode *rx_set_node(RxParser *R, char cls) {
    RNode *n = rn_new(R, RN_CLASS);
    n->set = rx_new_set(R->re);
    set_add_class(R->re->sets[n->set], cls);
    return n;
}

static int rx_group_by_name(Regex *re, const char *name, size_t n) {
    for (int g = 1; g <= re->ngroups; g++)
        if (re->names && re->names[g] && strlen(re->names[g]) == n && !strncmp(re->names[g], name, n)) return g;
    return -1;
}

static int rx_parse_flags(RxParser *R, int flags) {
    // i m s x n, and - to turn off; ^ resets to defaults
    bool off = false;
    while (R->i < R->n) {
        char c = R->s[R->i];
        int f = c == 'i' ? RXF_I : c == 'm' ? RXF_M : c == 's' ? RXF_S : c == 'x' ? RXF_X : c == 'n' ? RXF_N : 0;
        if (c == '^') {
            flags &= ~(RXF_I | RXF_M | RXF_S | RXF_X | RXF_N);
            R->i++;
            continue;
        }
        if (c == '-') {
            off = true;
            R->i++;
            continue;
        }
        if (!f) break;
        if (off) flags &= ~f;
        else flags |= f;
        R->i++;
    }
    return flags;
}

static RNode *rx_atom(RxParser *R) {
    rx_skip_x(R);
    int c = rx_peek(R);
    if (c < 0) return NULL;
    R->i++;
    switch (c) {
    case '.': {
        RNode *n = rn_new(R, RN_ANY);
        n->dotall = R->flags & RXF_S;
        return n;
    }
    case '^': {
        RNode *n = rn_new(R, RN_ASSERT);
        n->c = (R->flags & RXF_M) ? RX_MBOL : RX_BOL;
        return n;
    }
    case '$': {
        RNode *n = rn_new(R, RN_ASSERT);
        n->c = (R->flags & RXF_M) ? RX_MEOL : RX_EOL;
        return n;
    }
    case '[': return rx_class(R);
    case '(': {
        int saved = R->flags;
        RNode *g = rn_new(R, RN_GROUP);
        g->c = -1;
        if (rx_peek(R) == '?') {
            R->i++;
            int d = rx_peek(R);
            if (d == '#') { // a comment
                while (R->i < R->n && R->s[R->i] != ')') R->i++;
                R->i++;
                return rn_new(R, RN_EMPTY);
            }
            if (d == ':') {
                R->i++;
            } else if (d == '=' || d == '!') {
                R->i++;
                RNode *l = rn_new(R, RN_LOOK);
                l->look = d == '=' ? 0 : 1;
                rn_add(l, rx_alt(R));
                if (rx_peek(R) != ')') snprintf(R->err, sizeof R->err, "Unmatched ( in regex");
                R->i++;
                R->flags = saved;
                return l;
            } else if (d == '<' && R->i + 1 < R->n && (R->s[R->i + 1] == '=' || R->s[R->i + 1] == '!')) {
                bool neg = R->s[R->i + 1] == '!';
                R->i += 2;
                RNode *l = rn_new(R, RN_LOOK);
                l->look = neg ? 3 : 2;
                rn_add(l, rx_alt(R));
                if (rx_peek(R) != ')') snprintf(R->err, sizeof R->err, "Unmatched ( in regex");
                R->i++;
                R->flags = saved;
                return l;
            } else if (d == '<' || d == 'P' || d == '\'') {
                // a named group (?<name>...) (?P<name>...) (?'name'...)
                if (d == 'P') R->i++;
                char close = R->s[R->i] == '\'' ? '\'' : '>';
                R->i++;
                size_t st = R->i;
                while (R->i < R->n && R->s[R->i] != close) R->i++;
                g->c = ++R->re->ngroups;
                R->re->names = xrealloc(R->re->names, (R->re->ngroups + 1) * sizeof(char *));
                R->re->names[g->c] = xstrndup(R->s + st, R->i - st);
                R->i++;
            } else if (d == '>') { // atomic: treated as a plain group
                R->i++;
            } else if (d == '|') { // branch reset: treated as a plain group
                R->i++;
            } else {
                int f = rx_parse_flags(R, R->flags);
                if (rx_peek(R) == ')') { // (?i) for the rest of the group
                    R->i++;
                    R->flags = f;
                    return rn_new(R, RN_EMPTY);
                }
                if (rx_peek(R) == ':') R->i++;
                R->flags = f;
            }
        } else if (!(R->flags & RXF_N)) {
            g->c = ++R->re->ngroups;
            R->re->names = xrealloc(R->re->names, (R->re->ngroups + 1) * sizeof(char *));
            R->re->names[g->c] = NULL;
        }
        rn_add(g, rx_alt(R));
        if (rx_peek(R) != ')') snprintf(R->err, sizeof R->err, "Unmatched ( in regex");
        R->i++;
        R->flags = saved;
        return g;
    }
    case '\\': {
        if (R->i >= R->n) return rx_char_node(R, '\\');
        char d = R->s[R->i++];
        if (strchr("dDwWsShHvVN", d)) {
            if (d == 'N' && rx_peek(R) == '{') { // \N{U+..}: not supported, take as text
            }
            return rx_set_node(R, d);
        }
        RNode *a = NULL;
        switch (d) {
        case 'b': a = rn_new(R, RN_ASSERT); a->c = RX_WORDB; return a;
        case 'B': a = rn_new(R, RN_ASSERT); a->c = RX_NWORDB; return a;
        case 'A': a = rn_new(R, RN_ASSERT); a->c = RX_BOS; return a;
        case 'z': a = rn_new(R, RN_ASSERT); a->c = RX_EOS; return a;
        case 'Z': a = rn_new(R, RN_ASSERT); a->c = RX_EOSNL; return a;
        case 'G': a = rn_new(R, RN_ASSERT); a->c = RX_GPOS; return a;
        case 'K': return rn_new(R, RN_KEEP);
        case 'R': { // a line break: \r\n or one of \n \v \f \r
            RNode *alt = rn_new(R, RN_ALT);
            RNode *crlf = rn_new(R, RN_CAT);
            rn_add(crlf, rx_char_node(R, '\r'));
            rn_add(crlf, rx_char_node(R, '\n'));
            rn_add(alt, crlf);
            rn_add(alt, rx_set_node(R, 'v'));
            return alt;
        }
        case 'g': case 'k': {
            int num = -1;
            if (rx_peek(R) == '{' || rx_peek(R) == '<' || rx_peek(R) == '\'') {
                char close = rx_peek(R) == '{' ? '}' : rx_peek(R) == '<' ? '>' : '\'';
                R->i++;
                size_t st = R->i;
                while (R->i < R->n && R->s[R->i] != close) R->i++;
                if (isdigit((unsigned char)R->s[st]) || R->s[st] == '-') {
                    num = atoi(R->s + st);
                    if (num < 0) num = R->re->ngroups + 1 + num;
                } else
                    num = rx_group_by_name(R->re, R->s + st, R->i - st);
                R->i++;
            } else {
                num = 0;
                while (isdigit(rx_peek(R))) num = num * 10 + (R->s[R->i++] - '0');
            }
            RNode *b = rn_new(R, RN_BACKREF);
            b->c = num;
            b->icase = R->flags & RXF_I;
            return b;
        }
        }
        if (d >= '1' && d <= '9') {
            int num = d - '0';
            while (isdigit(rx_peek(R)) && num * 10 + (R->s[R->i] - '0') <= R->re->ngroups) num = num * 10 + (R->s[R->i++] - '0');
            RNode *b = rn_new(R, RN_BACKREF);
            b->c = num;
            b->icase = R->flags & RXF_I;
            return b;
        }
        return rx_char_node(R, rx_char_escape(R, d));
    }
    }
    return rx_char_node(R, c);
}

static RNode *rx_quant(RxParser *R) {
    RNode *a = rx_atom(R);
    if (!a) return NULL;
    for (;;) {
        rx_skip_x(R);
        int c = rx_peek(R);
        int min, max;
        if (c == '*') min = 0, max = -1;
        else if (c == '+') min = 1, max = -1;
        else if (c == '?') min = 0, max = 1;
        else if (c == '{') {
            size_t j = R->i + 1;
            int lo = 0, hi;
            bool digits = false;
            while (j < R->n && isdigit((unsigned char)R->s[j])) lo = lo * 10 + (R->s[j++] - '0'), digits = true;
            if (j < R->n && R->s[j] == '}' && digits) {
                hi = lo;
            } else if (j < R->n && R->s[j] == ',') {
                j++;
                if (j < R->n && R->s[j] == '}')
                    hi = -1;
                else {
                    hi = 0;
                    bool d2 = false;
                    while (j < R->n && isdigit((unsigned char)R->s[j])) hi = hi * 10 + (R->s[j++] - '0'), d2 = true;
                    if (!d2 || j >= R->n || R->s[j] != '}') return a;
                }
                if (!digits) lo = 0;
                if (!digits && hi < 0) return a; // {,} is literal
            } else
                return a; // a literal {
            R->i = j;
            min = lo;
            max = hi;
        } else
            return a;
        R->i++;
        RNode *r = rn_new(R, RN_REPEAT);
        r->min = min;
        r->max = max;
        r->greedy = 1;
        if (rx_peek(R) == '?') {
            r->greedy = 0;
            R->i++;
        } else if (rx_peek(R) == '+') {
            r->greedy = 2;
            R->i++;
        }
        rn_add(r, a);
        a = r;
    }
}

static RNode *rx_cat(RxParser *R) {
    RNode *cat = rn_new(R, RN_CAT);
    for (;;) {
        rx_skip_x(R);
        int c = rx_peek(R);
        if (c < 0 || c == '|' || c == ')') break;
        RNode *q = rx_quant(R);
        if (!q) break;
        rn_add(cat, q);
    }
    return cat;
}

static RNode *rx_alt(RxParser *R) {
    RNode *first = rx_cat(R);
    if (rx_peek(R) != '|') return first;
    RNode *alt = rn_new(R, RN_ALT);
    rn_add(alt, first);
    while (rx_peek(R) == '|') {
        R->i++;
        rn_add(alt, rx_cat(R));
    }
    return alt;
}

// --- code generation ---

static int rx_emit(Regex *re, int op) {
    if (re->ncode == re->cap) {
        re->cap = re->cap ? re->cap * 2 : 32;
        re->code = xrealloc(re->code, re->cap * sizeof(RxInst));
    }
    memset(&re->code[re->ncode], 0, sizeof(RxInst));
    re->code[re->ncode].op = op;
    return re->ncode++;
}

static bool rx_single(RNode *n) { return n->t == RN_CHAR || n->t == RN_ANY || n->t == RN_CLASS; }

static bool rx_can_be_empty(RNode *n) {
    switch (n->t) {
    case RN_CHAR: case RN_ANY: case RN_CLASS: return false;
    case RN_CAT:
        for (int i = 0; i < n->nk; i++)
            if (!rx_can_be_empty(n->k[i])) return false;
        return true;
    case RN_ALT:
        for (int i = 0; i < n->nk; i++)
            if (rx_can_be_empty(n->k[i])) return true;
        return false;
    case RN_GROUP: return rx_can_be_empty(n->k[0]);
    case RN_REPEAT: return n->min == 0 || rx_can_be_empty(n->k[0]);
    default: return true;
    }
}

static int rx_nregs;

static void rx_gen(Regex *re, RNode *n);

static void rx_gen_single(Regex *re, RNode *n) {
    int p;
    switch (n->t) {
    case RN_CHAR:
        p = rx_emit(re, RX_CHAR);
        re->code[p].c = (uint8_t)n->c;
        break;
    case RN_ANY: rx_emit(re, n->dotall ? RX_ANYNL : RX_ANY); break;
    case RN_CLASS:
        p = rx_emit(re, RX_CLASS);
        re->code[p].x = n->set;
        break;
    }
}

static void rx_gen(Regex *re, RNode *n) {
    switch (n->t) {
    case RN_CHAR: case RN_ANY: case RN_CLASS: rx_gen_single(re, n); break;
    case RN_EMPTY: break;
    case RN_KEEP: rx_emit(re, RX_KEEP); break;
    case RN_ASSERT: rx_emit(re, n->c); break;
    case RN_CAT:
        for (int i = 0; i < n->nk; i++) rx_gen(re, n->k[i]);
        break;
    case RN_ALT: {
        // SPLIT L1, next; L1: a; JMP end; next: SPLIT L2, next2; ...
        int *jumps = xmalloc(n->nk * sizeof(int));
        for (int i = 0; i < n->nk; i++) {
            if (i < n->nk - 1) {
                int sp = rx_emit(re, RX_SPLIT);
                re->code[sp].x = re->ncode;
                rx_gen(re, n->k[i]);
                jumps[i] = rx_emit(re, RX_JMP);
                re->code[sp].y = re->ncode;
            } else {
                rx_gen(re, n->k[i]);
                jumps[i] = -1;
            }
        }
        for (int i = 0; i < n->nk; i++)
            if (jumps[i] >= 0) re->code[jumps[i]].x = re->ncode;
        free(jumps);
        break;
    }
    case RN_GROUP:
        if (n->c >= 0) {
            int s = rx_emit(re, RX_SAVE);
            re->code[s].x = n->c * 2;
        }
        rx_gen(re, n->k[0]);
        if (n->c >= 0) {
            int s = rx_emit(re, RX_SAVE);
            re->code[s].x = n->c * 2 + 1;
        }
        break;
    case RN_BACKREF: {
        int p = rx_emit(re, n->icase ? RX_BACKREFI : RX_BACKREF);
        re->code[p].x = n->c;
        break;
    }
    case RN_LOOK: {
        // LOOK kind, x = end of the sub-program; the sub-program ends with MATCH
        int p = rx_emit(re, RX_LOOK);
        re->code[p].look = n->look;
        rx_gen(re, n->k[0]);
        rx_emit(re, RX_MATCH);
        re->code[p].x = re->ncode;
        break;
    }
    case RN_REPEAT: {
        RNode *k = n->k[0];
        if (rx_single(k)) {
            int p = rx_emit(re, RX_STAR);
            re->code[p].min = n->min;
            re->code[p].max = n->max;
            re->code[p].greedy = n->greedy;
            re->code[p].item = re->ncode;
            rx_gen_single(re, k);
            re->code[p].x = re->ncode; // continue here
            return;
        }
        // copies for the minimum, then optional copies or a loop
        int copies = n->min;
        if (copies > 1000) copies = 1000;
        for (int i = 0; i < copies; i++) rx_gen(re, k);
        bool empty = rx_can_be_empty(k);
        if (n->max < 0) {
            // L: SPLIT body, end (greedy) ; body: [MARK r] k [CHECK r] JMP L
            int reg = empty ? rx_nregs++ : -1;
            int L = rx_emit(re, RX_SPLIT);
            int body = re->ncode;
            if (empty) {
                int m = rx_emit(re, RX_MARK);
                re->code[m].x = reg;
            }
            rx_gen(re, k);
            if (empty) {
                int c = rx_emit(re, RX_CHECK);
                re->code[c].x = reg;
            }
            int j = rx_emit(re, RX_JMP);
            re->code[j].x = L;
            if (n->greedy) {
                re->code[L].x = body;
                re->code[L].y = re->ncode;
            } else {
                re->code[L].x = re->ncode;
                re->code[L].y = body;
            }
        } else {
            int opt = n->max - n->min;
            if (opt > 1000) opt = 1000;
            int *splits = xmalloc((opt + 1) * sizeof(int));
            for (int i = 0; i < opt; i++) {
                splits[i] = rx_emit(re, RX_SPLIT);
                int body = re->ncode;
                rx_gen(re, k);
                re->code[splits[i]].x = body; // patched below for lazy
            }
            for (int i = 0; i < opt; i++) {
                int body = re->code[splits[i]].x;
                if (n->greedy) {
                    re->code[splits[i]].x = body;
                    re->code[splits[i]].y = re->ncode;
                } else {
                    re->code[splits[i]].x = re->ncode;
                    re->code[splits[i]].y = body;
                }
            }
            free(splits);
        }
        break;
    }
    }
}

// the literal text every match must start with, for scanning
static void rx_find_prefix(Regex *re, RNode *root) {
    Buf b = {0};
    RNode *n = root;
    while (n->t == RN_GROUP && n->c < 0) n = n->k[0];
    if (n->t == RN_CAT) {
        int i = 0;
        if (i < n->nk && n->k[i]->t == RN_ASSERT && (n->k[i]->c == RX_BOS || n->k[i]->c == RX_BOL)) {
            re->anchored = true;
            i++;
        }
        for (; i < n->nk && n->k[i]->t == RN_CHAR; i++) buf_addc(&b, (char)n->k[i]->c);
    } else if (n->t == RN_CHAR)
        buf_addc(&b, (char)n->c);
    else if (n->t == RN_ASSERT && (n->c == RX_BOS || n->c == RX_BOL))
        re->anchored = true;
    re->prefix = b.p;
    re->prefixlen = b.len;
}

static void rx_free(Regex *re) {
    if (!re) return;
    free(re->code);
    free(re->sets);
    if (re->names)
        for (int i = 0; i <= re->ngroups; i++) free(re->names[i]);
    free(re->names);
    free(re->src);
    free(re->prefix);
    free(re);
}

static int rx_flags_from(const char *f) {
    int r = 0;
    for (; f && *f; f++) {
        if (*f == 'i') r |= RXF_I;
        else if (*f == 'm') r |= RXF_M;
        else if (*f == 's') r |= RXF_S;
        else if (*f == 'x') r |= RXF_X;
        else if (*f == 'n') r |= RXF_N;
    }
    return r;
}

static Regex *rx_compile(const char *pat, size_t n, int flags, char *err, size_t errlen) {
    Regex *re = xcalloc(1, sizeof *re);
    re->src = xstrndup(pat, n);
    re->srclen = n;
    re->flags = flags;
    re->names = xcalloc(1, sizeof(char *));
    RxParser R = {.s = pat, .n = n, .flags = flags, .re = re};
    rx_nregs = 0;
    RNode *root = rx_alt(&R);
    if (!R.err[0] && R.i < R.n) snprintf(R.err, sizeof R.err, "Unmatched ) in regex");
    if (R.err[0]) {
        snprintf(err, errlen, "%s; marked by <-- HERE in m/%.*s <-- HERE %.*s/", R.err, (int)(R.i < n ? R.i : n), pat,
                 (int)(n - (R.i < n ? R.i : n)), pat + (R.i < n ? R.i : n));
        for (int i = 0; i < R.nall; i++) {
            free(R.all[i]->k);
            free(R.all[i]);
        }
        free(R.all);
        rx_free(re);
        return NULL;
    }
    int s = rx_emit(re, RX_SAVE);
    re->code[s].x = 0;
    rx_gen(re, root);
    s = rx_emit(re, RX_SAVE);
    re->code[s].x = 1;
    rx_emit(re, RX_MATCH);
    if (!(flags & RXF_I)) rx_find_prefix(re, root);
    else {
        RNode *r = root;
        while (r->t == RN_GROUP && r->c < 0) r = r->k[0];
        if (r->t == RN_CAT && r->nk && r->k[0]->t == RN_ASSERT && (r->k[0]->c == RX_BOS || r->k[0]->c == RX_BOL)) re->anchored = true;
    }
    for (int i = 0; i < R.nall; i++) {
        free(R.all[i]->k);
        free(R.all[i]);
    }
    free(R.all);
    re->flags |= rx_nregs << 8; // the number of loop registers
    return re;
}

// --- matching ---

enum { BT_BRANCH, BT_SAVE, BT_STAR, BT_REG, BT_LOOKEND };

typedef struct Bt {
    int kind;
    int pc;
    int64_t pos;
    int64_t a, b; // BT_SAVE: slot, old value; BT_STAR: count, start; BT_REG: reg, old
} Bt;

typedef struct RxMatch {
    const char *s;
    size_t n;
    int64_t *caps; // 2 per group, -1 if unset
    int ncaps;
    int64_t gpos;  // \G
    int64_t keep;  // \K: where $& starts
} RxMatch;

static bool rx_item_match(Regex *re, RxInst *in, const char *s, size_t n, int64_t pos) {
    if ((size_t)pos >= n) return false;
    unsigned char c = s[pos];
    switch (in->op) {
    case RX_CHAR: return c == in->c;
    case RX_ANY: return c != '\n';
    case RX_ANYNL: return true;
    case RX_CLASS: return set_has(re->sets[in->x], c);
    }
    return false;
}

static int64_t rx_steps;

// runs the program from pc at pos; returns the end position or -1
static int64_t rx_run(Regex *re, int pc0, int64_t pos, RxMatch *m) {
    const char *s = m->s;
    int64_t n = (int64_t)m->n;
    Bt *st = NULL;
    size_t nst = 0, cap = 0;
    int nregs = re->flags >> 8;
    int64_t *regs = nregs ? xcalloc(nregs, sizeof(int64_t)) : NULL;
    for (int i = 0; i < nregs; i++) regs[i] = -1;
    int pc = pc0;
#define PUSH_BT(K, PC, POS, A, B)                                       \
    do {                                                                \
        if (nst == cap) {                                               \
            cap = cap ? cap * 2 : 64;                                   \
            st = xrealloc(st, cap * sizeof(Bt));                        \
        }                                                               \
        st[nst].kind = (K);                                             \
        st[nst].pc = (PC);                                              \
        st[nst].pos = (POS);                                            \
        st[nst].a = (A);                                                \
        st[nst].b = (B);                                                \
        nst++;                                                          \
    } while (0)
    for (;;) {
        RxInst *in = &re->code[pc];
        bool ok = true;
        switch (in->op) {
        case RX_CHAR:
            if (pos < n && (unsigned char)s[pos] == in->c) pos++, pc++;
            else ok = false;
            break;
        case RX_ANY:
            if (pos < n && s[pos] != '\n') pos++, pc++;
            else ok = false;
            break;
        case RX_ANYNL:
            if (pos < n) pos++, pc++;
            else ok = false;
            break;
        case RX_CLASS:
            if (pos < n && set_has(re->sets[in->x], (unsigned char)s[pos])) pos++, pc++;
            else ok = false;
            break;
        case RX_BOL: ok = pos == 0; pc++; break;
        case RX_MBOL: ok = pos == 0 || s[pos - 1] == '\n'; pc++; break;
        case RX_EOL: ok = pos == n || (pos == n - 1 && s[pos] == '\n'); pc++; break;
        case RX_MEOL: ok = pos == n || s[pos] == '\n'; pc++; break;
        case RX_BOS: ok = pos == 0; pc++; break;
        case RX_EOS: ok = pos == n; pc++; break;
        case RX_EOSNL: ok = pos == n || (pos == n - 1 && s[pos] == '\n'); pc++; break;
        case RX_GPOS: ok = pos == m->gpos; pc++; break;
        case RX_WORDB: case RX_NWORDB: {
            bool a = pos > 0 && is_wordc((unsigned char)s[pos - 1]);
            bool b = pos < n && is_wordc((unsigned char)s[pos]);
            ok = (a != b) == (in->op == RX_WORDB);
            pc++;
            break;
        }
        case RX_KEEP:
            m->keep = pos;
            pc++;
            break;
        case RX_SPLIT:
            PUSH_BT(BT_BRANCH, in->y, pos, 0, 0);
            pc = in->x;
            break;
        case RX_JMP: pc = in->x; break;
        case RX_SAVE:
            PUSH_BT(BT_SAVE, 0, 0, in->x, m->caps[in->x]);
            m->caps[in->x] = pos;
            pc++;
            break;
        case RX_MARK:
            PUSH_BT(BT_REG, 0, 0, in->x, regs[in->x]);
            regs[in->x] = pos;
            pc++;
            break;
        case RX_CHECK:
            ok = pos != regs[in->x]; // a loop that matched nothing: stop
            pc++;
            break;
        case RX_BACKREF: case RX_BACKREFI: {
            int g = in->x;
            if (g < 0 || 2 * g + 1 >= m->ncaps || m->caps[2 * g] < 0 || m->caps[2 * g + 1] < 0) {
                ok = false;
                break;
            }
            int64_t a = m->caps[2 * g], len = m->caps[2 * g + 1] - a;
            if (pos + len > n) {
                ok = false;
                break;
            }
            if (in->op == RX_BACKREF)
                ok = !memcmp(s + a, s + pos, len);
            else {
                ok = true;
                for (size_t q = 0; q < (size_t)len && ok; q++)
                    ok = tolower((unsigned char)s[a + q]) == tolower((unsigned char)s[pos + q]);
            }
            if (ok) pos += len;
            pc++;
            break;
        }
        case RX_LOOK: {
            bool found;
            if (in->look <= 1) {
                int64_t *save = xmalloc(m->ncaps * sizeof(int64_t));
                memcpy(save, m->caps, m->ncaps * sizeof(int64_t));
                found = rx_run(re, pc + 1, pos, m) >= 0;
                if (!found || in->look == 1) memcpy(m->caps, save, m->ncaps * sizeof(int64_t));
                free(save);
            } else {
                // lookbehind: some start before pos whose match ends exactly at pos
                found = false;
                int64_t *save = xmalloc(m->ncaps * sizeof(int64_t));
                memcpy(save, m->caps, m->ncaps * sizeof(int64_t));
                for (int64_t start = pos; start >= 0 && !found; start--) {
                    // run the sub-program, which must end exactly at pos
                    int64_t e = rx_run(re, pc + 1, start, m);
                    if (e == pos) found = true;
                    else memcpy(m->caps, save, m->ncaps * sizeof(int64_t));
                    if (pos - start > 255) break;
                }
                if (in->look == 3) memcpy(m->caps, save, m->ncaps * sizeof(int64_t));
                free(save);
            }
            ok = (in->look & 1) ? !found : found;
            pc = in->x;
            break;
        }
        case RX_STAR: {
            RxInst *item = &re->code[in->item];
            int64_t max = in->max < 0 ? INT64_MAX : in->max;
            if (in->greedy) {
                int64_t k = 0;
                while (k < max && rx_item_match(re, item, s, n, pos + k)) k++;
                if (k < in->min) {
                    ok = false;
                    break;
                }
                if (k > in->min && in->greedy == 1) PUSH_BT(BT_STAR, pc, pos, k - 1, 1);
                pos += k;
            } else {
                int64_t k = 0;
                while (k < in->min && rx_item_match(re, item, s, n, pos + k)) k++;
                if (k < in->min) {
                    ok = false;
                    break;
                }
                PUSH_BT(BT_STAR, pc, pos, k + 1, 0);
                pos += k;
            }
            pc = in->x;
            break;
        }
        case RX_MATCH:
            free(st);
            free(regs);
            return pos;
        case RX_FAIL: ok = false; break;
        }
        if (ok) continue;
        // backtrack
        for (;;) {
            if (nst == 0) {
                free(st);
                free(regs);
                return -1;
            }
            Bt *b = &st[--nst];
            if (b->kind == BT_SAVE) {
                m->caps[b->a] = b->b;
                continue;
            }
            if (b->kind == BT_REG) {
                regs[b->a] = b->b;
                continue;
            }
            if (b->kind == BT_BRANCH) {
                pc = b->pc;
                pos = b->pos;
                break;
            }
            if (b->kind == BT_STAR) {
                RxInst *si = &re->code[b->pc];
                int64_t k = b->a;
                if (b->b) { // greedy: try one fewer
                    if (k < si->min) continue;
                    if (k > si->min) PUSH_BT(BT_STAR, b->pc, b->pos, k - 1, 1);
                    pos = b->pos + k;
                    pc = si->x;
                    break;
                } else { // lazy: try one more
                    int64_t max = si->max < 0 ? INT64_MAX : si->max;
                    if (k > max || !rx_item_match(re, &re->code[si->item], s, n, b->pos + k - 1)) continue;
                    int64_t bp = b->pos;
                    PUSH_BT(BT_STAR, b->pc, bp, k + 1, 0);
                    pos = bp + k;
                    pc = si->x;
                    break;
                }
            }
        }
    }
#undef PUSH_BT
}

// finds the first match at or after `start`. caps gets 2*(ngroups+1) offsets.
static bool rx_exec(Regex *re, const char *s, size_t n, size_t start, int64_t *caps, bool notempty_at_start) {
    RxMatch m = {.s = s, .n = n, .caps = caps, .ncaps = 2 * (re->ngroups + 1), .gpos = (int64_t)start};
    for (size_t pos = start; pos <= n; pos++) {
        if (re->prefixlen) {
            if (pos + re->prefixlen > n) return false;
            const char *f = memchr(s + pos, re->prefix[0], n - pos);
            if (!f) return false;
            pos = f - s;
            if (pos + re->prefixlen > n) return false;
            if (memcmp(s + pos, re->prefix, re->prefixlen)) continue;
        }
        for (int i = 0; i < m.ncaps; i++) caps[i] = -1;
        m.keep = -1;
        int64_t e = rx_run(re, 0, pos, &m);
        if (e >= 0) {
            if (notempty_at_start && e == (int64_t)start && pos == start) {
                // an empty match where the last one ended: try further on
                if (re->anchored && !(re->flags & RXF_M)) return false;
                continue;
            }
            if (m.keep >= 0) caps[0] = m.keep;
            return true;
        }
        if (re->anchored && !(re->flags & RXF_M)) return false;
    }
    return false;
}
