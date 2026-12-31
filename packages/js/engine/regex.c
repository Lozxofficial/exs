// Regular expressions: a backtracking matcher over a parsed pattern.

enum { RN_CHAR, RN_ANY, RN_CLASS, RN_BOL, RN_EOL, RN_WORDB, RN_NWORDB, RN_GROUP, RN_ALT, RN_REPEAT, RN_BACKREF,
       RN_LOOK, RN_EMPTY, RN_NAMEDREF };

typedef struct RNode RNode;
struct RNode {
    int type;
    RNode *next;  // the next node in its sequence
    uint32_t c;   // RN_CHAR
    // RN_CLASS: ranges
    uint32_t *ranges;
    int nranges;
    bool negated;
    // groups, repeats, lookaround
    RNode *child;
    RNode **alts;
    int nalts;
    int cap;      // capture index (0 = not capturing)
    int min, max; // repeat; max -1 = unbounded
    bool greedy;
    bool neg, behind;
    Str *name;    // named backreference
    RNode *alloc_next;
};

struct Regex {
    RNode *root;
    RNode *nodes;
    int ncaps;  // capture groups, not counting group 0
    int flags;
    Str **names; // names[i] for group i (NULL if unnamed)
};

typedef struct RP {
    const uint16_t *s;
    uint32_t n, i;
    Regex *re;
    char *err;
    size_t errsz;
    jmp_buf fail;
} RP;

static RNode *rn_new(RP *p, int type) {
    RNode *n = xcalloc(1, sizeof(RNode));
    n->type = type;
    n->alloc_next = p->re->nodes;
    p->re->nodes = n;
    return n;
}

static _Noreturn void rp_error(RP *p, const char *msg) {
    snprintf(p->err, p->errsz, "%s", msg);
    longjmp(p->fail, 1);
}

static void add_range(RNode *n, uint32_t a, uint32_t b) {
    n->ranges = xrealloc(n->ranges, (n->nranges + 1) * 2 * sizeof(uint32_t));
    n->ranges[n->nranges * 2] = a;
    n->ranges[n->nranges * 2 + 1] = b;
    n->nranges++;
}

static void add_class_escape(RNode *n, int c) {
    switch (c) {
    case 'd': add_range(n, '0', '9'); break;
    case 'w': add_range(n, 'a', 'z'); add_range(n, 'A', 'Z'); add_range(n, '0', '9'); add_range(n, '_', '_'); break;
    case 's':
        add_range(n, 9, 13); add_range(n, 32, 32); add_range(n, 0xA0, 0xA0); add_range(n, 0x1680, 0x1680);
        add_range(n, 0x2000, 0x200A); add_range(n, 0x2028, 0x2029); add_range(n, 0x202F, 0x202F);
        add_range(n, 0x205F, 0x205F); add_range(n, 0x3000, 0x3000); add_range(n, 0xFEFF, 0xFEFF);
        break;
    }
}

// complement of a set of ranges, added to n
static void add_negated_escape(RNode *n, int c) {
    RNode tmp = {0};
    add_class_escape(&tmp, c);
    // sort ranges
    for (int i = 0; i < tmp.nranges; i++)
        for (int j = i + 1; j < tmp.nranges; j++)
            if (tmp.ranges[j * 2] < tmp.ranges[i * 2]) {
                uint32_t a = tmp.ranges[i * 2], b = tmp.ranges[i * 2 + 1];
                tmp.ranges[i * 2] = tmp.ranges[j * 2];
                tmp.ranges[i * 2 + 1] = tmp.ranges[j * 2 + 1];
                tmp.ranges[j * 2] = a;
                tmp.ranges[j * 2 + 1] = b;
            }
    uint32_t lo = 0;
    for (int i = 0; i < tmp.nranges; i++) {
        if (tmp.ranges[i * 2] > lo) add_range(n, lo, tmp.ranges[i * 2] - 1);
        lo = tmp.ranges[i * 2 + 1] + 1;
    }
    add_range(n, lo, 0x10FFFF);
    free(tmp.ranges);
}

