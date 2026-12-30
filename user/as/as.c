// The assembler core: lines and statements, directives, expressions,
// sections and symbols, laying out code (with short and long jumps), and
// writing an ELF64 relocatable object or, for as -x, a static executable.
//
// The source is read once into a list of statements. Layout then runs over
// the list until every label stays put: a jump starts short (2 bytes) and
// grows to the long form when its target turns out to be too far, which can
// push other labels along. A final pass writes the bytes and relocations.
#include "as.h"
#include "as_int.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// --- data ---

enum { E_NUM, E_SYM, E_DOT, E_NEG, E_NOT, E_LNOT, E_ADD, E_SUB, E_MUL, E_DIV, E_MOD, E_SHL, E_SHR, E_AND,
       E_OR, E_XOR, E_EQ, E_NE, E_LT, E_GT, E_LE, E_GE, E_LAND, E_LOR };

struct Expr {
    int op;
    int64_t num;
    Sym *sym;
    int mod;
    Expr *l, *r;
};

enum { B_LOCAL, B_GLOBAL, B_WEAK };
enum { SECT_UNDEF = -1 };

struct Sym {
    char *name;
    Sym *hnext, *next; // hash chain; all symbols in order of appearance
    int sect;          // section index of a label, SECT_UNDEF otherwise
    int64_t value;     // offset in its section
    Expr *equ;         // .set / .equ / =
    int bind, type, vis;
    int is_section, temp, busy, used, declared;
    int placed; // the last layout pass that gave it a value (from 1)
    int region; // layout: alignments before it in its section (GNU as's frag "region")
    int64_t size;
    int sized; // has a .size
    int common;
    int64_t comm_size, comm_align;
    int elf_index;
    uint64_t addr; // as -x: where a common symbol went
};

typedef struct {
    int64_t off;
    int type;
    Sym *sym;
    int64_t addend;
} Reloc;

typedef struct {
    char *name, *group;
    uint32_t type;
    uint64_t flags;
    int64_t align, entsize;
    uint8_t *data;
    int64_t size;
    Reloc *rel;
    int nrel, caprel;
    Sym *sym;
    int elf_index;
    uint64_t addr;
    int nalign; // layout: alignments seen so far in this pass
} Section;

enum { ST_LABEL, ST_INSN, ST_DATA, ST_BYTES, ST_FILL, ST_ALIGN, ST_SIZE, ST_LEB, ST_FLOAT };

typedef struct {
    int kind, sect, line;
    int64_t off, size;
    Sym *sym;          // ST_LABEL, ST_SIZE
    void *insn;        // ST_INSN
    int longj;         // ST_INSN: use the long form of a jump
    Expr **ev;         // ST_DATA, ST_LEB: values; ST_FILL: count, value; ST_ALIGN: fill; ST_SIZE: size
    int nev, width;    // ST_DATA: bytes per value; ST_LEB: signed; ST_FILL: bytes per repeat
    uint8_t *bytes;    // ST_BYTES
    int64_t nbytes;
    int64_t align, maxskip; // ST_ALIGN
    double *fv;             // ST_FLOAT
} Stmt;

struct Asm {
    const char *name;
    int line;
    char *err;
    size_t errlen, errpos;
    int nerr, quiet;
    Section *sects;
    int nsect, capsect;
    int cur, prev, stack[16], nstack;
    Stmt *st;
    int nst, capst;
    Sym *hash[4096];
    Sym *syms, *symtail;
    Sym dot;
    int intel;
    int numlab[1000];
    void **chunks;
    int nchunks, capchunks;
    char *bump;
    size_t bumpleft;
    int ended;
    Sym **lcomm;   // .local + .comm symbols, in order, placed at the end of .bss
    int nlcomm, caplcomm;
    int pass;      // layout: the pass running (from 1)
    int64_t delta; // layout: how far this pass has moved things so far, in the current section
    int region;    // layout: alignments so far in the current section
};

// --- memory and errors ---

void *as_alloc(Asm *a, size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (a->nchunks == a->capchunks) {
        a->capchunks = a->capchunks ? a->capchunks * 2 : 64;
        a->chunks = realloc(a->chunks, (size_t)a->capchunks * sizeof(void *));
        if (!a->chunks) abort();
    }
    if (n > 16384) { // big: a block of its own
        void *p = calloc(1, n);
        if (!p) abort();
        a->chunks[a->nchunks++] = p;
        return p;
    }
    if (n > a->bumpleft) {
        a->bump = calloc(1, 65536);
        if (!a->bump) abort();
        a->chunks[a->nchunks++] = a->bump;
        a->bumpleft = 65536;
    }
    void *p = a->bump;
    a->bump += n, a->bumpleft -= n;
    return p;
}