static int rp_peek(RP *p) { return p->i < p->n ? p->s[p->i] : -1; }

static uint32_t rp_hex(RP *p, int digits) {
    uint32_t v = 0;
    for (int k = 0; k < digits; k++) {
        if (p->i >= p->n) rp_error(p, "Invalid escape");
        int h = hexv(p->s[p->i]);
        if (h < 0) rp_error(p, "Invalid escape");
        v = v * 16 + h;
        p->i++;
    }
    return v;
}

// An escape after '\' that stands for one character.
static uint32_t rp_char_escape(RP *p, int c) {
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'v': return '\v';
    case 'f': return '\f';
    case '0': return 0;
    case 'b': return '\b'; // only inside classes
    case 'c':
        if (p->i < p->n && isalpha(p->s[p->i])) return p->s[p->i++] % 32;
        return '\\';
    case 'x': return rp_hex(p, 2);
    case 'u':
        if (p->i < p->n && p->s[p->i] == '{' && (p->re->flags & RE_U)) {
            p->i++;
            uint32_t v = 0;
            while (p->i < p->n && p->s[p->i] != '}') {
                int h = hexv(p->s[p->i++]);
                if (h < 0) rp_error(p, "Invalid Unicode escape");
                v = v * 16 + h;
            }
            p->i++;
            return v;
        } else {
            uint32_t v = rp_hex(p, 4);
            if (v >= 0xD800 && v < 0xDC00 && p->i + 5 < p->n && p->s[p->i] == '\\' && p->s[p->i + 1] == 'u' &&
                (p->re->flags & RE_U)) {
                uint32_t save = p->i;
                p->i += 2;
                uint32_t lo = rp_hex(p, 4);
                if (lo >= 0xDC00 && lo < 0xE000) return 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                p->i = save;
            }
            return v;
        }
    default: return c;
    }
}

static uint32_t rp_next_char(RP *p) {
    uint32_t c = p->s[p->i++];
    if ((p->re->flags & RE_U) && c >= 0xD800 && c < 0xDC00 && p->i < p->n && p->s[p->i] >= 0xDC00 && p->s[p->i] < 0xE000)
        c = 0x10000 + ((c - 0xD800) << 10) + (p->s[p->i++] - 0xDC00);
    return c;
}

static RNode *rp_class(RP *p) {
    RNode *n = rn_new(p, RN_CLASS);
    p->i++; // [
    if (rp_peek(p) == '^') {
        n->negated = true;
        p->i++;
    }
    bool first = true;
    while (p->i < p->n && (p->s[p->i] != ']' || (first && false))) {
        first = false;
        uint32_t a;
        int c = p->s[p->i];
        if (c == '\\') {
            p->i++;
            if (p->i >= p->n) rp_error(p, "\\ at end of pattern");
            int e = p->s[p->i++];
            if (strchr("dws", e)) {
                add_class_escape(n, e);
                continue;
            }
            if (strchr("DWS", e)) {
                add_negated_escape(n, e | 32);
                continue;
            }
            a = rp_char_escape(p, e);
        } else
            a = rp_next_char(p);
        uint32_t b = a;
        if (rp_peek(p) == '-' && p->i + 1 < p->n && p->s[p->i + 1] != ']') {
            p->i++;
            int c2 = p->s[p->i];
            if (c2 == '\\') {
                p->i++;
                int e = p->s[p->i++];
                if (strchr("dwsDWS", e)) { // [a-\d]: literal -
                    add_range(n, a, a);
                    add_range(n, '-', '-');
                    if (e >= 'a') add_class_escape(n, e);
                    else add_negated_escape(n, e | 32);
                    continue;
                }
                b = rp_char_escape(p, e);
            } else
                b = rp_next_char(p);
            if (b < a) rp_error(p, "Range out of order in character class");
        }
        add_range(n, a, b);
    }
    if (p->i >= p->n) rp_error(p, "Unterminated character class");
    p->i++;
    return n;
}

static RNode *rp_alt(RP *p);

static RNode *rp_atom(RP *p) {
    int c = p->s[p->i];
    switch (c) {
    case '^': p->i++; return rn_new(p, RN_BOL);
    case '$': p->i++; return rn_new(p, RN_EOL);
    case '.': p->i++; return rn_new(p, RN_ANY);
    case '[': return rp_class(p);
    case '(': {
        p->i++;
        RNode *g;
        if (rp_peek(p) == '?') {
            p->i++;
            int k = rp_peek(p);
            if (k == ':') {
                p->i++;
                g = rn_new(p, RN_GROUP);
            } else if (k == '=' || k == '!') {
                p->i++;
                g = rn_new(p, RN_LOOK);
                g->neg = k == '!';
            } else if (k == '<' && p->i + 1 < p->n && (p->s[p->i + 1] == '=' || p->s[p->i + 1] == '!')) {
                g = rn_new(p, RN_LOOK);
                g->behind = true;
                g->neg = p->s[p->i + 1] == '!';
                p->i += 2;
            } else if (k == '<') {
                p->i++;
                uint32_t st = p->i;
                while (p->i < p->n && p->s[p->i] != '>') p->i++;
                if (p->i >= p->n) rp_error(p, "Invalid capture group name");
                Str *name = intern_u16(p->s + st, p->i - st);
                p->i++;
                g = rn_new(p, RN_GROUP);
                g->cap = ++p->re->ncaps;
                p->re->names = xrealloc(p->re->names, (p->re->ncaps + 1) * sizeof(Str *));
                p->re->names[g->cap] = name;
            } else
                rp_error(p, "Invalid group");
        } else {
            g = rn_new(p, RN_GROUP);
            g->cap = ++p->re->ncaps;
            p->re->names = xrealloc(p->re->names, (p->re->ncaps + 1) * sizeof(Str *));
            p->re->names[g->cap] = NULL;
        }
        g->child = rp_alt(p);
        if (rp_peek(p) != ')') rp_error(p, "Unterminated group");
        p->i++;
        return g;
    }
    case ')': rp_error(p, "Unmatched ')'");
    case '*': case '+': case '?': rp_error(p, "Nothing to repeat");
    case '\\': {
        p->i++;
        if (p->i >= p->n) rp_error(p, "\\ at end of pattern");
        int e = p->s[p->i++];
        if (e == 'b') return rn_new(p, RN_WORDB);
        if (e == 'B') return rn_new(p, RN_NWORDB);
        if (strchr("dws", e)) {
            RNode *n = rn_new(p, RN_CLASS);
            add_class_escape(n, e);
            return n;
        }
        if (strchr("DWS", e)) {
            RNode *n = rn_new(p, RN_CLASS);
            add_class_escape(n, e | 32);
            n->negated = true;
            return n;
        }
        if (e >= '1' && e <= '9') {
            int v = e - '0';
            while (p->i < p->n && isdigit(p->s[p->i])) v = v * 10 + (p->s[p->i++] - '0');
            RNode *n = rn_new(p, RN_BACKREF);
            n->cap = v;
            return n;
        }
        if (e == 'k' && rp_peek(p) == '<') {
            p->i++;
            uint32_t st = p->i;
            while (p->i < p->n && p->s[p->i] != '>') p->i++;
            RNode *n = rn_new(p, RN_NAMEDREF);
            n->name = intern_u16(p->s + st, p->i - st);
            p->i++;
            return n;
        }
        RNode *n = rn_new(p, RN_CHAR);
        n->c = rp_char_escape(p, e);
        return n;
    }
    default: {
        RNode *n = rn_new(p, RN_CHAR);
        n->c = rp_next_char(p);
        return n;
    }
    }
}