static char *as_strndup(Asm *a, const char *s, size_t n) {
    char *p = as_alloc(a, n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

void as_error(Asm *a, const char *fmt, ...) {
    a->nerr++;
    if (a->quiet || a->nerr > 20 || a->errlen < 2 || a->errpos >= a->errlen - 1) return;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    size_t room = a->errlen - a->errpos;
    int n = a->line ? snprintf(a->err + a->errpos, room, "%s:%d: error: %s\n", a->name, a->line, msg)
                    : snprintf(a->err + a->errpos, room, "%s: error: %s\n", a->name, msg);
    if (n > 0) a->errpos += (size_t)n < room ? (size_t)n : room - 1;
}

int as_intel(Asm *a) { return a->intel; }

// --- symbols ---

static unsigned hash_name(const char *s) {
    unsigned h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static Sym *sym_get(Asm *a, const char *name) {
    unsigned h = hash_name(name) & 4095;
    for (Sym *s = a->hash[h]; s; s = s->hnext)
        if (!strcmp(s->name, name)) return s;
    Sym *s = as_alloc(a, sizeof(Sym));
    s->name = as_strndup(a, name, strlen(name));
    s->sect = SECT_UNDEF;
    s->temp = !strncmp(name, ".L", 2);
    s->hnext = a->hash[h];
    a->hash[h] = s;
    if (a->symtail) a->symtail->next = s;
    else a->syms = s;
    a->symtail = s;
    return s;
}

static int is_label(Sym *s) { return s && s->sect >= 0 && !s->common; }

// --- sections ---

#define SHT_PROGBITS 1
#define SHT_SYMTAB 2
#define SHT_STRTAB 3
#define SHT_RELA 4
#define SHT_NOTE 7
#define SHT_NOBITS 8
#define SHT_INIT_ARRAY 14
#define SHT_FINI_ARRAY 15
#define SHT_PREINIT_ARRAY 16
#define SHF_WRITE 1
#define SHF_ALLOC 2
#define SHF_EXEC 4
#define SHF_MERGE 0x10
#define SHF_STRINGS 0x20
#define SHF_INFO_LINK 0x40
#define SHF_TLS 0x400

static void default_flags(const char *n, uint32_t *type, uint64_t *flags) {
    static const struct { const char *prefix; uint32_t type; uint64_t flags; } t[] = {
        {".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXEC},
        {".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE},
        {".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE},
        {".rodata", SHT_PROGBITS, SHF_ALLOC},
        {".tdata", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE | SHF_TLS},
        {".tbss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE | SHF_TLS},
        {".init_array", SHT_INIT_ARRAY, SHF_ALLOC | SHF_WRITE},
        {".fini_array", SHT_FINI_ARRAY, SHF_ALLOC | SHF_WRITE},
        {".preinit_array", SHT_PREINIT_ARRAY, SHF_ALLOC | SHF_WRITE},
        {".note", SHT_NOTE, 0},
    };
    *type = SHT_PROGBITS, *flags = 0;
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        size_t l = strlen(t[i].prefix);
        if (!strncmp(n, t[i].prefix, l) && (n[l] == 0 || n[l] == '.')) {
            *type = t[i].type, *flags = t[i].flags;
            return;
        }
    }
}

static int section(Asm *a, const char *name, const char *group, int have_flags, uint32_t type, uint64_t flags,
                   int64_t entsize) {
    for (int i = 0; i < a->nsect; i++)
        if (!strcmp(a->sects[i].name, name) && !strcmp(a->sects[i].group ? a->sects[i].group : "", group ? group : ""))
            return i;
    if (a->nsect == a->capsect) {
        a->capsect = a->capsect ? a->capsect * 2 : 16;
        a->sects = realloc(a->sects, (size_t)a->capsect * sizeof(Section));
        if (!a->sects) abort();
    }
    Section *s = &a->sects[a->nsect];
    memset(s, 0, sizeof(*s));
    s->name = as_strndup(a, name, strlen(name));
    s->group = group ? as_strndup(a, group, strlen(group)) : NULL;
    if (have_flags) s->type = type, s->flags = flags;
    else default_flags(name, &s->type, &s->flags);
    s->entsize = entsize;
    s->align = 1;
    char sname[64];
    snprintf(sname, sizeof(sname), "\001section%d", a->nsect);
    s->sym = sym_get(a, sname);
    s->sym->is_section = 1;
    s->sym->sect = a->nsect;
    s->sym->temp = 1;
    return a->nsect++;
}

static void switch_to(Asm *a, int s) {
    if (s != a->cur) a->prev = a->cur;
    a->cur = s;
}

static Stmt *add_stmt(Asm *a, int kind) {
    if (a->nst == a->capst) {
        a->capst = a->capst ? a->capst * 2 : 1024;
        a->st = realloc(a->st, (size_t)a->capst * sizeof(Stmt));
        if (!a->st) abort();
    }
    Stmt *s = &a->st[a->nst++];
    memset(s, 0, sizeof(*s));
    s->kind = kind, s->sect = a->cur, s->line = a->line;
    return s;
}

// --- expressions ---

typedef struct {
    Asm *a;
    const char *p, *e;
    int bad;
} Parser;

static void skip(Parser *ps) {
    while (ps->p < ps->e && isspace((unsigned char)*ps->p)) ps->p++;
}

static Expr *node(Asm *a, int op, Expr *l, Expr *r) {
    Expr *x = as_alloc(a, sizeof(Expr));
    x->op = op, x->l = l, x->r = r;
    return x;
}

static int sym_start(int c) { return isalpha(c) || c == '_' || c == '.' || c == '$'; }
static int sym_char(int c) { return isalnum(c) || c == '_' || c == '.' || c == '$'; }

// A quoted string with C escapes, starting at the opening quote. Writes up to
// cap bytes to out (which may be NULL) and the full length to *len. Returns
// the end, or NULL if it has no closing quote.
static const char *read_string(const char *p, const char *e, char *out, size_t cap, size_t *len) {
    size_t n = 0;
    p++;
    while (p < e && *p != '"') {
        int ch = (unsigned char)*p++;
        if (ch == '\\' && p < e) {
            ch = (unsigned char)*p++;
            switch (ch) {
            case 'n': ch = '\n'; break;
            case 't': ch = '\t'; break;
            case 'r': ch = '\r'; break;
            case 'b': ch = '\b'; break;
            case 'f': ch = '\f'; break;
            case 'v': ch = '\v'; break;
            case 'a': ch = 7; break;
            case 'e': ch = 27; break;
            case 'x': case 'X': {
                int v = 0, k = 0;
                while (p < e && isxdigit((unsigned char)*p)) {
                    int d = *p <= '9' ? *p - '0' : (tolower((unsigned char)*p) - 'a' + 10);
                    v = (v * 16 + d) & 0xFF, p++, k++;
                }
                ch = k ? v : 'x';
                break;
            }
            default:
                if (ch >= '0' && ch <= '7') {
                    int v = ch - '0', k = 1;
                    while (k < 3 && p < e && *p >= '0' && *p <= '7') v = v * 8 + (*p++ - '0'), k++;
                    ch = v & 0xFF;
                }
            }
        }
        if (out && n < cap) out[n] = (char)ch;
        n++;
    }
    if (p >= e) return NULL;
    *len = n;
    return p + 1;
}

static int mod_of(const char *s, size_t n) {
    static const struct { const char *n; int m; } t[] = {
        {"PLT", MOD_PLT}, {"GOTPCREL", MOD_GOTPCREL}, {"GOT", MOD_GOT}, {"TPOFF", MOD_TPOFF},
        {"NTPOFF", MOD_TPOFF}, {"GOTTPOFF", MOD_GOTTPOFF}, {"TLSGD", MOD_TLSGD}, {"TLSLD", MOD_TLSLD},
        {"DTPOFF", MOD_DTPOFF}};
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (strlen(t[i].n) == n && !strncasecmp(s, t[i].n, n)) return t[i].m;
    return -1;
}

static Expr *parse_binary(Parser *ps, int level);

static Expr *fail(Parser *ps, const char *msg) {
    if (!ps->bad) as_error(ps->a, "%s", msg);
    ps->bad = 1;
    return NULL;
}

static Expr *parse_primary(Parser *ps) {
    Asm *a = ps->a;
    skip(ps);
    if (ps->p >= ps->e) return fail(ps, "expression expected");
    char c = *ps->p;
    if (c == '(') {
        ps->p++;
        Expr *x = parse_binary(ps, 0);
        if (!x) return NULL;
        skip(ps);
        if (ps->p >= ps->e || *ps->p != ')') return fail(ps, "missing )");
        ps->p++;
        return x;
    }
    if (c == '-' || c == '~' || c == '!' || c == '+') {
        ps->p++;
        Expr *x = parse_primary(ps);
        if (!x) return NULL;
        return c == '+' ? x : node(a, c == '-' ? E_NEG : c == '~' ? E_NOT : E_LNOT, x, NULL);
    }
    if (c == '\'') { // 'a', 'a or '\n'
        const char *p = ps->p + 1;
        int64_t v;
        if (p >= ps->e) return fail(ps, "bad character constant");
        if (*p == '\\') {
            char tmp[8] = "\"", buf[8];
            size_t k = 1, n;
            const char *q = p;
            while (q < ps->e && k < 6 && (q == p || q == p + 1 || isalnum((unsigned char)*q))) tmp[k++] = *q++;
            tmp[k++] = '"';
            if (!read_string(tmp, tmp + k, buf, sizeof(buf), &n) || n != 1) return fail(ps, "bad character constant");
            v = (unsigned char)buf[0];
            p = q;
        } else
            v = (unsigned char)*p++;
        if (p < ps->e && *p == '\'') p++;
        ps->p = p;
        Expr *x = node(a, E_NUM, NULL, NULL);
        x->num = v;
        return x;
    }
    if (isdigit((unsigned char)c)) {
        const char *p = ps->p, *q = p;
        while (q < ps->e && isalnum((unsigned char)*q)) q++;
        // a local label reference: 1f, 2b
        if (q - p >= 2 && (q[-1] == 'f' || q[-1] == 'b')) {
            int all = 1;
            for (const char *r = p; r < q - 1; r++)
                if (!isdigit((unsigned char)*r)) all = 0;
            if (all) {
                long n = strtol(p, NULL, 10);
                if (n < 0 || n >= 1000) return fail(ps, "local label number too big");
                char name[48];
                snprintf(name, sizeof(name), ".L%ld\002%d", n, a->numlab[n] + (q[-1] == 'f'));
                Expr *x = node(a, E_SYM, NULL, NULL);
                x->sym = sym_get(a, name);
                ps->p = q;
                return x;
            }
        }
        char tmp[40];
        size_t n = (size_t)(q - p);
        if (n >= sizeof(tmp)) return fail(ps, "number too long");
        memcpy(tmp, p, n);
        tmp[n] = 0;
        uint64_t v = 0;
        char *end;
        if (n > 1 && (tmp[n - 1] == 'h' || tmp[n - 1] == 'H')) { // Intel 0FFh
            tmp[n - 1] = 0;
            v = strtoull(tmp, &end, 16);
        } else if (n > 2 && tmp[0] == '0' && (tmp[1] == 'b' || tmp[1] == 'B')) {
            v = strtoull(tmp + 2, &end, 2);
        } else
            v = strtoull(tmp, &end, 0);
        if (*end) {
            as_error(a, "bad number %.*s", (int)(q - p), p);
            ps->bad = 1;
            return NULL;
        }
        ps->p = q;
        Expr *x = node(a, E_NUM, NULL, NULL);
        x->num = (int64_t)v;
        return x;
    }
    char name[1024];
    size_t n = 0;
    if (c == '"') {
        const char *q = read_string(ps->p, ps->e, name, sizeof(name) - 1, &n);
        if (!q || n >= sizeof(name)) return fail(ps, "bad quoted name");
        name[n] = 0;
        ps->p = q;
    } else if (sym_start((unsigned char)c)) {
        const char *q = ps->p;
        while (q < ps->e && sym_char((unsigned char)*q)) q++;
        n = (size_t)(q - ps->p);
        if (n >= sizeof(name)) return fail(ps, "name too long");
        memcpy(name, ps->p, n);
        name[n] = 0;
        ps->p = q;
        if (!strcmp(name, ".")) return node(a, E_DOT, NULL, NULL);
    } else {
        if (!ps->bad) as_error(a, "unexpected '%c' in expression", c);
        ps->bad = 1;
        return NULL;
    }
    Expr *x = node(a, E_SYM, NULL, NULL);
    x->sym = sym_get(a, name);
    if (ps->p < ps->e && *ps->p == '@') {
        const char *q = ps->p + 1;
        while (q < ps->e && isalnum((unsigned char)*q)) q++;
        int m = mod_of(ps->p + 1, (size_t)(q - ps->p - 1));
        if (m < 0) {
            as_error(a, "unknown modifier %.*s", (int)(q - ps->p), ps->p);
            ps->bad = 1;
            return NULL;
        }
        x->mod = m;
        ps->p = q;
    }
    return x;
}

// C precedence, loosest first: || && | ^ & (== !=) (< > <= >=) (<< >>) (+ -) (* / %)
static const struct { const char *op; int level, kind; } binops[] = {
    {"||", 0, E_LOR}, {"&&", 1, E_LAND}, {"|", 2, E_OR},  {"^", 3, E_XOR},  {"&", 4, E_AND},
    {"==", 5, E_EQ},  {"!=", 5, E_NE},   {"<>", 5, E_NE}, {"<=", 6, E_LE},  {">=", 6, E_GE},
    {"<<", 7, E_SHL}, {">>", 7, E_SHR},  {"<", 6, E_LT},  {">", 6, E_GT},   {"+", 8, E_ADD},
    {"-", 8, E_SUB},  {"*", 9, E_MUL},   {"/", 9, E_DIV}, {"%", 9, E_MOD},
};

// Which operator starts at p: the longest match among all of them.
static int op_at(const char *p, const char *e) {
    int best = -1;
    size_t bl = 0;
    for (size_t i = 0; i < sizeof(binops) / sizeof(binops[0]); i++) {
        size_t n = strlen(binops[i].op);
        if ((size_t)(e - p) >= n && !strncmp(p, binops[i].op, n) && n > bl) best = (int)i, bl = n;
    }
    return best;
}

static Expr *parse_binary(Parser *ps, int level) {
    if (level > 9) return parse_primary(ps);
    Expr *l = parse_binary(ps, level + 1);
    for (;;) {
        if (!l || ps->bad) return NULL;
        skip(ps);
        int k = op_at(ps->p, ps->e);
        if (k < 0 || binops[k].level != level) return l;
        ps->p += strlen(binops[k].op);
        Expr *r = parse_binary(ps, level + 1);
        if (!r) return NULL;
        l = node(ps->a, binops[k].kind, l, r);
    }
}

Expr *as_parse_expr(Asm *a, const char *s, const char *end) {
    Parser ps = {a, s, end, 0};
    Expr *x = parse_binary(&ps, 0);
    if (!x || ps.bad) return NULL;
    skip(&ps);
    if (ps.p != ps.e) {
        as_error(a, "junk at end of expression: %.*s", (int)(ps.e - ps.p), ps.p);
        return NULL;
    }
    return x;
}

int as_expr_is_const(Asm *a, Expr *e) {
    if (!e) return 1;
    switch (e->op) {
    case E_NUM: return 1;
    case E_DOT: return 0;
    case E_SYM: {
        if (!e->sym->equ || e->sym->busy) return 0;
        e->sym->busy = 1;
        int r = as_expr_is_const(a, e->sym->equ);
        e->sym->busy = 0;
        return r;
    }
    }
    return as_expr_is_const(a, e->l) && as_expr_is_const(a, e->r);
}

Val as_eval(Asm *a, Expr *e) {
    Val v = {0};
    if (!e) return v;
    switch (e->op) {
    case E_NUM: v.off = e->num; return v;
    case E_DOT: v.sym = &a->dot; return v;
    case E_SYM: {
        Sym *s = e->sym;
        s->used = 1;
        if (s->equ) {
            if (s->busy) {
                as_error(a, "%s is defined in terms of itself", s->name);
                return v;
            }
            s->busy = 1;
            v = as_eval(a, s->equ);
            s->busy = 0;
        } else
            v.sym = s;
        if (e->mod) v.mod = e->mod;
        return v;
    }
    }
    Val l = as_eval(a, e->l);
    if (e->op == E_NEG || e->op == E_NOT || e->op == E_LNOT) {
        if (l.sym || l.minus) {
            as_error(a, "can't negate an address");
            return v;
        }
        v.off = e->op == E_NEG ? (int64_t)(0 - (uint64_t)l.off) : e->op == E_NOT ? ~l.off : !l.off;
        return v;
    }
    Val r = as_eval(a, e->r);
    if (e->op == E_ADD) {
        if ((l.sym || l.minus) && (r.sym || r.minus)) {
            as_error(a, "can't add two addresses");
            return v;
        }
        v = l.sym || l.minus ? l : r;
        v.off = l.off + r.off;
        return v;
    }
    if (e->op == E_SUB && (r.sym || r.minus)) {
        if (r.minus || l.minus) {
            as_error(a, "expression too complex");
            return v;
        }
        if (!l.sym) {
            as_error(a, "can't subtract an address from a number");
            return v;
        }
        if (is_label(l.sym) && is_label(r.sym) && l.sym->sect == r.sym->sect) { // a distance: a number
            v.off = l.sym->value + l.off - r.sym->value - r.off;
            return v;
        }
        v = l;
        v.minus = r.sym;
        v.off = l.off - r.off;
        return v;
    }
    if (e->op == E_SUB) {
        v = l;
        v.off = l.off - r.off;
        return v;
    }
    if (l.sym || l.minus || r.sym || r.minus) {
        as_error(a, "this operator needs numbers, not addresses");
        return v;
    }
    int64_t x = l.off, y = r.off;
    switch (e->op) {
    case E_MUL: v.off = (int64_t)((uint64_t)x * (uint64_t)y); break;
    case E_DIV:
    case E_MOD:
        if (!y) {
            as_error(a, "division by zero");
            break;
        }
        v.off = e->op == E_DIV ? x / y : x % y;
        break;
    case E_SHL: v.off = (int64_t)((uint64_t)x << (y & 63)); break;
    case E_SHR: v.off = (int64_t)((uint64_t)x >> (y & 63)); break;
    case E_AND: v.off = x & y; break;
    case E_OR: v.off = x | y; break;
    case E_XOR: v.off = x ^ y; break;
    case E_EQ: v.off = -(int64_t)(x == y); break; // GNU as: true is -1
    case E_NE: v.off = -(int64_t)(x != y); break;
    case E_LT: v.off = -(int64_t)(x < y); break;
    case E_GT: v.off = -(int64_t)(x > y); break;
    case E_LE: v.off = -(int64_t)(x <= y); break;
    case E_GE: v.off = -(int64_t)(x >= y); break;
    case E_LAND: v.off = x && y; break;
    case E_LOR: v.off = x || y; break;
    }
    return v;
}

static int eval_const(Asm *a, Expr *e, int64_t *out) {
    Val v = as_eval(a, e);
    if (v.sym || v.minus) {
        as_error(a, "a number is needed here");
        return -1;
    }
    *out = v.off;
    return 0;
}

// --- splitting text ---

static const char *trim(const char **s, const char *e) {
    while (*s < e && isspace((unsigned char)**s)) (*s)++;
    while (e > *s && isspace((unsigned char)e[-1])) e--;
    return e;
}

// Splits [s, e) at top-level commas into trimmed pieces. Returns the count,
// or -1 if there are more than max.
static int split_args(const char *s, const char *e, const char **as, const char **ae, int max) {
    int n = 0, depth = 0;
    e = trim(&s, e);
    if (s == e) return 0;
    const char *start = s;
    for (const char *p = s;; p++) {
        if (p < e && *p == '"') {
            for (p++; p < e && *p != '"'; p++)
                if (*p == '\\') p++;
            if (p >= e) p = e - 1;
            continue;
        }
        if (p < e && *p == '\'' && p + 1 < e) {
            p++;
            if (*p == '\\' && p + 1 < e) p++;
            if (p + 1 < e && p[1] == '\'') p++;
            continue;
        }
        if (p < e && (*p == '(' || *p == '[')) depth++;
        if (p < e && (*p == ')' || *p == ']')) depth--;
        if (p >= e || (*p == ',' && depth == 0)) {
            if (n == max) return -1;
            const char *x = start;
            const char *y = trim(&x, p);
            as[n] = x, ae[n] = y, n++;
            if (p >= e) break;
            start = p + 1;
        }
    }
    return n;
}

// A symbol name argument: plain or quoted.
static Sym *name_arg(Asm *a, const char *s, const char *e) {
    e = trim(&s, e);
    char name[1024];
    size_t n;
    if (s < e && *s == '"') {
        const char *q = read_string(s, e, name, sizeof(name) - 1, &n);
        if (!q || n >= sizeof(name) || q != e) return as_error(a, "bad name"), NULL;
        name[n] = 0;
    } else {
        n = (size_t)(e - s);
        if (!n || n >= sizeof(name) || !sym_start((unsigned char)*s)) return as_error(a, "a name is needed"), NULL;
        for (const char *p = s; p < e; p++)
            if (!sym_char((unsigned char)*p)) return as_error(a, "bad name %.*s", (int)(e - s), s), NULL;
        memcpy(name, s, n);
        name[n] = 0;
    }
    return sym_get(a, name);
}

// --- directives ---

static void define_label(Asm *a, Sym *s) {
    if (s->sect >= 0 || s->equ) return as_error(a, "%s is already defined", s->name);
    if (s->common) return as_error(a, "%s is already a common symbol", s->name);
    s->sect = a->cur;
    Stmt *st = add_stmt(a, ST_LABEL);
    st->sym = s;
}

static void data_directive(Asm *a, int width, const char *s, const char *e) {
    const char *as_[256], *ae[256];
    int n = split_args(s, e, as_, ae, 256);
    if (n < 0) return as_error(a, "too many values on one line");
    Expr **ev = as_alloc(a, sizeof(Expr *) * (size_t)(n ? n : 1));
    for (int i = 0; i < n; i++)
        if (!(ev[i] = as_parse_expr(a, as_[i], ae[i]))) return;
    Stmt *st = add_stmt(a, ST_DATA);
    st->width = width, st->ev = ev, st->nev = n;
}

static void string_directive(Asm *a, int zero, const char *s, const char *e) {
    const char *as_[256], *ae[256];
    int n = split_args(s, e, as_, ae, 256);
    if (n < 0) return as_error(a, "too many strings on one line");
    for (int i = 0; i < n; i++) {
        size_t len;
        if (as_[i] >= ae[i] || *as_[i] != '"') return as_error(a, "a string in quotes is needed");
        if (read_string(as_[i], ae[i], NULL, 0, &len) != ae[i]) return as_error(a, "bad string");
        Stmt *st = add_stmt(a, ST_BYTES);
        st->bytes = as_alloc(a, len + 1);
        read_string(as_[i], ae[i], (char *)st->bytes, len, &len);
        st->nbytes = (int64_t)len + zero;
    }
}

static void float_directive(Asm *a, int width, const char *s, const char *e) {
    const char *as_[256], *ae[256];
    int n = split_args(s, e, as_, ae, 256);
    if (n < 0) return as_error(a, "too many values on one line");
    double *fv = as_alloc(a, sizeof(double) * (size_t)(n ? n : 1));
    for (int i = 0; i < n; i++) {
        char tmp[128];
        size_t l = (size_t)(ae[i] - as_[i]);
        if (l >= sizeof(tmp)) return as_error(a, "bad number");
        memcpy(tmp, as_[i], l);
        tmp[l] = 0;
        const char *t = tmp;
        if (t[0] == '0' && (t[1] == 'd' || t[1] == 'f' || t[1] == 'e' || t[1] == 'r')) t += 2; // 0d1.5
        char *end;
        fv[i] = strtod(t, &end);
        if (end == t || *end) return as_error(a, "bad floating-point number %s", tmp);
    }
    Stmt *st = add_stmt(a, ST_FLOAT);
    st->width = width, st->nev = n, st->fv = fv;
}

static void align_directive(Asm *a, int pow2, const char *s, const char *e) {
    const char *as_[3], *ae[3];
    int n = split_args(s, e, as_, ae, 3);
    if (n < 1) return as_error(a, "alignment needed");
    int64_t v, max = 0;
    Expr *x = as_parse_expr(a, as_[0], ae[0]), *fill = NULL;
    if (!x || eval_const(a, x, &v)) return;
    if (pow2) {
        if (v < 0 || v > 30) return as_error(a, "alignment too big");
        v = (int64_t)1 << v;
    }
    if (v == 0) v = 1;
    if (v < 0 || (v & (v - 1)) || v > (1 << 30)) return as_error(a, "alignment must be a power of 2");
    if (n >= 2 && as_[1] < ae[1] && !(fill = as_parse_expr(a, as_[1], ae[1]))) return;
    if (n >= 3) {
        Expr *m = as_parse_expr(a, as_[2], ae[2]);
        if (!m || eval_const(a, m, &max)) return;
    }
    Stmt *st = add_stmt(a, ST_ALIGN);
    st->align = v, st->maxskip = max;
    if (fill) {
        st->ev = as_alloc(a, sizeof(Expr *));
        st->ev[0] = fill;
    }
    if (a->sects[a->cur].align < v) a->sects[a->cur].align = v;
}

static int unquote(const char *s, const char *e, char *out, size_t cap) {
    size_t n;
    if (s < e && *s == '"') {
        if (read_string(s, e, out, cap - 1, &n) != e || n >= cap) return -1;
    } else {
        n = (size_t)(e - s);
        if (n >= cap) return -1;
        memcpy(out, s, n);
    }
    out[n] = 0;
    return 0;
}

static void section_directive(Asm *a, const char *s, const char *e, int push) {
    const char *as_[6], *ae[6];
    int n = split_args(s, e, as_, ae, 6);
    char name[256], group[256] = "";
    if (n < 1) return as_error(a, "section name needed");
    if (unquote(as_[0], ae[0], name, sizeof(name))) return as_error(a, "bad section name");
    int have = 0;
    uint32_t type;
    uint64_t flags;
    int64_t entsize = 0;
    default_flags(name, &type, &flags);
    if (n >= 2) {
        char fl[32];
        if (*as_[1] != '"' || unquote(as_[1], ae[1], fl, sizeof(fl))) return as_error(a, "section flags must be in quotes");
        have = 1, flags = 0;
        int isgroup = 0;
        for (char *f = fl; *f; f++) {
            switch (*f) {
            case 'a': flags |= SHF_ALLOC; break;
            case 'w': flags |= SHF_WRITE; break;
            case 'x': flags |= SHF_EXEC; break;
            case 'M': flags |= SHF_MERGE; break;
            case 'S': flags |= SHF_STRINGS; break;
            case 'T': flags |= SHF_TLS; break;
            case 'G': isgroup = 1; break;
            case 'o': case 'R': case 'd': case 'e': break;
            default: return as_error(a, "unknown section flag '%c'", *f);
            }
        }
        if (n >= 3) {
            const char *t = as_[2];
            if (*t == '@' || *t == '%') t++;
            size_t tl = (size_t)(ae[2] - t);
            static const struct { const char *n; uint32_t t; } types[] = {
                {"progbits", SHT_PROGBITS}, {"nobits", SHT_NOBITS}, {"note", SHT_NOTE},
                {"init_array", SHT_INIT_ARRAY}, {"fini_array", SHT_FINI_ARRAY},
                {"preinit_array", SHT_PREINIT_ARRAY}, {"unwind", 0x70000001}};
            size_t i;
            for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
                if (strlen(types[i].n) == tl && !strncmp(t, types[i].n, tl)) break;
            if (i == sizeof(types) / sizeof(types[0]))
                return as_error(a, "unknown section type %.*s", (int)(ae[2] - as_[2]), as_[2]);
            type = types[i].t;
        }
        int k = 3;
        if ((flags & SHF_MERGE) && n > k) {
            Expr *x = as_parse_expr(a, as_[k], ae[k]);
            if (!x || eval_const(a, x, &entsize)) return;
            k++;
        }
        if (isgroup && n > k && unquote(as_[k], ae[k], group, sizeof(group))) return as_error(a, "bad group name");
    }
    if (push) {
        if (a->nstack == 16) return as_error(a, "too many .pushsection");
        a->stack[a->nstack++] = a->cur;
    }
    switch_to(a, section(a, name, group[0] ? group : NULL, have, type, flags, entsize));
}

static int type_of(const char *s, const char *e) {
    e = trim(&s, e);
    if (s < e && (*s == '@' || *s == '%' || *s == '"')) s++;
    if (e > s && e[-1] == '"') e--;
    size_t n = (size_t)(e - s);
    static const struct { const char *n; int t; } t[] = {
        {"function", 2},   {"object", 1},      {"tls_object", 6}, {"notype", 0},     {"common", 1},
        {"STT_FUNC", 2},   {"STT_OBJECT", 1},  {"STT_TLS", 6},    {"STT_NOTYPE", 0}, {"gnu_indirect_function", 10}};
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (strlen(t[i].n) == n && !strncmp(s, t[i].n, n)) return t[i].t;
    return -1;
}

static void comm_directive(Asm *a, int local, const char *s, const char *e) {
    const char *as_[3], *ae[3];
    int n = split_args(s, e, as_, ae, 3);
    if (n < 2) return as_error(a, "%s needs a name and a size", local ? ".lcomm" : ".comm");
    Sym *sym = name_arg(a, as_[0], ae[0]);
    int64_t size, align = 1;
    Expr *x = as_parse_expr(a, as_[1], ae[1]);
    if (!sym || !x || eval_const(a, x, &size)) return;
    if (n == 3) {
        Expr *y = as_parse_expr(a, as_[2], ae[2]);
        if (!y || eval_const(a, y, &align)) return;
    } else
        while (align < 16 && align < size) align *= 2;
    if (align <= 0 || (align & (align - 1))) return as_error(a, "alignment must be a power of 2");
    if (sym->sect >= 0 || sym->equ) return as_error(a, "%s is already defined", sym->name);
    if (sym->type == 0) sym->type = 1;
    if (!local && sym->declared && sym->bind == B_LOCAL) local = 2; // .local x then .comm x: the same as .lcomm
    if (local == 2) { // GNU as puts these after the rest of .bss
        sym->comm_size = size, sym->comm_align = align;
        if (a->nlcomm == a->caplcomm) {
            a->caplcomm = a->caplcomm ? 2 * a->caplcomm : 64;
            a->lcomm = realloc(a->lcomm, (size_t)a->caplcomm * sizeof(Sym *));
            if (!a->lcomm) abort();
        }
        a->lcomm[a->nlcomm++] = sym;
        return;
    }
    if (local) { // .lcomm: space in .bss, here
        int save = a->cur;
        a->cur = section(a, ".bss", NULL, 0, 0, 0, 0);
        Stmt *st = add_stmt(a, ST_ALIGN);
        st->align = align;
        if (a->sects[a->cur].align < align) a->sects[a->cur].align = align;
        define_label(a, sym);
        st = add_stmt(a, ST_FILL);
        st->ev = as_alloc(a, sizeof(Expr *) * 2);
        st->ev[0] = x;
        st->width = 1;
        a->cur = save;
        return;
    }
    sym->common = 1, sym->comm_size = size, sym->comm_align = align;
    if (sym->bind == B_LOCAL) sym->bind = B_GLOBAL;
}

// "." in a .set means here, where it's written, not where the symbol is used:
// put a label here and use that instead.
static void pin_dot(Asm *a, Expr *x, Sym **here) {
    if (!x) return;
    if (x->op == E_DOT) {
        if (!*here) {
            char name[48];
            snprintf(name, sizeof(name), ".L\001dot%d", a->nst);
            *here = sym_get(a, name);
            define_label(a, *here);
        }
        x->op = E_SYM, x->sym = *here;
        return;
    }
    pin_dot(a, x->l, here);
    pin_dot(a, x->r, here);
}

static void set_directive(Asm *a, Sym *s, const char *e0, const char *e1) {
    Expr *x = as_parse_expr(a, e0, e1);
    if (!s || !x) return;
    Sym *here = NULL;
    pin_dot(a, x, &here);
    if (s->sect >= 0) return as_error(a, "%s is already a label", s->name);
    if (s->equ && as_expr_is_const(a, x)) { // .set n, n+1: take the value now
        Val v = as_eval(a, x);
        x = node(a, E_NUM, NULL, NULL);
        x->num = v.off;
    }
    s->equ = x;
}

static int ignored(const char *d) {
    static const char *const t[] = {".file", ".ident", ".loc", ".loc_mark_labels", ".addrsig", ".addrsig_sym",
                                    ".code64", ".extern", ".symver", ".def", ".scl", ".endef", ".linkonce",
                                    ".warning", ".build_version", ".subsections_via_symbols", ".nolist", ".list",
                                    ".sect", ".title", ".psize", ".eject"};
    if (!strncmp(d, ".cfi_", 5)) return 1;
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (!strcmp(d, t[i])) return 1;
    return 0;
}

static void directive(Asm *a, const char *d, const char *s, const char *e) {
    const char *as_[64], *ae[64];
    if (!strcmp(d, ".text") || !strcmp(d, ".data") || !strcmp(d, ".bss")) {
        switch_to(a, section(a, d, NULL, 0, 0, 0, 0));
    } else if (!strcmp(d, ".section")) {
        section_directive(a, s, e, 0);
    } else if (!strcmp(d, ".pushsection")) {
        section_directive(a, s, e, 1);
    } else if (!strcmp(d, ".popsection")) {
        if (!a->nstack) return as_error(a, ".popsection without .pushsection");
        switch_to(a, a->stack[--a->nstack]);
    } else if (!strcmp(d, ".previous")) {
        switch_to(a, a->prev);
    } else if (!strcmp(d, ".globl") || !strcmp(d, ".global") || !strcmp(d, ".weak") || !strcmp(d, ".local") ||
               !strcmp(d, ".hidden") || !strcmp(d, ".internal") || !strcmp(d, ".protected")) {
        int n = split_args(s, e, as_, ae, 64);
        if (n <= 0) return as_error(a, "%s needs a name", d);
        for (int i = 0; i < n; i++) {
            Sym *sym = name_arg(a, as_[i], ae[i]);
            if (!sym) return;
            sym->declared = 1;
            if (d[1] == 'g') sym->bind = B_GLOBAL;
            else if (d[1] == 'w') sym->bind = B_WEAK;
            else if (d[1] == 'l') sym->bind = B_LOCAL;
            else sym->vis = d[1] == 'h' ? 2 : d[1] == 'i' ? 1 : 3;
        }
    } else if (!strcmp(d, ".type")) {
        int n = split_args(s, e, as_, ae, 3);
        if (n < 2) return as_error(a, ".type needs a name and a type");
        Sym *sym = name_arg(a, as_[0], ae[0]);
        int t = type_of(as_[1], ae[1]);
        if (!sym) return;
        if (t < 0) return as_error(a, "unknown symbol type %.*s", (int)(ae[1] - as_[1]), as_[1]);
        sym->type = t;
    } else if (!strcmp(d, ".size")) {
        int n = split_args(s, e, as_, ae, 3);
        if (n != 2) return as_error(a, ".size needs a name and a size");
        Sym *sym = name_arg(a, as_[0], ae[0]);
        Expr *x = as_parse_expr(a, as_[1], ae[1]);
        if (!sym || !x) return;
        Stmt *st = add_stmt(a, ST_SIZE);
        st->sym = sym;
        st->ev = as_alloc(a, sizeof(Expr *));
        st->ev[0] = x;
    } else if (!strcmp(d, ".byte") || !strcmp(d, ".1byte")) {
        data_directive(a, 1, s, e);
    } else if (!strcmp(d, ".short") || !strcmp(d, ".word") || !strcmp(d, ".hword") || !strcmp(d, ".value") ||
               !strcmp(d, ".2byte")) {
        data_directive(a, 2, s, e);
    } else if (!strcmp(d, ".long") || !strcmp(d, ".int") || !strcmp(d, ".4byte")) {
        data_directive(a, 4, s, e);
    } else if (!strcmp(d, ".quad") || !strcmp(d, ".8byte") || !strcmp(d, ".dc.a")) {
        data_directive(a, 8, s, e);
    } else if (!strcmp(d, ".ascii")) {
        string_directive(a, 0, s, e);
    } else if (!strcmp(d, ".asciz") || !strcmp(d, ".string") || !strcmp(d, ".string8")) {
        string_directive(a, 1, s, e);
    } else if (!strcmp(d, ".double")) {
        float_directive(a, 8, s, e);
    } else if (!strcmp(d, ".float") || !strcmp(d, ".single")) {
        float_directive(a, 4, s, e);
    } else if (!strcmp(d, ".zero") || !strcmp(d, ".skip") || !strcmp(d, ".space") || !strcmp(d, ".fill")) {
        int n = split_args(s, e, as_, ae, 3);
        if (n < 1) return as_error(a, "%s needs a size", d);
        Expr *x[3] = {0};
        for (int i = 0; i < n; i++)
            if (!(x[i] = as_parse_expr(a, as_[i], ae[i]))) return;
        int64_t w = 1;
        if (!strcmp(d, ".fill")) { // .fill repeat, size, value
            if (n >= 2 && eval_const(a, x[1], &w)) return;
            if (w < 0 || w > 8) return as_error(a, ".fill size must be 0 to 8");
            x[1] = x[2];
        }
        Stmt *st = add_stmt(a, ST_FILL);
        st->ev = as_alloc(a, sizeof(Expr *) * 2);
        st->ev[0] = x[0], st->ev[1] = x[1], st->width = (int)w;
    } else if (!strcmp(d, ".balign") || !strcmp(d, ".align")) { // on x86 ELF, .align counts bytes
        align_directive(a, 0, s, e);
    } else if (!strcmp(d, ".p2align")) {
        align_directive(a, 1, s, e);
    } else if (!strcmp(d, ".equ") || !strcmp(d, ".set") || !strcmp(d, ".equiv") || !strcmp(d, ".eqv")) {
        int n = split_args(s, e, as_, ae, 2);
        if (n != 2) return as_error(a, "%s needs a name and a value", d);
        Sym *sym = name_arg(a, as_[0], ae[0]);
        if (sym && !strcmp(d, ".equiv") && sym->equ) return as_error(a, "%s is already defined", sym->name);
        set_directive(a, sym, as_[1], ae[1]);
    } else if (!strcmp(d, ".comm")) {
        comm_directive(a, 0, s, e);
    } else if (!strcmp(d, ".lcomm")) {
        comm_directive(a, 1, s, e);
    } else if (!strcmp(d, ".uleb128") || !strcmp(d, ".sleb128")) {
        int n = split_args(s, e, as_, ae, 64);
        for (int i = 0; i < n; i++) {
            Expr *x = as_parse_expr(a, as_[i], ae[i]);
            if (!x) return;
            Stmt *st = add_stmt(a, ST_LEB);
            st->width = d[1] == 's';
            st->ev = as_alloc(a, sizeof(Expr *));
            st->ev[0] = x;
        }
    } else if (!strcmp(d, ".intel_syntax")) {
        a->intel = 1;
    } else if (!strcmp(d, ".att_syntax")) {
        a->intel = 0;
    } else if (!strcmp(d, ".code32") || !strcmp(d, ".code16")) {
        as_error(a, "only 64-bit code is supported");
    } else if (!strcmp(d, ".end")) {
        a->ended = 1;
    } else if (!strcmp(d, ".err") || !strcmp(d, ".error")) {
        char msg[256];
        e = trim(&s, e);
        if (unquote(s, e, msg, sizeof(msg))) snprintf(msg, sizeof(msg), "%.*s", (int)(e - s), s);
        as_error(a, "%s", msg[0] ? msg : ".err");
    } else if (!ignored(d)) {
        as_error(a, "unknown directive %s", d);
    }
}

// --- statements ---

static void statement(Asm *a, const char *s, const char *e) {
    for (;;) {
        e = trim(&s, e);
        if (s >= e) return;
        // a label: name:, "quoted name":, or 1: (a local number)
        const char *p = s;
        char name[1024];
        size_t n = 0;
        int quoted = 0;
        if (*p == '"') {
            const char *q = read_string(p, e, name, sizeof(name) - 1, &n);
            if (!q || n >= sizeof(name)) return as_error(a, "bad string");
            p = q, quoted = 1;
        } else if (sym_start((unsigned char)*p) || isdigit((unsigned char)*p)) {
            while (p < e && sym_char((unsigned char)*p)) p++;
            n = (size_t)(p - s);
            if (n >= sizeof(name)) return as_error(a, "name too long");
            memcpy(name, s, n);
        }
        name[n] = 0;
        const char *q = p;
        while (q < e && (*q == ' ' || *q == '\t')) q++;
        if (n && q < e && *q == ':' && (q + 1 >= e || q[1] != ':')) {
            if (!quoted && isdigit((unsigned char)name[0])) {
                char *end;
                long k = strtol(name, &end, 10);
                if (*end || k < 0 || k >= 1000) return as_error(a, "bad local label %s", name);
                a->numlab[k]++;
                char lname[48];
                snprintf(lname, sizeof(lname), ".L%ld\002%d", k, a->numlab[k]);
                define_label(a, sym_get(a, lname));
            } else
                define_label(a, sym_get(a, name));
            s = q + 1;
            continue;
        }
        if (n && q < e && *q == '=' && (q + 1 >= e || q[1] != '=')) { // name = value
            set_directive(a, sym_get(a, name), q + 1, e);
            return;
        }
        if (quoted) return as_error(a, "unexpected string");
        if (!n) return as_error(a, "unexpected '%c'", *s);
        if (name[0] == '.') {
            for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
            directive(a, name, p, e);
            return;
        }
        char ops[4096];
        size_t ol = (size_t)(e - p);
        if (ol >= sizeof(ops)) return as_error(a, "line too long");
        memcpy(ops, p, ol);
        ops[ol] = 0;
        if (a->sects[a->cur].type == SHT_NOBITS) return as_error(a, "instructions can't go in %s", a->sects[a->cur].name);
        void *in = arch_parse(a, name, ops);
        if (in) add_stmt(a, ST_INSN)->insn = in;
        return;
    }
}

// Which repeat directive (.rept, .irp, .irpc) a line starts, or 0; *rest is
// set past the name. .endr gives -1.
static int repeat_kind(const char *s, const char *e, const char **rest) {
    while (s < e && isspace((unsigned char)*s)) s++;
    static const char *names[] = {".rept", ".irpc", ".irp", ".endr"};
    for (int k = 0; k < 4; k++) {
        size_t n = strlen(names[k]);
        if ((size_t)(e - s) < n || strncasecmp(s, names[k], n)) continue;
        if (s + n < e && !isspace((unsigned char)s[n]) && s[n] != ';' && s[n] != '#') continue;
        *rest = s + n;
        return k == 3 ? -1 : k + 1;
    }
    return 0;
}

static void parse_text(Asm *a, const char *text);

// Appends body with every \name replaced by value (and \() removed).
static void subst(char **out, size_t *len, size_t *cap, const char *body, size_t blen, const char *name,
                  const char *val, size_t vlen) {
    size_t nl = name ? strlen(name) : 0;
    for (size_t i = 0; i < blen;) {
        const char *ins = body + i;
        size_t il = 1, skip = 1;
        if (name && body[i] == '\\') {
            if (i + 2 < blen && body[i + 1] == '(' && body[i + 2] == ')')
                ins = "", il = 0, skip = 3;
            else if (i + 1 + nl <= blen && !strncmp(body + i + 1, name, nl) &&
                     (i + 1 + nl == blen || !sym_char((unsigned char)body[i + 1 + nl])))
                ins = val, il = vlen, skip = 1 + nl;
        }
        if (*len + il + 1 > *cap) {
            *cap = (*len + il + 1) * 2;
            *out = realloc(*out, *cap);
            if (!*out) abort();
        }
        memcpy(*out + *len, ins, il);
        *len += il;
        i += skip;
    }
    (*out)[*len] = 0;
}

// Expands .rept count / .irp sym, values / .irpc sym, chars: the body runs
// from body to body_end (whole lines). Each copy is assembled in turn.
static void expand_repeat(Asm *a, int kind, const char *args, const char *args_end, const char *body,
                          const char *body_end, int line) {
    size_t blen = (size_t)(body_end - body), len = 0, cap = blen + 64;
    char *out = malloc(cap);
    if (!out) abort();
    out[0] = 0;
    const char *s = args, *e = trim(&s, args_end);
    if (kind == 1) {
        int64_t n;
        Parser ps = {a, s, e, 0};
        Expr *x = parse_binary(&ps, 0);
        if (!x || ps.bad || eval_const(a, x, &n)) {
            free(out);
            return as_error(a, ".rept needs a constant count");
        }
        for (int64_t i = 0; i < n && !a->ended && !a->nerr; i++) {
            len = 0;
            subst(&out, &len, &cap, body, blen, NULL, NULL, 0);
            a->line = line;
            parse_text(a, out);
        }
    } else {
        const char *q = s;
        while (q < e && sym_char((unsigned char)*q)) q++;
        char name[256];
        size_t nl = (size_t)(q - s);
        if (!nl || nl >= sizeof(name)) {
            free(out);
            return as_error(a, "%s needs a name", kind == 2 ? ".irpc" : ".irp");
        }
        memcpy(name, s, nl);
        name[nl] = 0;
        while (q < e && (isspace((unsigned char)*q) || *q == ',')) q++;
        if (kind == 2) { // .irpc: one copy per character
            for (const char *c = q; (c < e || c == q) && !a->nerr; c++) {
                len = 0;
                subst(&out, &len, &cap, body, blen, name, c, c < e ? 1 : 0);
                a->line = line;
                parse_text(a, out);
                if (c >= e) break;
            }
        } else { // .irp: one copy per comma or space separated value
            const char *v = q;
            do {
                while (v < e && isspace((unsigned char)*v)) v++;
                const char *ve = v;
                while (ve < e && *ve != ',' && !isspace((unsigned char)*ve)) ve++;
                len = 0;
                subst(&out, &len, &cap, body, blen, name, v, (size_t)(ve - v));
                a->line = line;
                parse_text(a, out);
                v = ve;
                while (v < e && isspace((unsigned char)*v)) v++;
                if (v < e && *v == ',') v++;
            } while (v < e && !a->nerr);
        }
    }
    free(out);
}

// Splits the source into lines and statements (';' separates them), and
// drops comments: '#' to the end of the line, "//" after a space, /* ... */.
static void parse_source(Asm *a, const char *text) {
    a->line = 0;
    parse_text(a, text);
}

static void parse_text(Asm *a, const char *text) {
    size_t cap = 4096;
    char *buf = malloc(cap);
    if (!buf) abort();
    int in_comment = 0;
    const char *p = text;
    while (*p && !a->ended) {
        a->line++;
        const char *eol = strchr(p, '\n');
        if (!eol) eol = p + strlen(p);
        if ((size_t)(eol - p) + 1 > cap) {
            cap = (size_t)(eol - p) + 1;
            buf = realloc(buf, cap);
            if (!buf) abort();
        }
        size_t n = 0;
        const char *q = p;
        while (q < eol) {
            if (in_comment) {
                if (q + 1 < eol && q[0] == '*' && q[1] == '/') in_comment = 0, q += 2;
                else q++;
                continue;
            }
            if (*q == '"') { // strings as they are
                buf[n++] = *q++;
                while (q < eol && *q != '"') {
                    if (*q == '\\' && q + 1 < eol) buf[n++] = *q++;
                    buf[n++] = *q++;
                }
                if (q < eol) buf[n++] = *q++;
                continue;
            }
            if (*q == '\'') { // a character constant: 'c' or 'c
                buf[n++] = *q++;
                if (q < eol && *q == '\\' && q + 1 < eol) buf[n++] = *q++;
                if (q < eol) buf[n++] = *q++;
                if (q < eol && *q == '\'') buf[n++] = *q++;
                continue;
            }
            if (*q == '#') break;
            if (q + 1 < eol && q[0] == '/' && q[1] == '*') {
                in_comment = 1, q += 2;
                buf[n++] = ' ';
                continue;
            }
            if (q + 1 < eol && q[0] == '/' && q[1] == '/' && (n == 0 || isspace((unsigned char)buf[n - 1]))) break;
            if (*q == '\r') {
                q++;
                continue;
            }
            buf[n++] = *q++;
        }
        const char *rest;
        int rk = in_comment ? 0 : repeat_kind(buf, buf + n, &rest);
        if (rk > 0) { // collect the body up to the matching .endr
            int line = a->line, depth = 1;
            const char *body = *eol ? eol + 1 : eol, *b = body, *body_end = NULL;
            char *args = as_strndup(a, rest, (size_t)(buf + n - rest));
            while (*b) {
                const char *be = strchr(b, '\n');
                if (!be) be = b + strlen(b);
                const char *r;
                int k = repeat_kind(b, be, &r);
                a->line++;
                if (k > 0) depth++;
                else if (k < 0 && --depth == 0) {
                    body_end = b;
                    p = *be ? be + 1 : be;
                    break;
                }
                b = *be ? be + 1 : be;
            }
            if (!body_end) {
                as_error(a, "missing .endr");
                break;
            }
            int end_line = a->line;
            expand_repeat(a, rk, args, args + strlen(args), body, body_end, line);
            a->line = end_line;
            continue;
        }
        if (rk < 0) {
            as_error(a, ".endr without .rept");
            p = *eol ? eol + 1 : eol;
            continue;
        }
        size_t start = 0;
        for (size_t i = 0; i <= n && !a->ended; i++) {
            if (i < n && buf[i] == '"') {
                for (i++; i < n && buf[i] != '"'; i++)
                    if (buf[i] == '\\') i++;
                continue;
            }
            if (i < n && buf[i] == '\'') {
                i++;
                if (i < n && buf[i] == '\\') i++;
                if (i + 1 < n && buf[i + 1] == '\'') i++;
                continue;
            }
            if (i == n || buf[i] == ';') {
                statement(a, buf + start, buf + i);
                start = i + 1;
            }
        }
        p = *eol ? eol + 1 : eol;
    }
    if (in_comment) as_error(a, "unterminated /* comment");
    free(buf);
}

// --- layout ---

static int leb_size(int64_t v, int sign) {
    int n = 0;
    for (;;) {
        uint8_t b = v & 0x7F;
        v = sign ? v >> 7 : (int64_t)((uint64_t)v >> 7);
        n++;
        if (sign ? ((v == 0 && !(b & 0x40)) || (v == -1 && (b & 0x40))) : v == 0) return n;
    }
}

static int64_t stmt_size(Asm *a, Stmt *st, int64_t off, int *changed) {
    switch (st->kind) {
    case ST_INSN: {
        Enc enc;
        if (arch_encode(a, st->insn, st->longj, &enc)) return 0;
        if (enc.relaxable && !st->longj) {
            Val v = enc.fix[0].v;
            Sym *t = v.sym;
            int local = t && !v.minus && is_label(t) && t->sect == st->sect && t->bind != B_WEAK;
            // A label ahead was placed by the last pass; what this pass has grown so far
            // moves it too (GNU as's "stretch"). In the first pass, all jumps stay short.
            // Past an alignment ("another region") the growth may be soaked up, so GNU as
            // only adds it there if it is negative, and then never lets the jump look backward.
            int64_t target = local ? t->value : 0, disp;
            int keep = 0;
            if (local && t->placed != a->pass && a->delta) {
                if (a->delta < 0 || t->region == a->region) target += a->delta;
                else if (target + v.off < off + enc.len) keep = 1;
            }
            disp = local ? target + v.off - (off + enc.len) : 0;
            if (a->pass > 1 && !keep && (!local || disp < -128 || disp > 127)) {
                st->longj = 1;
                *changed = 1;
                if (arch_encode(a, st->insn, 1, &enc)) return 0;
            }
        }
        return enc.len;
    }
    case ST_DATA:
    case ST_FLOAT: return (int64_t)st->nev * st->width;
    case ST_BYTES: return st->nbytes;
    case ST_FILL: {
        Val v = as_eval(a, st->ev[0]);
        if (v.sym || v.minus) return as_error(a, "the size must be a number"), 0;
        if (v.off < 0) return as_error(a, "negative size"), 0;
        return v.off * st->width;
    }
    case ST_ALIGN: {
        int64_t pad = (st->align - off % st->align) % st->align;
        if (st->maxskip && pad > st->maxskip) pad = 0;
        return pad;
    }
    case ST_LEB: {
        Val v = as_eval(a, st->ev[0]);
        if (v.sym || v.minus) return as_error(a, "the value must be a number"), 1;
        return leb_size(v.off, st->width);
    }
    }
    return 0;
}

static void layout(Asm *a) {
    a->quiet = 1;
    for (int pass = 1; pass < 200; pass++) {
        int changed = pass <= 2;
        a->pass = pass;
        for (int i = 0; i < a->nsect; i++) a->sects[i].size = 0, a->sects[i].nalign = 0;
        for (int i = 0; i < a->nst; i++) {
            Stmt *st = &a->st[i];
            Section *s = &a->sects[st->sect];
            int64_t off = s->size;
            a->delta = pass > 1 ? off - st->off : 0;
            if (i == 0 || st->sect != a->st[i - 1].sect) a->region = s->nalign;
            if (st->kind == ST_ALIGN) s->nalign++, a->region = s->nalign;
            a->dot.sect = st->sect, a->dot.value = off;
            a->line = st->line;
            if (st->kind == ST_LABEL) {
                if (st->sym->value != off) changed = 1;
                st->sym->value = off;
                st->sym->placed = pass;
                st->sym->region = a->region;
            }
            int64_t size = stmt_size(a, st, off, &changed);
            if (st->size != size) changed = 1;
            st->off = off, st->size = size;
            s->size += size;
        }
        if (!changed) break;
    }
    a->quiet = 0;
}

// --- writing bytes and relocations ---

enum {
    R_X86_64_64 = 1, R_X86_64_PC32 = 2, R_X86_64_GOT32 = 3, R_X86_64_PLT32 = 4, R_X86_64_GOTPCREL = 9,
    R_X86_64_32 = 10, R_X86_64_32S = 11, R_X86_64_16 = 12, R_X86_64_PC16 = 13, R_X86_64_8 = 14,
    R_X86_64_PC8 = 15, R_X86_64_DTPOFF64 = 17, R_X86_64_TPOFF64 = 18, R_X86_64_TLSGD = 19,
    R_X86_64_TLSLD = 20, R_X86_64_DTPOFF32 = 21, R_X86_64_GOTTPOFF = 22, R_X86_64_TPOFF32 = 23,
    R_X86_64_PC64 = 24, R_X86_64_GOTPCRELX = 41, R_X86_64_REX_GOTPCRELX = 42,
};

static int is_tls_reloc(int t) {
    return t == R_X86_64_TPOFF32 || t == R_X86_64_TPOFF64 || t == R_X86_64_DTPOFF32 || t == R_X86_64_DTPOFF64 ||
           t == R_X86_64_TLSGD || t == R_X86_64_TLSLD || t == R_X86_64_GOTTPOFF;
}

static void add_reloc(Asm *a, int sect, int64_t off, int type, Sym *sym, int64_t addend) {
    Section *s = &a->sects[sect];
    if (s->nrel == s->caprel) {
        s->caprel = s->caprel ? s->caprel * 2 : 64;
        s->rel = realloc(s->rel, (size_t)s->caprel * sizeof(Reloc));
        if (!s->rel) abort();
    }
    if (sym == &a->dot) { // "." itself: this section, here
        addend += a->dot.value;
        sym = a->sects[a->dot.sect].sym;
    } else if (is_label(sym) && sym->bind == B_LOCAL && !sym->is_section) {
        if (is_tls_reloc(type)) sym->temp = 0; // thread-local: by its own name, so it must be in the table
        else {                                 // a local label: by its section
            addend += sym->value;
            sym = a->sects[sym->sect].sym;
        }
    }
    sym->used = 1;
    s->rel[s->nrel++] = (Reloc){off, type, sym, addend};
}

static void put_bytes(uint8_t *p, int64_t v, int n) {
    for (int i = 0; i < n; i++) p[i] = (uint8_t)((uint64_t)v >> (8 * i));
}

static int value_fits(int64_t v, int size, int kind) {
    if (size >= 8) return 1;
    int64_t lo = -((int64_t)1 << (8 * size - 1)), hi = ((int64_t)1 << (8 * size)) - 1;
    if (kind == FIX_ABS_S || kind == FIX_PC) hi = ((int64_t)1 << (8 * size - 1)) - 1;
    return v >= lo && v <= hi;
}

// Fills in a value of `size` bytes at `at`, which is offset `off` of section
// `sect`; insn_end is the offset just after its instruction (for FIX_PC).
// rex: whether the instruction has a REX prefix (-1: not an instruction).
static void fixup(Asm *a, int sect, int64_t off, uint8_t *at, int size, int kind, int branch, Val v, int64_t insn_end,
                  int rex) {
    memset(at, 0, (size_t)size);
    if (!v.sym && !v.minus) {
        if (kind == FIX_PC) return as_error(a, "can't jump to a plain number");
        if (!value_fits(v.off, size, kind)) return as_error(a, "value %lld does not fit in %d bytes", (long long)v.off, size);
        put_bytes(at, v.off, size);
        return;
    }
    if (v.minus) { // sym - m: PC-relative when m is here in this section
        Sym *m = v.minus;
        if (!v.sym || !is_label(m) || m->sect != sect || kind == FIX_PC || v.mod)
            return as_error(a, "can't subtract %s here: only a label in this section can be subtracted",
                            m == &a->dot ? "." : m->name);
        if (size != 4 && size != 8) return as_error(a, "a PC-relative value needs 4 or 8 bytes");
        add_reloc(a, sect, off, size == 4 ? R_X86_64_PC32 : R_X86_64_PC64, v.sym, v.off + (off - m->value));
        return;
    }
    Sym *s = v.sym;
    // to a label in this section: known now. Like GNU as, calls and address loads
    // keep a relocation for a global label (another file may replace it), jumps don't.
    if (kind == FIX_PC && is_label(s) && s->sect == sect && v.mod == MOD_NONE &&
        (s->bind == B_LOCAL || (branch == 2 && s->bind == B_GLOBAL))) {
        int64_t d = s->value + v.off - insn_end;
        if (!value_fits(d, size, FIX_PC)) return as_error(a, "jump target out of range");
        put_bytes(at, d, size);
        return;
    }
    int type;
    int64_t addend = v.off;
    if (kind == FIX_PC) addend -= insn_end - off;
    switch (v.mod) {
    case MOD_GOTPCREL: // the relaxable forms, as GNU as writes them: REX_GOTPCRELX after a REX prefix
        type = kind == FIX_PC && rex >= 0 ? (rex ? R_X86_64_REX_GOTPCRELX : R_X86_64_GOTPCRELX) : R_X86_64_GOTPCREL;
        break;
    case MOD_GOTTPOFF: type = R_X86_64_GOTTPOFF; break;
    case MOD_TLSGD: type = R_X86_64_TLSGD; break;
    case MOD_TLSLD: type = R_X86_64_TLSLD; break;
    case MOD_TPOFF: type = size == 8 ? R_X86_64_TPOFF64 : R_X86_64_TPOFF32; break;
    case MOD_DTPOFF: type = size == 8 ? R_X86_64_DTPOFF64 : R_X86_64_DTPOFF32; break;
    case MOD_GOT: type = R_X86_64_GOT32; break;
    case MOD_PLT: type = R_X86_64_PLT32; break;
    default:
        if (kind == FIX_PC) {
            if (size == 1) type = R_X86_64_PC8;
            else if (size == 2) type = R_X86_64_PC16;
            else type = branch && !(is_label(s) && s->bind == B_LOCAL) ? R_X86_64_PLT32 : R_X86_64_PC32;
        } else if (size == 8) type = R_X86_64_64;
        else if (size == 4) type = kind == FIX_ABS_S ? R_X86_64_32S : R_X86_64_32;
        else if (size == 2) type = R_X86_64_16;
        else type = R_X86_64_8;
    }
    int need4 = type == R_X86_64_PLT32 || type == R_X86_64_GOTPCREL || type == R_X86_64_GOTTPOFF ||
                type == R_X86_64_TLSGD || type == R_X86_64_TLSLD || type == R_X86_64_GOT32;
    if (need4 && size != 4) return as_error(a, "this relocation needs 4 bytes");
    if (v.mod != MOD_NONE && v.mod != MOD_PLT)
        sym_get(a, "_GLOBAL_OFFSET_TABLE_")->used = 1; // GNU as names it whenever the GOT is used
    add_reloc(a, sect, off, type, s, addend);
}

static void emit_all(Asm *a) {
    for (int i = 0; i < a->nsect; i++) {
        Section *s = &a->sects[i];
        if (s->type != SHT_NOBITS) {
            s->data = calloc(1, (size_t)(s->size ? s->size : 1));
            if (!s->data) abort();
        }
    }
    for (int i = 0; i < a->nst; i++) {
        Stmt *st = &a->st[i];
        Section *s = &a->sects[st->sect];
        int nobits = s->type == SHT_NOBITS;
        uint8_t *at = nobits ? NULL : s->data + st->off;
        a->dot.sect = st->sect, a->dot.value = st->off;
        a->line = st->line;
        if (nobits && st->kind != ST_LABEL && st->kind != ST_FILL && st->kind != ST_ALIGN && st->kind != ST_SIZE) {
            int zero = st->kind == ST_DATA || st->kind == ST_BYTES || st->kind == ST_FLOAT;
            for (int k = 0; zero && k < st->nev; k++) {
                if (st->kind == ST_FLOAT) zero = st->fv[k] == 0 && !signbit(st->fv[k]);
                else {
                    Val v = as_eval(a, st->ev[k]);
                    zero = !v.sym && !v.minus && !v.off;
                }
            }
            for (int64_t k = 0; zero && st->kind == ST_BYTES && k < st->nbytes; k++) zero = !st->bytes[k];
            if (!zero) as_error(a, "%s can only hold zeros", s->name);
            continue;
        }
        switch (st->kind) {
        case ST_INSN: {
            Enc enc;
            if (arch_encode(a, st->insn, st->longj, &enc)) break;
            if (enc.len != st->size) {
                as_error(a, "internal error: instruction changed size");
                break;
            }
            memcpy(at, enc.b, (size_t)enc.len);
            for (int k = 0; k < enc.nfix; k++)
                fixup(a, st->sect, st->off + enc.fix[k].pos, at + enc.fix[k].pos, enc.fix[k].size, enc.fix[k].kind,
                      enc.fix[k].branch, enc.fix[k].v, st->off + enc.len, enc.rex);
            break;
        }
        case ST_DATA:
            for (int k = 0; k < st->nev; k++)
                fixup(a, st->sect, st->off + (int64_t)k * st->width, at + (int64_t)k * st->width, st->width, FIX_ABS,
                      0, as_eval(a, st->ev[k]), 0, -1);
            break;
        case ST_FLOAT:
            for (int k = 0; k < st->nev; k++) {
                if (st->width == 8) memcpy(at + 8 * k, &st->fv[k], 8);
                else {
                    float f = (float)st->fv[k];
                    memcpy(at + 4 * k, &f, 4);
                }
            }
            break;
        case ST_BYTES: memcpy(at, st->bytes, (size_t)st->nbytes); break;
        case ST_FILL: {
            int64_t fill = 0;
            if (st->ev[1] && eval_const(a, st->ev[1], &fill)) break;
            if (nobits) {
                if (fill) as_error(a, "%s can only hold zeros", s->name);
                break;
            }
            for (int64_t k = 0; k + st->width <= st->size; k += st->width) put_bytes(at + k, fill, st->width);
            break;
        }
        case ST_ALIGN:
            if (nobits || !st->size) break;
            int64_t fill = 0x90;
            if (st->ev && eval_const(a, st->ev[0], &fill)) break;
            if ((s->flags & SHF_EXEC) && (fill & 0xFF) == 0x90) // code: no-op instructions, like GNU as
                arch_nops(at, (int)st->size);
            else if (st->ev)
                memset(at, (int)(fill & 0xFF), (size_t)st->size);
            break;
        case ST_LEB: {
            int64_t v;
            if (eval_const(a, st->ev[0], &v)) break;
            for (int n = 0;; n++) {
                uint8_t b = v & 0x7F;
                v = st->width ? v >> 7 : (int64_t)((uint64_t)v >> 7);
                int done = st->width ? ((v == 0 && !(b & 0x40)) || (v == -1 && (b & 0x40))) : v == 0;
                at[n] = (uint8_t)(b | (done ? 0 : 0x80));
                if (done) break;
            }
            break;
        }
        case ST_SIZE: {
            int64_t v;
            if (!eval_const(a, st->ev[0], &v)) st->sym->size = v, st->sym->sized = 1;
            break;
        }
        }
    }
}

// --- ELF ---

typedef struct {
    uint8_t *p;
    size_t len, cap;
} Buf;

static void buf_put(Buf *b, const void *d, size_t n) {
    if (b->len + n > b->cap) {
        while (b->len + n > b->cap) b->cap = b->cap ? b->cap * 2 : 4096;
        b->p = realloc(b->p, b->cap);
        if (!b->p) abort();
    }
    if (d) memcpy(b->p + b->len, d, n);
    else memset(b->p + b->len, 0, n);
    b->len += n;
}
static void buf_align(Buf *b, size_t al) {
    while (al > 1 && b->len % al) buf_put(b, NULL, 1);
}
static uint32_t buf_str(Buf *b, const char *s) {
    size_t at = b->len;
    buf_put(b, s, strlen(s) + 1);
    return (uint32_t)at;
}

static void w16(uint8_t *p, uint64_t v) { put_bytes(p, (int64_t)v, 2); }
static void w32(uint8_t *p, uint64_t v) { put_bytes(p, (int64_t)v, 4); }
static void w64(uint8_t *p, uint64_t v) { put_bytes(p, (int64_t)v, 8); }

static void elf_header(uint8_t *h, int type, uint64_t entry, int phnum, uint64_t shoff, int shnum, int shstrndx) {
    memset(h, 0, 64);
    memcpy(h, "\177ELF", 4);
    h[4] = 2, h[5] = 1, h[6] = 1; // 64-bit, little-endian, version 1
    w16(h + 16, (uint64_t)type);
    w16(h + 18, 62); // EM_X86_64
    w32(h + 20, 1);
    w64(h + 24, entry);
    w64(h + 32, phnum ? 64 : 0);
    w64(h + 40, shoff);
    w16(h + 52, 64);
    w16(h + 54, phnum ? 56 : 0);
    w16(h + 56, (uint64_t)phnum);
    w16(h + 58, shnum ? 64 : 0);
    w16(h + 60, (uint64_t)shnum);
    w16(h + 62, (uint64_t)shstrndx);
}

static void sym_entry(Buf *b, uint32_t name, int bind, int type, int vis, uint16_t shndx, uint64_t value, uint64_t size) {
    uint8_t e[24] = {0};
    w32(e, name);
    e[4] = (uint8_t)(bind << 4 | type);
    e[5] = (uint8_t)vis;
    w16(e + 6, shndx);
    w64(e + 8, value);
    w64(e + 16, size);
    buf_put(b, e, 24);
}

// Where a symbol is for the symbol table: its section index and value.
static int64_t sym_value(Asm *a, Sym *s, int *shndx) {
    *shndx = 0;
    if (s->equ) {
        Val v = as_eval(a, s->equ);
        if (v.minus) return as_error(a, "%s has no single value", s->name), 0;
        if (!v.sym) return *shndx = 0xFFF1, v.off; // SHN_ABS
        if (is_label(v.sym)) return *shndx = a->sects[v.sym->sect].elf_index, v.sym->value + v.off;
        return as_error(a, "%s is set to something undefined", s->name), 0;
    }
    if (s->common) return *shndx = 0xFFF2, s->comm_align; // SHN_COMMON
    if (is_label(s)) return *shndx = a->sects[s->sect].elf_index, s->value;
    return 0;
}

static void sect_header(uint8_t *h, uint32_t name, uint32_t type, uint64_t flags, uint64_t off, uint64_t size,
                        uint32_t link, uint32_t info, uint64_t align, uint64_t entsize) {
    w32(h, name);
    w32(h + 4, type);
    w64(h + 8, flags);
    w64(h + 24, off);
    w64(h + 32, size);
    w32(h + 40, link);
    w32(h + 44, info);
    w64(h + 48, align);
    w64(h + 56, entsize);
}

static int write_object(Asm *a, unsigned char **out, size_t *outlen) {
    // section numbers: 1..nsect, then a .rela for each section with relocations, .symtab, .strtab, .shstrtab
    int nrela = 0;
    for (int i = 0; i < a->nsect; i++) {
        a->sects[i].elf_index = i + 1;
        if (a->sects[i].nrel) nrela++;
    }
    int symtab = a->nsect + 1 + nrela, strtab = symtab + 1, shstrtab = symtab + 2, nsh = symtab + 3;

    // the symbol table: null, one per section, locals, then globals
    Buf syms = {0}, strs = {0};
    buf_put(&strs, "", 1);
    sym_entry(&syms, 0, 0, 0, 0, 0, 0, 0);
    int nsym = 1, first_global = 0;
    for (int i = 0; i < a->nsect; i++) {
        sym_entry(&syms, 0, 0, 3 /* STT_SECTION */, 0, (uint16_t)a->sects[i].elf_index, 0, 0);
        a->sects[i].sym->elf_index = nsym++;
    }
    a->line = 0;
    for (int global = 0; global < 2; global++) {
        if (global) first_global = nsym;
        for (Sym *s = a->syms; s; s = s->next) {
            if (s->is_section) continue;
            int defined = is_label(s) || s->equ || s->common;
            if (!defined && !s->used && !s->declared) continue;
            if (!defined && s->bind == B_LOCAL) s->bind = B_GLOBAL; // used here, defined elsewhere
            if ((s->bind != B_LOCAL) != global) continue;
            if (!global && s->temp) continue;
            int shndx;
            int64_t value = sym_value(a, s, &shndx);
            if (is_label(s) && (a->sects[s->sect].flags & SHF_TLS)) s->type = 6; // STT_TLS, as GNU as does
            if (s->equ && !s->sized) { // an alias (.set a, b) takes b's size and type
                Val v = as_eval(a, s->equ);
                if (v.sym && !v.minus && !v.off && is_label(v.sym)) {
                    s->size = v.sym->size;
                    if (!s->type) s->type = v.sym->type;
                }
            }
            sym_entry(&syms, buf_str(&strs, s->name), s->bind == B_WEAK ? 2 : global, s->type, s->vis, (uint16_t)shndx,
                      (uint64_t)value, s->common ? (uint64_t)s->comm_size : (uint64_t)s->size);
            s->elf_index = nsym++;
        }
    }
    for (int i = 0; i < a->nsect; i++)
        for (int k = 0; k < a->sects[i].nrel; k++)
            if (a->sects[i].rel[k].sym->elf_index <= 0)
                as_error(a, "internal error: no symbol table entry for %s", a->sects[i].rel[k].sym->name);
    if (a->nerr) {
        free(syms.p), free(strs.p);
        return -1;
    }

    Buf o = {0}, shs = {0};
    buf_put(&o, NULL, 64);
    buf_put(&shs, "", 1);
    uint8_t *sh = calloc((size_t)nsh, 64);
    if (!sh) abort();
    int ri = a->nsect + 1;
    for (int i = 0; i < a->nsect; i++) {
        Section *s = &a->sects[i];
        buf_align(&o, s->align > 16 ? 16 : (size_t)s->align);
        uint64_t off = o.len;
        if (s->type != SHT_NOBITS) buf_put(&o, s->data, (size_t)s->size);
        sect_header(sh + 64 * s->elf_index, buf_str(&shs, s->name), s->type, s->flags, off, (uint64_t)s->size, 0, 0,
                    (uint64_t)s->align, (uint64_t)s->entsize);
    }
    for (int i = 0; i < a->nsect; i++) {
        Section *s = &a->sects[i];
        if (!s->nrel) continue;
        buf_align(&o, 8);
        uint64_t off = o.len;
        for (int k = 0; k < s->nrel; k++) {
            uint8_t r[24];
            w64(r, (uint64_t)s->rel[k].off);
            w64(r + 8, (uint64_t)s->rel[k].sym->elf_index << 32 | (uint64_t)s->rel[k].type);
            w64(r + 16, (uint64_t)s->rel[k].addend);
            buf_put(&o, r, 24);
        }
        char n[300];
        snprintf(n, sizeof(n), ".rela%s", s->name);
        sect_header(sh + 64 * ri++, buf_str(&shs, n), SHT_RELA, SHF_INFO_LINK, off, (uint64_t)s->nrel * 24,
                    (uint32_t)symtab, (uint32_t)s->elf_index, 8, 24);
    }
    buf_align(&o, 8);
    sect_header(sh + 64 * symtab, buf_str(&shs, ".symtab"), SHT_SYMTAB, 0, o.len, syms.len, (uint32_t)strtab,
                (uint32_t)first_global, 8, 24);
    buf_put(&o, syms.p, syms.len);
    sect_header(sh + 64 * strtab, buf_str(&shs, ".strtab"), SHT_STRTAB, 0, o.len, strs.len, 0, 0, 1, 0);
    buf_put(&o, strs.p, strs.len);
    uint32_t shname = buf_str(&shs, ".shstrtab");
    sect_header(sh + 64 * shstrtab, shname, SHT_STRTAB, 0, o.len, shs.len, 0, 0, 1, 0);
    buf_put(&o, shs.p, shs.len);
    buf_align(&o, 8);
    uint64_t shoff = o.len;
    buf_put(&o, sh, (size_t)nsh * 64);
    elf_header(o.p, 1 /* ET_REL */, 0, 0, shoff, nsh, shstrtab);
    free(sh), free(syms.p), free(strs.p), free(shs.p);
    *out = o.p;
    *outlen = o.len;
    return 0;
}

// --- as -x: a static executable from this file alone ---

#define EXE_BASE 0x400000ull
#define PAGE 0x1000ull

static int write_exe(Asm *a, const char *entry, unsigned char **out, size_t *outlen) {
    // three segments: code (r-x), read-only data (r--), data and bss (rw-)
    int *seg_of = calloc((size_t)a->nsect + 1, sizeof(int));
    if (!seg_of) abort();
    a->line = 0;
    int rc = -1;
    for (int i = 0; i < a->nsect; i++) {
        Section *s = &a->sects[i];
        seg_of[i] = -1;
        if (!(s->flags & SHF_ALLOC)) continue;
        if (s->flags & SHF_TLS) {
            if (s->size) {
                as_error(a, "thread-local data (%s) needs a real linker: assemble to .o and use ld", s->name);
                goto out;
            }
            continue;
        }
        seg_of[i] = (s->flags & SHF_EXEC) ? 0 : (s->flags & SHF_WRITE) ? 2 : 1;
    }
    uint64_t vaddr[3], foff[3], filesz[3], memsz[3];
    uint64_t at = EXE_BASE + PAGE; // the first page holds the headers
    for (int g = 0; g < 3; g++) {
        vaddr[g] = at, foff[g] = at - EXE_BASE, filesz[g] = 0;
        for (int nob = 0; nob < 2; nob++) { // file contents first, then the zeroed part
            for (int i = 0; i < a->nsect; i++) {
                Section *s = &a->sects[i];
                if (seg_of[i] != g || (s->type == SHT_NOBITS) != nob) continue;
                at = (at + (uint64_t)s->align - 1) & ~((uint64_t)s->align - 1);
                s->addr = at;
                at += (uint64_t)s->size;
            }
            if (!nob) filesz[g] = at - vaddr[g];
        }
        if (g == 2)
            for (Sym *s = a->syms; s; s = s->next)
                if (s->common) {
                    at = (at + (uint64_t)s->comm_align - 1) & ~((uint64_t)s->comm_align - 1);
                    s->addr = at;
                    at += (uint64_t)s->comm_size;
                }
        memsz[g] = at - vaddr[g];
        at = (at + PAGE - 1) & ~(PAGE - 1);
    }
    for (int i = 0; i < a->nsect; i++) {
        Section *s = &a->sects[i];
        if (seg_of[i] < 0) continue;
        for (int k = 0; k < s->nrel; k++) {
            Reloc *r = &s->rel[k];
            Sym *t = r->sym;
            uint64_t S;
            if (t->is_section) {
                if (seg_of[t->sect] < 0) {
                    as_error(a, "a reference into %s, which isn't loaded", a->sects[t->sect].name);
                    goto out;
                }
                S = a->sects[t->sect].addr;
            } else if (t->common)
                S = t->addr;
            else if (t->equ) {
                Val v = as_eval(a, t->equ);
                if (v.sym || v.minus) {
                    as_error(a, "%s has no single value", t->name);
                    goto out;
                }
                S = (uint64_t)v.off;
            } else if (is_label(t) && seg_of[t->sect] >= 0)
                S = a->sects[t->sect].addr + (uint64_t)t->value;
            else {
                as_error(a, "undefined symbol %s: as -x makes a program from this file alone; to use other files or the "
                            "C library, assemble to .o and link with ld", t->name);
                goto out;
            }
            uint64_t P = s->addr + (uint64_t)r->off, v = S + (uint64_t)r->addend;
            uint8_t *p = s->data + r->off;
            int64_t sv;
            switch (r->type) {
            case R_X86_64_64: w64(p, v); break;
            case R_X86_64_PC64: w64(p, v - P); break;
            case R_X86_64_PC32:
            case R_X86_64_PLT32:
                sv = (int64_t)(v - P);
                if (sv < INT32_MIN || sv > INT32_MAX) goto far;
                w32(p, (uint64_t)sv);
                break;
            case R_X86_64_32:
                if (v > UINT32_MAX) goto far;
                w32(p, v);
                break;
            case R_X86_64_32S:
                if ((int64_t)v < INT32_MIN || (int64_t)v > INT32_MAX) goto far;
                w32(p, v);
                break;
            case R_X86_64_16: w16(p, v); break;
            case R_X86_64_8: p[0] = (uint8_t)v; break;
            case R_X86_64_PC16: w16(p, v - P); break;
            case R_X86_64_PC8: p[0] = (uint8_t)(v - P); break;
            default:
                as_error(a, "the reference to %s (GOT or thread-local) needs a real linker: assemble to .o and use ld",
                         t->name);
                goto out;
            }
            continue;
        far:
            as_error(a, "%s is out of reach of a 32-bit reference", t->name);
            goto out;
        }
    }
    Sym *e = NULL;
    for (Sym *s = a->syms; s; s = s->next)
        if (!s->is_section && !strcmp(s->name, entry)) e = s;
    if (!e || !is_label(e) || seg_of[e->sect] != 0) {
        as_error(a, "no %s: the program needs a label %s in its code where it starts (or name another with -e)", entry, entry);
        goto out;
    }
    int nph = 0;
    uint64_t end = PAGE;
    for (int g = 0; g < 3; g++)
        if (memsz[g]) {
            nph++;
            if (foff[g] + filesz[g] > end) end = foff[g] + filesz[g];
        }
    Buf o = {0};
    buf_put(&o, NULL, (size_t)end);
    elf_header(o.p, 2 /* ET_EXEC */, a->sects[e->sect].addr + (uint64_t)e->value, nph, 0, 0, 0);
    uint8_t *ph = o.p + 64;
    static const int pflags[3] = {5, 4, 6};
    for (int g = 0; g < 3; g++) {
        if (!memsz[g]) continue;
        w32(ph, 1); // PT_LOAD
        w32(ph + 4, (uint64_t)pflags[g]);
        w64(ph + 8, foff[g]);
        w64(ph + 16, vaddr[g]);
        w64(ph + 24, vaddr[g]);
        w64(ph + 32, filesz[g]);
        w64(ph + 40, memsz[g]);
        w64(ph + 48, PAGE);
        ph += 56;
    }
    for (int i = 0; i < a->nsect; i++) {
        Section *s = &a->sects[i];
        if (seg_of[i] >= 0 && s->type != SHT_NOBITS && s->size)
            memcpy(o.p + foff[seg_of[i]] + (s->addr - vaddr[seg_of[i]]), s->data, (size_t)s->size);
    }
    *out = o.p;
    *outlen = o.len;
    rc = 0;
out:
    free(seg_of);
    return rc;
}

// --- entry points ---

static int run(const char *text, const char *name, const char *entry, unsigned char **out, size_t *outlen,
               char *err, size_t errlen) {
    Asm *a = calloc(1, sizeof(Asm));
    if (!a) return -1;
    a->name = name ? name : "<input>";
    a->err = err, a->errlen = errlen;
    if (errlen) err[0] = 0;
    a->dot.name = ".";
    a->dot.temp = 1;
    section(a, ".text", NULL, 0, 0, 0, 0);
    section(a, ".data", NULL, 0, 0, 0, 0);
    section(a, ".bss", NULL, 0, 0, 0, 0);
    parse_source(a, text);
    // local common symbols (.local x; .comm x): at the end of .bss
    for (int i = 0; i < a->nlcomm; i++) {
        Sym *s = a->lcomm[i];
        if (s->sect >= 0) continue;
        {
            s->size = s->comm_size, s->sized = 1;
            a->cur = section(a, ".bss", NULL, 0, 0, 0, 0);
            Stmt *st = add_stmt(a, ST_ALIGN);
            st->align = s->comm_align;
            if (a->sects[a->cur].align < s->comm_align) a->sects[a->cur].align = s->comm_align;
            define_label(a, s);
            st = add_stmt(a, ST_FILL);
            st->ev = as_alloc(a, sizeof(Expr *) * 2);
            st->ev[0] = node(a, E_NUM, NULL, NULL);
            st->ev[0]->num = s->comm_size;
            st->width = 1;
        }
    }
    int rc = -1;
    if (!a->nerr) {
        layout(a);
        a->nerr = 0;
        emit_all(a);
        if (!a->nerr) rc = entry ? write_exe(a, entry, out, outlen) : write_object(a, out, outlen);
    }
    for (int i = 0; i < a->nsect; i++) free(a->sects[i].data), free(a->sects[i].rel);
    free(a->sects);
    free(a->st);
    free(a->lcomm);
    for (int i = 0; i < a->nchunks; i++) free(a->chunks[i]);
    free(a->chunks);
    free(a);
    return rc;
}

int as_assemble(const char *text, const char *name, unsigned char **elf_out, size_t *len_out, char *err, size_t errlen) {
    return run(text, name, NULL, elf_out, len_out, err, errlen);
}

int as_assemble_exe(const char *text, const char *name, const char *entry, unsigned char **elf_out, size_t *len_out,
                    char *err, size_t errlen) {
    return run(text, name, entry ? entry : "_start", elf_out, len_out, err, errlen);
}