static bool rp_braces(RP *p, int *min, int *max) {
    // {n}, {n,}, {n,m}; anything else is a literal {
    uint32_t save = p->i;
    p->i++;
    if (!(p->i < p->n && isdigit(p->s[p->i]))) {
        p->i = save;
        return false;
    }
    int a = 0, b;
    while (p->i < p->n && isdigit(p->s[p->i])) a = a * 10 + (p->s[p->i++] - '0');
    b = a;
    if (rp_peek(p) == ',') {
        p->i++;
        if (rp_peek(p) == '}') b = -1;
        else {
            b = 0;
            if (!(p->i < p->n && isdigit(p->s[p->i]))) {
                p->i = save;
                return false;
            }
            while (p->i < p->n && isdigit(p->s[p->i])) b = b * 10 + (p->s[p->i++] - '0');
        }
    }
    if (rp_peek(p) != '}') {
        p->i = save;
        return false;
    }
    p->i++;
    if (b >= 0 && b < a) rp_error(p, "numbers out of order in {} quantifier");
    *min = a;
    *max = b;
    return true;
}

static RNode *rp_seq(RP *p) {
    RNode *head = NULL, **tail = &head;
    while (p->i < p->n && p->s[p->i] != '|' && p->s[p->i] != ')') {
        RNode *a;
        if (p->s[p->i] == '{') {
            int mn, mx;
            uint32_t save = p->i;
            if (rp_braces(p, &mn, &mx)) rp_error(p, "Nothing to repeat");
            p->i = save + 1;
            a = rn_new(p, RN_CHAR);
            a->c = '{';
        } else
            a = rp_atom(p);
        for (;;) {
            int c = rp_peek(p), mn, mx;
            if (c == '*') mn = 0, mx = -1, p->i++;
            else if (c == '+') mn = 1, mx = -1, p->i++;
            else if (c == '?') mn = 0, mx = 1, p->i++;
            else if (c == '{' && rp_braces(p, &mn, &mx)) {
            } else
                break;
            if (a->type == RN_BOL || a->type == RN_EOL || a->type == RN_WORDB || a->type == RN_NWORDB)
                rp_error(p, "Nothing to repeat");
            RNode *r = rn_new(p, RN_REPEAT);
            r->child = a;
            r->min = mn;
            r->max = mx;
            r->greedy = true;
            if (rp_peek(p) == '?') {
                r->greedy = false;
                p->i++;
            }
            a = r;
        }
        *tail = a;
        tail = &a->next;
    }
    if (!head) head = rn_new(p, RN_EMPTY);
    return head;
}

static RNode *rp_alt(RP *p) {
    RNode *first = rp_seq(p);
    if (rp_peek(p) != '|') return first;
    RNode *alt = rn_new(p, RN_ALT);
    alt->alts = xmalloc(sizeof(RNode *));
    alt->alts[0] = first;
    alt->nalts = 1;
    while (rp_peek(p) == '|') {
        p->i++;
        alt->alts = xrealloc(alt->alts, (alt->nalts + 1) * sizeof(RNode *));
        alt->alts[alt->nalts++] = rp_seq(p);
    }
    return alt;
}

static void regex_free(Regex *re) {
    for (RNode *n = re->nodes, *nx; n; n = nx) {
        nx = n->alloc_next;
        free(n->ranges);
        free(n->alts);
        free(n);
    }
    free(re->names);
    free(re);
}

static Regex *regex_compile(const uint16_t *src, uint32_t n, int flags, char *err, size_t errsz) {
    Regex *re = xcalloc(1, sizeof(Regex));
    re->flags = flags;
    re->names = xcalloc(1, sizeof(Str *));
    RP p = {src, n, 0, re, err, errsz, {0}};
    if (setjmp(p.fail)) {
        regex_free(re);
        return NULL;
    }
    re->root = rp_alt(&p);
    if (p.i < p.n) rp_error(&p, "Unmatched ')'");
    // named backreferences
    for (RNode *x = re->nodes; x; x = x->alloc_next)
        if (x->type == RN_NAMEDREF) {
            x->type = RN_BACKREF;
            x->cap = 0;
            for (int i = 1; i <= re->ncaps; i++)
                if (re->names[i] == x->name) x->cap = i;
            if (!x->cap) rp_error(&p, "Invalid named capture referenced");
        }
    return re;
}

static int regex_ncaps(Regex *re) { return re->ncaps; }
static Str *regex_group_name(Regex *re, int i) { return i <= re->ncaps ? re->names[i] : NULL; }

// --- matching ---

enum { K_NODE, K_GROUP_END, K_REPEAT, K_LOOK_END };

typedef struct RK {
    int kind;
    RNode *node;
    int count, start;
    struct RK *next;
} RK;

typedef struct M {
    const uint16_t *s;
    int n;
    int *caps;
    int flags;
    Regex *re;
    long steps;
    int depth;
    bool aborted;
} M;

static uint32_t canon(uint32_t c) {
    if (c < 128) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7)) return c + 32;
    if (c >= 0x391 && c <= 0x3A9) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}

static bool is_word(const M *m, int i) {
    if (i < 0 || i >= m->n) return false;
    uint16_t c = m->s[i];
    return isalnum(c) || c == '_';
}

static int char_at(const M *m, int i, int *len) {
    uint32_t c = m->s[i];
    *len = 1;
    if ((m->flags & RE_U) && c >= 0xD800 && c < 0xDC00 && i + 1 < m->n && m->s[i + 1] >= 0xDC00 && m->s[i + 1] < 0xE000) {
        *len = 2;
        c = 0x10000 + ((c - 0xD800) << 10) + (m->s[i + 1] - 0xDC00);
    }
    return c;
}

static bool class_has(RNode *n, uint32_t c, bool icase) {
    bool in = false;
    for (int i = 0; i < n->nranges && !in; i++) {
        uint32_t a = n->ranges[i * 2], b = n->ranges[i * 2 + 1];
        if (c >= a && c <= b) in = true;
        else if (icase) {
            uint32_t lc = canon(c);
            if (lc >= a && lc <= b) in = true;
            // the upper-case form
            for (uint32_t x = a; x <= b && x - a < 512 && !in; x++)
                if (canon(x) == lc) in = true;
        }
    }
    return in != n->negated;
}

// Does a single-character node match at i? Returns its length or -1.
static int single(M *m, RNode *n, int i) {
    if (i >= m->n) return -1;
    int len;
    uint32_t c = char_at(m, i, &len);
    switch (n->type) {
    case RN_CHAR:
        if (c == n->c || ((m->flags & RE_I) && canon(c) == canon(n->c))) return len;
        return -1;
    case RN_ANY:
        if (!(m->flags & RE_S) && (c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029)) return -1;
        return len;
    case RN_CLASS:
        return class_has(n, c, m->flags & RE_I) ? len : -1;
    }
    return -1;
}

static bool is_single(RNode *n) { return n->type == RN_CHAR || n->type == RN_ANY || n->type == RN_CLASS; }

static bool mt(M *m, RNode *n, int i, RK *k);

static bool cont(M *m, int i, RK *k) {
    if (!k) {
        m->caps[1] = i;
        return true;
    }
    switch (k->kind) {
    case K_NODE: return mt(m, k->node, i, k->next);
    case K_GROUP_END: {
        int c = k->node->cap;
        int old_s = m->caps[c * 2], old_e = m->caps[c * 2 + 1];
        m->caps[c * 2] = k->start;
        m->caps[c * 2 + 1] = i;
        if (cont(m, i, k->next)) return true;
        m->caps[c * 2] = old_s;
        m->caps[c * 2 + 1] = old_e;
        return false;
    }
    case K_LOOK_END:
        if (k->count >= 0 && i != k->count) return false; // a lookbehind must end where it started
        k->start = i;
        return true;
    case K_REPEAT: {
        RNode *r = k->node;
        int count = k->count + 1;
        if (i == k->start && count > r->min) return false; // an empty iteration: stop looping
        RK again = {K_REPEAT, r, count, i, k->next};
        bool can_more = r->max < 0 || count < r->max;
        if (count < r->min) return mt(m, r->child, i, &again);
        if (r->greedy) {
            if (can_more && mt(m, r->child, i, &again)) return true;
            return cont(m, i, k->next);
        }
        if (cont(m, i, k->next)) return true;
        return can_more && mt(m, r->child, i, &again);
    }
    }
    return false;
}

static void clear_caps(M *m, RNode *n) {
    // captures inside a repeated group reset on each iteration
    if (!n) return;
    for (; n; n = n->next) {
        if (n->type == RN_GROUP && n->cap) m->caps[n->cap * 2] = m->caps[n->cap * 2 + 1] = -1;
        if (n->child) clear_caps(m, n->child);
        for (int i = 0; i < n->nalts; i++) clear_caps(m, n->alts[i]);
    }
}

static bool mt(M *m, RNode *n, int i, RK *k) {
    if (m->aborted) return false;
    if (++m->steps > 50000000 || m->depth > 20000) {
        m->aborted = true;
        return false;
    }
    m->depth++;
    bool r = false;
    for (;;) {
        if (!n) {
            r = cont(m, i, k);
            break;
        }
        switch (n->type) {
        case RN_EMPTY:
            n = n->next;
            continue;
        case RN_CHAR: case RN_ANY: case RN_CLASS: {
            int len = single(m, n, i);
            if (len < 0) goto done;
            i += len;
            n = n->next;
            continue;
        }
        case RN_BOL:
            if (i == 0 || ((m->flags & RE_M) && (m->s[i - 1] == '\n' || m->s[i - 1] == '\r' || m->s[i - 1] == 0x2028 || m->s[i - 1] == 0x2029))) {
                n = n->next;
                continue;
            }
            goto done;
        case RN_EOL:
            if (i == m->n || ((m->flags & RE_M) && (m->s[i] == '\n' || m->s[i] == '\r' || m->s[i] == 0x2028 || m->s[i] == 0x2029))) {
                n = n->next;
                continue;
            }
            goto done;
        case RN_WORDB: case RN_NWORDB: {
            bool b = is_word(m, i - 1) != is_word(m, i);
            if (b != (n->type == RN_WORDB)) goto done;
            n = n->next;
            continue;
        }
        case RN_BACKREF: {
            int s = m->caps[n->cap * 2], e = m->caps[n->cap * 2 + 1];
            if (n->cap <= m->re->ncaps && s >= 0 && e >= s) {
                int len = e - s;
                if (i + len > m->n) goto done;
                for (int j = 0; j < len; j++) {
                    uint16_t a = m->s[s + j], b = m->s[i + j];
                    if (a != b && !((m->flags & RE_I) && canon(a) == canon(b))) goto done;
                }
                i += len;
            }
            n = n->next;
            continue;
        }
        case RN_GROUP: {
            RK next = {K_NODE, n->next, 0, 0, k};
            RK *after = n->next ? &next : k;
            if (n->cap) {
                RK end = {K_GROUP_END, n, 0, i, after};
                r = mt(m, n->child, i, &end);
            } else
                r = mt(m, n->child, i, after);
            goto done;
        }
        case RN_ALT: {
            RK next = {K_NODE, n->next, 0, 0, k};
            RK *after = n->next ? &next : k;
            for (int a = 0; a < n->nalts; a++) {
                if (mt(m, n->alts[a], i, after)) {
                    r = true;
                    goto done;
                }
            }
            goto done;
        }
        case RN_LOOK: {
            int save1 = m->caps[1];
            bool found;
            int *saved = NULL;
            int nc = (m->re->ncaps + 1) * 2;
            if (n->neg) {
                saved = xmalloc(nc * sizeof(int));
                memcpy(saved, m->caps, nc * sizeof(int));
            }
            if (!n->behind) {
                RK end = {K_LOOK_END, n, -1, 0, NULL};
                found = mt(m, n->child, i, &end);
            } else {
                found = false;
                for (int st = i; st >= 0 && !found; st--) {
                    RK end = {K_LOOK_END, n, i, -1, NULL};
                    if (mt(m, n->child, st, &end)) found = true;
                }
            }
            m->caps[1] = save1;
            if (n->neg) {
                memcpy(m->caps, saved, nc * sizeof(int));
                free(saved);
            }
            if (found == n->neg) goto done;
            n = n->next;
            continue;
        }
        case RN_REPEAT: {
            RNode *c = n->child;
            if (is_single(c)) {
                // fast path: count how far single characters go, then back off
                int max = n->max < 0 ? INT_MAX : n->max;
                int cnt = 0, pos = i;
                int *ends = NULL;
                int cap = 0;
                bool fixed = !(m->flags & RE_U);
                if (n->greedy) {
                    while (cnt < max) {
                        int len = single(m, c, pos);
                        if (len < 0) break;
                        if (!fixed) {
                            if (cnt >= cap) {
                                cap = cap ? cap * 2 : 64;
                                ends = xrealloc(ends, cap * sizeof(int));
                            }
                            ends[cnt] = pos;
                        }
                        pos += len;
                        cnt++;
                    }
                    if (cnt < n->min) {
                        free(ends);
                        goto done;
                    }
                    for (;;) {
                        if (mt(m, n->next, pos, k)) {
                            r = true;
                            break;
                        }
                        if (cnt == n->min || m->aborted) break;
                        cnt--;
                        pos = fixed ? pos - 1 : ends[cnt];
                    }
                    free(ends);
                    goto done;
                }
                // lazy
                while (cnt < n->min) {
                    int len = single(m, c, pos);
                    if (len < 0) goto done;
                    pos += len;
                    cnt++;
                }
                for (;;) {
                    if (mt(m, n->next, pos, k)) {
                        r = true;
                        break;
                    }
                    if (cnt >= max || m->aborted) break;
                    int len = single(m, c, pos);
                    if (len < 0) break;
                    pos += len;
                    cnt++;
                }
                goto done;
            }
            RK next = {K_NODE, n->next, 0, 0, k};
            RK *after = n->next ? &next : k;
            RK rep = {K_REPEAT, n, 0, i, after};
            clear_caps(m, c);
            if (n->min > 0) {
                r = mt(m, c, i, &rep);
                goto done;
            }
            if (n->greedy) {
                if (n->max != 0 && mt(m, c, i, &rep)) {
                    r = true;
                    goto done;
                }
                r = cont(m, i, after);
                goto done;
            }
            if (cont(m, i, after)) {
                r = true;
                goto done;
            }
            r = n->max != 0 && mt(m, c, i, &rep);
            goto done;
        }
        default:
            goto done;
        }
    }
done:
    m->depth--;
    return r;
}

// Matches at or after start (only at start if sticky). caps gets
// 2*(ncaps+1) positions. Returns 1 on a match, 0 none, -1 if aborted.
static int regex_exec(Regex *re, const uint16_t *s, uint32_t n, uint32_t start, int *caps) {
    M m = {s, (int)n, caps, re->flags, re, 0, 0, false};
    int nc = (re->ncaps + 1) * 2;
    for (uint32_t i = start; i <= n; i++) {
        for (int j = 0; j < nc; j++) caps[j] = -1;
        caps[0] = i;
        if (mt(&m, re->root, i, NULL)) {
            caps[0] = i;
            return 1;
        }
        if (m.aborted) return -1;
        if (re->flags & RE_Y) break;
        // in unicode mode don't start in the middle of a pair
        if ((re->flags & RE_U) && i < n && s[i] >= 0xD800 && s[i] < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) i++;
    }
    return 0;
}
