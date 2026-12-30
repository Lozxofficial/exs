// x86-64 for the assembler: register names, operands in AT&T and Intel
// syntax, and the instruction encoder.
//
// Operands are kept in Intel order (destination first) whatever the syntax
// was, and every instruction is encoded through emit(), which writes the
// prefixes, REX, opcode, ModRM, SIB, displacement and immediate from a small
// description (struct form) that each instruction family fills in.
#include "as_int.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { RC_NONE, RC8, RC8H, RC16, RC32, RC64, RCXMM, RCSEG, RCRIP, RCST, RCCR, RCDR };
enum { OP_REG = 1, OP_IMM, OP_MEM };
#define RIP 16

typedef struct {
    int kind;
    int cls, num;          // OP_REG
    int size;              // bytes, when known (register size, Intel "dword ptr")
    int seg;               // segment override (register number), -1 for none
    int base, index, scale; // OP_MEM: register numbers, -1 for none; base RIP for %rip
    int bare;               // an expression alone: a branch target, or an absolute address
    int indirect;           // AT&T '*' (call *%rax)
    Expr *e;                // displacement or immediate value
} Op;

typedef struct {
    char mnem[32];
    uint8_t pfx[4];
    int npfx;
    Op op[4];
    int nop;
} Insn;

// --- registers ---

static const char *const names64[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                        "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
static const char *const names32[16] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
                                        "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
static const char *const names16[16] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
                                        "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"};
static const char *const names8[16] = {"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
                                       "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};
static const char *const names8h[4] = {"ah", "ch", "dh", "bh"};
static const char *const namesseg[6] = {"es", "cs", "ss", "ds", "fs", "gs"};

static int find_reg(const char *s, size_t n, int *cls, int *num) {
    char b[8];
    if (n == 0 || n >= sizeof(b)) return 0;
    for (size_t i = 0; i < n; i++) b[i] = (char)tolower((unsigned char)s[i]);
    b[n] = 0;
    for (int i = 0; i < 16; i++) {
        if (!strcmp(b, names64[i])) return *cls = RC64, *num = i, 1;
        if (!strcmp(b, names32[i])) return *cls = RC32, *num = i, 1;
        if (!strcmp(b, names16[i])) return *cls = RC16, *num = i, 1;
        if (!strcmp(b, names8[i])) return *cls = RC8, *num = i, 1;
    }
    for (int i = 0; i < 4; i++)
        if (!strcmp(b, names8h[i])) return *cls = RC8H, *num = i + 4, 1;
    for (int i = 0; i < 6; i++)
        if (!strcmp(b, namesseg[i])) return *cls = RCSEG, *num = i, 1;
    if (!strcmp(b, "rip")) return *cls = RCRIP, *num = RIP, 1;
    if (b[0] == 'r' && n >= 3 && b[n - 1] == 'l') { // r8l..r15l, another name for r8b..r15b
        int k = atoi(b + 1);
        if (k >= 8 && k <= 15 && (size_t)(k >= 10 ? 4 : 3) == n) return *cls = RC8, *num = k, 1;
    }
    if (!strcmp(b, "st")) return *cls = RCST, *num = 0, 1;
    if (n == 5 && !strncmp(b, "st(", 3) && b[3] >= '0' && b[3] <= '7' && b[4] == ')') return *cls = RCST, *num = b[3] - '0', 1;
    if ((!strncmp(b, "cr", 2) || !strncmp(b, "dr", 2)) && n >= 3 && n <= 4 && isdigit((unsigned char)b[2])) {
        int k = atoi(b + 2);
        if (k < 16 && (n == 3 || b[2] == '1')) return *cls = b[0] == 'c' ? RCCR : RCDR, *num = k, 1;
    }
    if (!strncmp(b, "xmm", 3) && n > 3 && n <= 5 && isdigit((unsigned char)b[3])) {
        int k = atoi(b + 3);
        if (k < 16 && (n == 4 || b[3] != '0')) return *cls = RCXMM, *num = k, 1;
    }
    return 0;
}

static int regsize(int cls) {
    switch (cls) {
    case RC8: case RC8H: return 1;
    case RC16: return 2;
    case RC32: return 4;
    case RC64: return 8;
    case RCXMM: return 16;
    }
    return 0;
}

static int is_gpr(const Op *o) { return o->kind == OP_REG && o->cls >= RC8 && o->cls <= RC64; }
static int is_xmm(const Op *o) { return o->kind == OP_REG && o->cls == RCXMM; }
static int is_rm(const Op *o) { return o->kind == OP_REG || o->kind == OP_MEM; }
static int is_target(const Op *o) {
    return o->kind == OP_MEM && o->bare && !o->indirect && o->seg < 0 && o->base < 0 && o->index < 0;
}

// --- operand parsing ---

static const char *skipws(const char *s, const char *e) {
    while (s < e && isspace((unsigned char)*s)) s++;
    return s;
}
static const char *trimend(const char *s, const char *e) {
    while (e > s && isspace((unsigned char)e[-1])) e--;
    return e;
}

static int ident_char(int c) { return isalnum(c) || c == '_' || c == '.' || c == '$'; }

// Parses "%reg" (AT&T) or "reg" (Intel) exactly filling [s, e).
static int whole_reg(const char *s, const char *e, int *cls, int *num) {
    s = skipws(s, e);
    e = trimend(s, e);
    if (s < e && *s == '%') s++;
    return find_reg(s, (size_t)(e - s), cls, num);
}

static void init_op(Op *o) {
    memset(o, 0, sizeof(*o));
    o->seg = o->base = o->index = -1;
}

// Finds the matching ')' or ']' of the bracket at s, or NULL.
static const char *match_close(const char *s, const char *e) {
    int depth = 0;
    for (const char *p = s; p < e; p++) {
        if (*p == '"') {
            for (p++; p < e && *p != '"'; p++)
                if (*p == '\\') p++;
            continue;
        }
        if (*p == '(' || *p == '[') depth++;
        else if (*p == ')' || *p == ']') {
            if (--depth == 0) return p;
        }
    }
    return NULL;
}

// AT&T memory: disp(base, index, scale) with any part missing.
static int parse_att_mem(Asm *a, const char *s, const char *e, Op *o) {
    o->kind = OP_MEM;
    const char *open = NULL;
    e = trimend(s, e);
    if (e > s && e[-1] == ')') { // find the '(' of the last group; it holds registers if it starts with % or ,
        int depth = 0;
        for (const char *p = e - 1; p >= s; p--) {
            if (*p == ')') depth++;
            else if (*p == '(' && --depth == 0) {
                const char *q = skipws(p + 1, e);
                if (*q == '%' || *q == ',' || (as_intel(a) && 0)) open = p;
                else {
                    int c, n;
                    const char *r = q;
                    while (r < e && ident_char((unsigned char)*r)) r++;
                    if (find_reg(q, (size_t)(r - q), &c, &n)) open = p; // registers without % (noprefix)
                }
                break;
            }
        }
    }
    const char *dend = open ? open : e;
    if (skipws(s, dend) < dend) {
        o->e = as_parse_expr(a, s, dend);
        if (!o->e) return -1;
    }
    if (!open) {
        if (!o->e) return as_error(a, "missing operand"), -1;
        o->bare = 1;
        return 0;
    }
    // inside the parentheses
    const char *p = open + 1, *close = e - 1;
    const char *parts[3][2];
    int n = 0;
    const char *start = p;
    for (; p <= close; p++) {
        if (p == close || *p == ',') {
            if (n == 3) return as_error(a, "too many parts in memory operand"), -1;
            parts[n][0] = start, parts[n][1] = p, n++;
            start = p + 1;
        }
    }
    int cls, num;
    if (n >= 1 && skipws(parts[0][0], parts[0][1]) < trimend(parts[0][0], parts[0][1])) {
        if (!whole_reg(parts[0][0], parts[0][1], &cls, &num) || (cls != RC64 && cls != RCRIP))
            return as_error(a, "bad base register in memory operand"), -1;
        o->base = num;
    }
    if (n >= 2 && skipws(parts[1][0], parts[1][1]) < trimend(parts[1][0], parts[1][1])) {
        if (!whole_reg(parts[1][0], parts[1][1], &cls, &num) || cls != RC64 || num == 4)
            return as_error(a, "bad index register in memory operand"), -1;
        o->index = num;
    }
    o->scale = 1;
    if (n >= 3) {
        const char *q = skipws(parts[2][0], parts[2][1]);
        const char *qe = trimend(q, parts[2][1]);
        if (q < qe) {
            o->scale = (int)strtol(q, NULL, 0);
            if (o->scale != 1 && o->scale != 2 && o->scale != 4 && o->scale != 8)
                return as_error(a, "scale must be 1, 2, 4 or 8"), -1;
        }
    }
    if (o->base == RIP && o->index >= 0) return as_error(a, "%%rip can't have an index"), -1;
    return 0;
}

static int parse_att(Asm *a, const char *s, const char *e, Op *o) {
    init_op(o);
    s = skipws(s, e);
    e = trimend(s, e);
    if (s < e && *s == '*') o->indirect = 1, s = skipws(s + 1, e);
    if (s >= e) return as_error(a, "missing operand"), -1;
    if (*s == '$') {
        o->kind = OP_IMM;
        o->e = as_parse_expr(a, s + 1, e);
        return o->e ? 0 : -1;
    }
    if (*s == '%') {
        const char *r = s + 1;
        while (r < e && isalnum((unsigned char)*r)) r++;
        if (r - s == 3 && !strncasecmp(s + 1, "st", 2)) { // %st(1)
            const char *t = skipws(r, e);
            if (t < e && *t == '(') {
                const char *close = memchr(t, ')', (size_t)(e - t));
                if (!close) return as_error(a, "bad %%st register"), -1;
                char buf[8];
                const char *d = skipws(t + 1, close);
                if (close - d < 1 || !isdigit((unsigned char)*d)) return as_error(a, "bad %%st register"), -1;
                snprintf(buf, sizeof(buf), "st(%c)", *d);
                if (skipws(close + 1, e) != e) return as_error(a, "junk after register"), -1;
                int cls, num;
                if (!find_reg(buf, 5, &cls, &num)) return as_error(a, "bad %%st register"), -1;
                o->kind = OP_REG, o->cls = cls, o->num = num;
                return 0;
            }
        }
        int cls, num;
        if (!find_reg(s + 1, (size_t)(r - s - 1), &cls, &num))
            return as_error(a, "unknown register %%%.*s", (int)(r - s - 1), s + 1), -1;
        const char *q = skipws(r, e);
        if (cls == RCSEG && q < e && *q == ':') {
            int rc = parse_att_mem(a, q + 1, e, o);
            o->seg = num;
            o->bare = 0;
            return rc;
        }
        if (q != e) return as_error(a, "junk after register"), -1;
        o->kind = OP_REG, o->cls = cls, o->num = num, o->size = regsize(cls);
        return 0;
    }
    return parse_att_mem(a, s, e, o);
}

static int ptr_size(const char *s, size_t n) {
    static const struct { const char *n; int s; } t[] = {
        {"byte", 1}, {"word", 2}, {"dword", 4}, {"qword", 8}, {"tbyte", 10}, {"xmmword", 16}, {"oword", 16}};
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (strlen(t[i].n) == n && !strncasecmp(s, t[i].n, n)) return t[i].s;
    return 0;
}

// Intel memory: [base + index*scale + disp], with the terms in any order.
static int parse_intel_brackets(Asm *a, const char *s, const char *e, Op *o, const char *pre, const char *pre_end) {
    o->kind = OP_MEM;
    char disp[512];
    size_t dl = 0;
    if (pre && skipws(pre, pre_end) < pre_end) {
        int n = snprintf(disp, sizeof(disp), "(%.*s)", (int)(pre_end - pre), pre);
        if (n < 0 || (size_t)n >= sizeof(disp)) return as_error(a, "operand too long"), -1;
        dl = (size_t)n;
    }
    const char *p = s;
    while (p < e) {
        p = skipws(p, e);
        if (p >= e) break;
        int neg = 0;
        if (*p == '+' || *p == '-') {
            neg = *p == '-';
            p = skipws(p + 1, e);
        }
        const char *t = p;
        int depth = 0;
        while (p < e && !(depth == 0 && (*p == '+' || *p == '-') && p > t)) {
            if (*p == '(' || *p == '[') depth++;
            if (*p == ')' || *p == ']') depth--;
            p++;
        }
        const char *te = trimend(t, p);
        // a segment "fs:" inside the brackets
        int cls, num;
        const char *colon = memchr(t, ':', (size_t)(te - t));
        if (colon && whole_reg(t, colon, &cls, &num) && cls == RCSEG) {
            o->seg = num;
            t = skipws(colon + 1, te);
        }
        if (whole_reg(t, te, &cls, &num)) {
            if (neg || (cls != RC64 && cls != RCRIP)) return as_error(a, "bad register in memory operand"), -1;
            if (o->base < 0) o->base = num;
            else if (o->index < 0 && num != RIP) o->index = num, o->scale = 1;
            else return as_error(a, "too many registers in memory operand"), -1;
            continue;
        }
        const char *star = NULL;
        for (const char *q = t; q < te; q++)
            if (*q == '*') star = q;
        if (star) {
            const char *rs = t, *re = star, *ns = star + 1, *ne = te;
            if (!whole_reg(rs, re, &cls, &num)) rs = star + 1, re = te, ns = t, ne = star;
            if (whole_reg(rs, re, &cls, &num)) {
                if (neg || cls != RC64 || num == 4 || o->index >= 0) return as_error(a, "bad index register"), -1;
                o->index = num;
                o->scale = (int)strtol(skipws(ns, ne), NULL, 0);
                if (o->scale != 1 && o->scale != 2 && o->scale != 4 && o->scale != 8)
                    return as_error(a, "scale must be 1, 2, 4 or 8"), -1;
                continue;
            }
        }
        int n = snprintf(disp + dl, sizeof(disp) - dl, "%s(%.*s)", neg ? "-" : (dl ? "+" : ""), (int)(te - t), t);
        if (n < 0 || (size_t)n >= sizeof(disp) - dl) return as_error(a, "operand too long"), -1;
        dl += (size_t)n;
    }
    if (dl) {
        o->e = as_parse_expr(a, disp, disp + dl);
        if (!o->e) return -1;
    }
    if (o->base == RIP && o->index >= 0) return as_error(a, "rip can't have an index"), -1;
    return 0;
}

static int parse_intel(Asm *a, const char *s, const char *e, Op *o) {
    init_op(o);
    s = skipws(s, e);
    e = trimend(s, e);
    if (s >= e) return as_error(a, "missing operand"), -1;
    // "dword ptr", "qword", ...
    const char *w = s;
    while (w < e && isalpha((unsigned char)*w)) w++;
    int ps = ptr_size(s, (size_t)(w - s));
    if (ps) {
        o->size = ps;
        s = skipws(w, e);
        if (e - s >= 3 && !strncasecmp(s, "ptr", 3) && (e - s == 3 || !ident_char((unsigned char)s[3])))
            s = skipws(s + 3, e);
    }
    if (e - s > 6 && !strncasecmp(s, "offset", 6) && isspace((unsigned char)s[6])) {
        o->kind = OP_IMM;
        o->e = as_parse_expr(a, s + 7, e);
        return o->e ? 0 : -1;
    }
    // a segment before the brackets: fs:[...] or fs:0x28
    int cls, num;
    const char *colon = NULL;
    for (const char *p = s; p < e && *p != '['; p++)
        if (*p == ':') { colon = p; break; }
    if (colon && whole_reg(s, colon, &cls, &num) && cls == RCSEG) {
        o->seg = num;
        s = skipws(colon + 1, e);
    }
    const char *br = memchr(s, '[', (size_t)(e - s));
    if (br) {
        const char *close = match_close(br, e);
        if (!close || skipws(close + 1, e) != e) return as_error(a, "bad memory operand"), -1;
        int sz = o->size, seg = o->seg;
        int rc = parse_intel_brackets(a, br + 1, close, o, s, br);
        if (sz) o->size = sz;
        if (seg >= 0) o->seg = seg;
        return rc;
    }
    if (o->seg < 0 && whole_reg(s, e, &cls, &num)) {
        o->kind = OP_REG, o->cls = cls, o->num = num, o->size = regsize(cls);
        return 0;
    }
    o->e = as_parse_expr(a, s, e);
    if (!o->e) return -1;
    if (o->seg < 0 && !o->size && as_expr_is_const(a, o->e)) o->kind = OP_IMM;
    else o->kind = OP_MEM, o->bare = o->seg < 0;
    return 0;
}

static const struct { const char *name; uint8_t byte; } prefixes[] = {
    {"lock", 0xF0}, {"rep", 0xF3}, {"repe", 0xF3}, {"repz", 0xF3}, {"repne", 0xF2}, {"repnz", 0xF2},
    {"data16", 0x66}, {"notrack", 0x3E}, {"cs", 0x2E}, {"ds", 0x3E}, {"es", 0x26}, {"ss", 0x36},
    {"fs", 0x64}, {"gs", 0x65},
};

void *arch_parse(Asm *a, const char *mnem, const char *ops) {
    Insn *in = as_alloc(a, sizeof(Insn));
    // prefixes written before the mnemonic: "lock cmpxchg ...", "rep stosb"
    for (;;) {
        size_t i, n = sizeof(prefixes) / sizeof(prefixes[0]);
        for (i = 0; i < n; i++)
            if (!strcasecmp(mnem, prefixes[i].name)) break;
        if (i == n) break;
        const char *s = ops ? skipws(ops, ops + strlen(ops)) : "";
        if (!*s || in->npfx == 4) { // a prefix on its own line: just the byte
            if (in->npfx == 4) return as_error(a, "too many prefixes"), NULL;
            in->pfx[in->npfx++] = prefixes[i].byte;
            mnem = "";
            ops = "";
            break;
        }
        in->pfx[in->npfx++] = prefixes[i].byte;
        const char *t = s;
        while (*t && !isspace((unsigned char)*t)) t++;
        static char word[32];
        if ((size_t)(t - s) >= sizeof(word)) return as_error(a, "bad instruction"), NULL;
        memcpy(word, s, (size_t)(t - s));
        word[t - s] = 0;
        mnem = word;
        ops = t;
    }
    if (strlen(mnem) >= sizeof(in->mnem)) return as_error(a, "unknown instruction %s", mnem), NULL;
    for (size_t i = 0; mnem[i]; i++) in->mnem[i] = (char)tolower((unsigned char)mnem[i]);
    if (!ops) return in;
    const char *e = ops + strlen(ops);
    const char *s = skipws(ops, e);
    if (s == e) return in;
    // split at top-level commas
    const char *start = s;
    int depth = 0;
    for (const char *p = s;; p++) {
        if (p < e && *p == '"') {
            for (p++; p < e && *p != '"'; p++)
                if (*p == '\\') p++;
            continue;
        }
        if (p < e && (*p == '(' || *p == '[')) depth++;
        if (p < e && (*p == ')' || *p == ']')) depth--;
        if (p == e || (*p == ',' && depth == 0)) {
            if (in->nop == 4) return as_error(a, "too many operands"), NULL;
            Op *o = &in->op[in->nop++];
            if ((as_intel(a) ? parse_intel : parse_att)(a, start, p, o)) return NULL;
            if (p == e) break;
            start = p + 1;
        }
    }
    if (!as_intel(a)) // AT&T writes the destination last
        for (int i = 0; i < in->nop / 2; i++) {
            Op t = in->op[i];
            in->op[i] = in->op[in->nop - 1 - i];
            in->op[in->nop - 1 - i] = t;
        }
    return in;
}

// --- encoding ---

typedef struct {
    Asm *a;
    Insn *in;
    Enc *o;
} Ctx;

struct form {
    int mand;      // mandatory prefix (0x66, 0xF2, 0xF3) of SSE instructions, or 0
    int size;      // operand size: 2 adds 0x66, 8 adds REX.W
    int d64;       // 64 bits is this instruction's default size: no REX.W for it
    uint8_t opc[3];
    int nopc;
    int regf;      // ModRM reg field: register number or /digit; -1: no ModRM
    Op *regop;     // the register in the reg field, if it is one
    Op *rm;        // the ModRM r/m operand
    Op *plus;      // register added to the last opcode byte (push %rbx)
    int imm, immkind; // immediate: size, FIX_* kind
    Op *immop;
    int64_t immval; // used when immop is NULL
    int imm2;       // a second immediate (8-bit), from imm2val
    int64_t imm2val;
    int rel;        // branch displacement size (1 or 4)
    Op *relop;
};

static void put(Ctx *c, uint8_t b) {
    if (c->o->len < (int)sizeof(c->o->b)) c->o->b[c->o->len++] = b;
}
static void put_le(Ctx *c, int64_t v, int n) {
    for (int i = 0; i < n; i++) put(c, (uint8_t)((uint64_t)v >> (8 * i)));
}

static int fits(int64_t v, int size, int kind) {
    switch (size) {
    case 1: return v >= -128 && v <= 255;
    case 2: return v >= -32768 && v <= 65535;
    case 4: return kind == FIX_ABS_S ? v >= INT32_MIN && v <= INT32_MAX : v >= INT32_MIN && v <= (int64_t)UINT32_MAX;
    }
    return 1;
}
static int fits8(int64_t v) { return v >= -128 && v <= 127; }

static int put_val(Ctx *c, Val v, int size, int kind) {
    if (v.sym || v.minus) {
        if (c->o->nfix == 3) return as_error(c->a, "instruction too complex"), -1;
        c->o->fix[c->o->nfix++] = (Fix){c->o->len, size, kind, 0, v};
        put_le(c, 0, size);
        return 0;
    }
    if (!fits(v.off, size, kind)) return as_error(c->a, "value %lld does not fit in %d bytes", (long long)v.off, size), -1;
    put_le(c, v.off, size);
    return 0;
}

static Val opval(Ctx *c, Op *o) {
    if (!o || !o->e) return (Val){0};
    return as_eval(c->a, o->e);
}

static const uint8_t segpfx[6] = {0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65};

static int emit(Ctx *c, struct form *f) {
    Op *rm = f->rm;
    Op *mem = rm && rm->kind == OP_MEM ? rm : NULL;
    for (int i = 0; i < c->in->npfx; i++) put(c, c->in->pfx[i]);
    if (mem && mem->seg >= 0) put(c, segpfx[mem->seg]);
    if (f->size == 2) put(c, 0x66);
    if (f->mand) put(c, (uint8_t)f->mand);
    int rex = 0, need40 = 0, high = 0;
    if (f->size == 8 && !f->d64) rex |= 8;
    if (f->regf >= 8) rex |= 4;
    Op *regs[3] = {f->regop, rm && rm->kind == OP_REG ? rm : NULL, f->plus};
    for (int i = 0; i < 3; i++) {
        if (!regs[i]) continue;
        if (regs[i]->cls == RC8 && regs[i]->num >= 4 && regs[i]->num < 8) need40 = 1;
        if (regs[i]->cls == RC8H) high = 1;
    }
    if (mem) {
        if (mem->base >= 8 && mem->base != RIP) rex |= 1;
        if (mem->index >= 8) rex |= 2;
    } else if (rm && rm->num >= 8)
        rex |= 1;
    if (f->plus && f->plus->num >= 8) rex |= 1;
    if (high && (rex || need40)) return as_error(c->a, "can't use %%ah, %%bh, %%ch or %%dh here"), -1;
    if (rex || need40) put(c, (uint8_t)(0x40 | rex)), c->o->rex = 1;
    for (int i = 0; i < f->nopc; i++)
        put(c, (uint8_t)(f->opc[i] + (i == f->nopc - 1 && f->plus ? (f->plus->num & 7) : 0)));
    if (f->regf >= 0) {
        int reg = f->regf & 7;
        if (!rm) return as_error(c->a, "internal: no r/m operand"), -1;
        if (!mem) {
            put(c, (uint8_t)(0xC0 | reg << 3 | (rm->num & 7)));
        } else {
            Val d = opval(c, mem);
            int sym = d.sym || d.minus;
            if (mem->base == RIP) {
                put(c, (uint8_t)(reg << 3 | 5));
                if (!sym) { // a plain number: the distance itself
                    if (put_val(c, d, 4, FIX_ABS_S)) return -1;
                } else {
                    if (c->o->nfix == 3) return as_error(c->a, "instruction too complex"), -1;
                    c->o->fix[c->o->nfix++] = (Fix){c->o->len, 4, FIX_PC, 0, d};
                    put_le(c, 0, 4);
                }
            } else if (mem->base < 0 && mem->index < 0) {
                put(c, (uint8_t)(reg << 3 | 4));
                put(c, 0x25);
                if (put_val(c, d, 4, FIX_ABS_S)) return -1;
            } else {
                int b = mem->base, x = mem->index;
                int sib = x >= 0 || b < 0 || (b & 7) == 4;
                int mod;
                if (b < 0) mod = 0;
                else if (!sym && d.off == 0 && (b & 7) != 5) mod = 0;
                else if (!sym && fits8(d.off)) mod = 1;
                else mod = 2;
                put(c, (uint8_t)(mod << 6 | reg << 3 | (sib ? 4 : (b & 7))));
                if (sib) {
                    int ss = mem->scale == 8 ? 3 : mem->scale == 4 ? 2 : mem->scale == 2 ? 1 : 0;
                    put(c, (uint8_t)(ss << 6 | (x >= 0 ? (x & 7) : 4) << 3 | (b < 0 ? 5 : (b & 7))));
                }
                if (mod == 1) put(c, (uint8_t)d.off);
                else if (mod == 2 || b < 0) {
                    if (put_val(c, d, 4, FIX_ABS_S)) return -1;
                }
            }
        }
    }
    if (f->imm) {
        Val v = f->immop ? opval(c, f->immop) : (Val){f->immval, 0, 0, 0};
        if (put_val(c, v, f->imm, f->immkind)) return -1;
    }
    if (f->imm2) put(c, (uint8_t)f->imm2val);
    if (f->rel) {
        Val v = opval(c, f->relop);
        if (c->o->nfix == 3) return as_error(c->a, "instruction too complex"), -1;
        c->o->fix[c->o->nfix++] = (Fix){c->o->len, f->rel, FIX_PC, 1, v};
        put_le(c, 0, f->rel);
    }
    if (c->o->len > 15) return as_error(c->a, "instruction longer than 15 bytes"), -1;
    return 0;
}

static struct form F(void) {
    struct form f;
    memset(&f, 0, sizeof(f));
    f.regf = -1;
    return f;
}
static void opc1(struct form *f, int a) { f->opc[0] = (uint8_t)a, f->nopc = 1; }
static void opc2(struct form *f, int a, int b) { f->opc[0] = (uint8_t)a, f->opc[1] = (uint8_t)b, f->nopc = 2; }
static void opc3(struct form *f, int a, int b, int d) {
    f->opc[0] = (uint8_t)a, f->opc[1] = (uint8_t)b, f->opc[2] = (uint8_t)d, f->nopc = 3;
}

// --- the instructions ---

enum {
    F_ALU = 1, F_MOV, F_MOVABS, F_LEA, F_TEST, F_INCDEC, F_GRP3, F_IMUL, F_SHIFT, F_PUSH, F_POP, F_CALL,
    F_JMP, F_JCC, F_SETCC, F_CMOV, F_MOVX, F_MOVSXD, F_XCHG, F_BT, F_RM0F, F_BSWAP, F_XADD, F_RET, F_INT,
    F_NOP, F_FIXED, F_STR, F_SSE, F_SSEMOV, F_MOVD, F_MOVQ, F_CVTSI2, F_CVT2SI, F_SSEI, F_SHLD, F_PFX,
    F_SSESHIFT, F_SSECMP, F_IN, F_OUT, F_GRP0F,
};

typedef struct {
    const char *name;
    int fam, a, b, c;
    const char *bytes; // F_FIXED
    int suffix;        // takes b/w/l/q
} Mn;

#pragma GCC diagnostic ignored "-Wmissing-field-initializers" // the tables leave unused fields out
#define S 1
static const Mn mns[] = {
    {"add", F_ALU, 0, 0, 0, 0, S}, {"or", F_ALU, 1, 0, 0, 0, S},  {"adc", F_ALU, 2, 0, 0, 0, S},
    {"sbb", F_ALU, 3, 0, 0, 0, S}, {"and", F_ALU, 4, 0, 0, 0, S}, {"sub", F_ALU, 5, 0, 0, 0, S},
    {"xor", F_ALU, 6, 0, 0, 0, S}, {"cmp", F_ALU, 7, 0, 0, 0, S},
    {"mov", F_MOV, 0, 0, 0, 0, S}, {"movabs", F_MOVABS, 0, 0, 0, 0, S}, {"lea", F_LEA, 0, 0, 0, 0, S},
    {"test", F_TEST, 0, 0, 0, 0, S}, {"inc", F_INCDEC, 0, 0, 0, 0, S}, {"dec", F_INCDEC, 1, 0, 0, 0, S},
    {"not", F_GRP3, 2, 0, 0, 0, S}, {"neg", F_GRP3, 3, 0, 0, 0, S}, {"mul", F_GRP3, 4, 0, 0, 0, S},
    {"div", F_GRP3, 6, 0, 0, 0, S}, {"idiv", F_GRP3, 7, 0, 0, 0, S}, {"imul", F_IMUL, 0, 0, 0, 0, S},
    {"rol", F_SHIFT, 0, 0, 0, 0, S}, {"ror", F_SHIFT, 1, 0, 0, 0, S}, {"rcl", F_SHIFT, 2, 0, 0, 0, S},
    {"rcr", F_SHIFT, 3, 0, 0, 0, S}, {"shl", F_SHIFT, 4, 0, 0, 0, S}, {"sal", F_SHIFT, 4, 0, 0, 0, S},
    {"shr", F_SHIFT, 5, 0, 0, 0, S}, {"sar", F_SHIFT, 7, 0, 0, 0, S},
    {"shld", F_SHLD, 0xA4, 0, 0, 0, S}, {"shrd", F_SHLD, 0xAC, 0, 0, 0, S},
    {"push", F_PUSH, 0, 0, 0, 0, S}, {"pop", F_POP, 0, 0, 0, 0, S}, {"call", F_CALL, 0, 0, 0, 0, S},
    {"jmp", F_JMP, 0, 0, 0, 0, S}, {"ret", F_RET, 0, 0, 0, 0, S},
    {"movzx", F_MOVX, 0, 0, 0, 0, 0}, {"movsx", F_MOVX, 1, 0, 0, 0, 0}, {"movsxd", F_MOVSXD, 0, 0, 0, 0, 0},
    {"xchg", F_XCHG, 0, 0, 0, 0, S}, {"bt", F_BT, 4, 0xA3, 0, 0, S}, {"bts", F_BT, 5, 0xAB, 0, 0, S},
    {"btr", F_BT, 6, 0xB3, 0, 0, S}, {"btc", F_BT, 7, 0xBB, 0, 0, S},
    {"bsf", F_RM0F, 0xBC, 0, 0, 0, S}, {"bsr", F_RM0F, 0xBD, 0, 0, 0, S},
    {"popcnt", F_RM0F, 0xB8, 0xF3, 0, 0, S}, {"lzcnt", F_RM0F, 0xBD, 0xF3, 0, 0, S},
    {"tzcnt", F_RM0F, 0xBC, 0xF3, 0, 0, S}, {"bswap", F_BSWAP, 0, 0, 0, 0, S},
    {"cmpxchg", F_XADD, 0xB0, 0, 0, 0, S}, {"xadd", F_XADD, 0xC0, 0, 0, 0, S},
    {"int", F_INT, 0, 0, 0, 0, 0}, {"nop", F_NOP, 0, 0, 0, 0, S},
    {"lock", F_PFX, 0xF0, 0, 0, 0, 0},
    // no operands
    {"leave", F_FIXED, 0, 0, 0, "\xC9", S}, {"hlt", F_FIXED, 0, 0, 0, "\xF4", 0},
    {"syscall", F_FIXED, 0, 0, 0, "\x0F\x05", 0}, {"sysret", F_FIXED, 0, 0, 0, "\x0F\x07", 0},
    {"int3", F_FIXED, 0, 0, 0, "\xCC", 0}, {"ud2", F_FIXED, 0, 0, 0, "\x0F\x0B", 0},
    {"cqto", F_FIXED, 0, 0, 0, "\x48\x99", 0}, {"cqo", F_FIXED, 0, 0, 0, "\x48\x99", 0},
    {"cltd", F_FIXED, 0, 0, 0, "\x99", 0}, {"cdq", F_FIXED, 0, 0, 0, "\x99", 0},
    {"cwtd", F_FIXED, 0, 0, 0, "\x66\x99", 0}, {"cwd", F_FIXED, 0, 0, 0, "\x66\x99", 0},
    {"cltq", F_FIXED, 0, 0, 0, "\x48\x98", 0}, {"cdqe", F_FIXED, 0, 0, 0, "\x48\x98", 0},
    {"cwtl", F_FIXED, 0, 0, 0, "\x98", 0}, {"cwde", F_FIXED, 0, 0, 0, "\x98", 0},
    {"cbtw", F_FIXED, 0, 0, 0, "\x66\x98", 0}, {"cbw", F_FIXED, 0, 0, 0, "\x66\x98", 0},
    {"cld", F_FIXED, 0, 0, 0, "\xFC", 0}, {"std", F_FIXED, 0, 0, 0, "\xFD", 0},
    {"clc", F_FIXED, 0, 0, 0, "\xF8", 0}, {"stc", F_FIXED, 0, 0, 0, "\xF9", 0},
    {"cmc", F_FIXED, 0, 0, 0, "\xF5", 0}, {"cli", F_FIXED, 0, 0, 0, "\xFA", 0},
    {"sti", F_FIXED, 0, 0, 0, "\xFB", 0}, {"pause", F_FIXED, 0, 0, 0, "\xF3\x90", 0},
    {"mfence", F_FIXED, 0, 0, 0, "\x0F\xAE\xF0", 0}, {"lfence", F_FIXED, 0, 0, 0, "\x0F\xAE\xE8", 0},
    {"sfence", F_FIXED, 0, 0, 0, "\x0F\xAE\xF8", 0}, {"cpuid", F_FIXED, 0, 0, 0, "\x0F\xA2", 0},
    {"rdtsc", F_FIXED, 0, 0, 0, "\x0F\x31", 0}, {"rdtscp", F_FIXED, 0, 0, 0, "\x0F\x01\xF9", 0},
    {"lahf", F_FIXED, 0, 0, 0, "\x9F", 0}, {"sahf", F_FIXED, 0, 0, 0, "\x9E", 0},
    {"pushfq", F_FIXED, 0, 0, 0, "\x9C", 0}, {"popfq", F_FIXED, 0, 0, 0, "\x9D", 0},
    {"pushf", F_FIXED, 0, 0, 0, "\x9C", 0}, {"popf", F_FIXED, 0, 0, 0, "\x9D", 0},
    {"iretq", F_FIXED, 0, 0, 0, "\x48\xCF", 0}, {"endbr64", F_FIXED, 0, 0, 0, "\xF3\x0F\x1E\xFA", 0},
    {"xlat", F_FIXED, 0, 0, 0, "\xD7", 0}, {"xlatb", F_FIXED, 0, 0, 0, "\xD7", 0},
    {"wrmsr", F_FIXED, 0, 0, 0, "\x0F\x30", 0}, {"rdmsr", F_FIXED, 0, 0, 0, "\x0F\x32", 0},
    {"rdpmc", F_FIXED, 0, 0, 0, "\x0F\x33", 0}, {"swapgs", F_FIXED, 0, 0, 0, "\x0F\x01\xF8", 0},
    {"lretq", F_FIXED, 0, 0, 0, "\x48\xCB", 0}, {"lret", F_FIXED, 0, 0, 0, "\xCB", 0},
    {"iret", F_FIXED, 0, 0, 0, "\xCF", 0}, {"iretl", F_FIXED, 0, 0, 0, "\xCF", 0},
    {"sysretq", F_FIXED, 0, 0, 0, "\x48\x0F\x07", 0}, {"sysretl", F_FIXED, 0, 0, 0, "\x0F\x07", 0},
    {"xgetbv", F_FIXED, 0, 0, 0, "\x0F\x01\xD0", 0}, {"xsetbv", F_FIXED, 0, 0, 0, "\x0F\x01\xD1", 0},
    {"wbinvd", F_FIXED, 0, 0, 0, "\x0F\x09", 0}, {"invd", F_FIXED, 0, 0, 0, "\x0F\x08", 0},
    {"clts", F_FIXED, 0, 0, 0, "\x0F\x06", 0}, {"monitor", F_FIXED, 0, 0, 0, "\x0F\x01\xC8", 0},
    {"mwait", F_FIXED, 0, 0, 0, "\x0F\x01\xC9", 0}, {"stac", F_FIXED, 0, 0, 0, "\x0F\x01\xCB", 0},
    {"clac", F_FIXED, 0, 0, 0, "\x0F\x01\xCA", 0}, {"int1", F_FIXED, 0, 0, 0, "\xF1", 0},
    {"fwait", F_FIXED, 0, 0, 0, "\x9B", 0}, {"wait", F_FIXED, 0, 0, 0, "\x9B", 0},
    {"sysenter", F_FIXED, 0, 0, 0, "\x0F\x34", 0}, {"rsm", F_FIXED, 0, 0, 0, "\x0F\xAA", 0},
    {"emms", F_FIXED, 0, 0, 0, "\x0F\x77", 0}, {"vzeroupper", F_FIXED, 0, 0, 0, "\xC5\xF8\x77", 0},
    // a = second opcode byte after 0F, b = /digit, c: 1 size from the register, 2 REX.W, 4 memory only
    {"sgdt", F_GRP0F, 0x01, 0, 4, 0, S}, {"sidt", F_GRP0F, 0x01, 1, 4, 0, S}, {"lgdt", F_GRP0F, 0x01, 2, 4, 0, S},
    {"lidt", F_GRP0F, 0x01, 3, 4, 0, S}, {"invlpg", F_GRP0F, 0x01, 7, 4, 0, 0}, {"smsw", F_GRP0F, 0x01, 4, 1, 0, S},
    {"lmsw", F_GRP0F, 0x01, 6, 0, 0, S}, {"sldt", F_GRP0F, 0x00, 0, 0, 0, S}, {"str", F_GRP0F, 0x00, 1, 0, 0, S},
    {"lldt", F_GRP0F, 0x00, 2, 0, 0, S}, {"ltr", F_GRP0F, 0x00, 3, 0, 0, S}, {"verr", F_GRP0F, 0x00, 4, 0, 0, 0},
    {"verw", F_GRP0F, 0x00, 5, 0, 0, 0}, {"fxsave", F_GRP0F, 0xAE, 0, 4, 0, 0}, {"fxrstor", F_GRP0F, 0xAE, 1, 4, 0, 0},
    {"fxsave64", F_GRP0F, 0xAE, 0, 6, 0, 0}, {"fxrstor64", F_GRP0F, 0xAE, 1, 6, 0, 0},
    {"ldmxcsr", F_GRP0F, 0xAE, 2, 4, 0, 0}, {"stmxcsr", F_GRP0F, 0xAE, 3, 4, 0, 0},
    {"xsave", F_GRP0F, 0xAE, 4, 4, 0, 0}, {"xrstor", F_GRP0F, 0xAE, 5, 4, 0, 0}, {"xsaveopt", F_GRP0F, 0xAE, 6, 4, 0, 0},
    {"xsave64", F_GRP0F, 0xAE, 4, 6, 0, 0}, {"xrstor64", F_GRP0F, 0xAE, 5, 6, 0, 0},
    {"clflush", F_GRP0F, 0xAE, 7, 4, 0, 0}, {"prefetchnta", F_GRP0F, 0x18, 0, 4, 0, 0},
    {"prefetcht0", F_GRP0F, 0x18, 1, 4, 0, 0}, {"prefetcht1", F_GRP0F, 0x18, 2, 4, 0, 0},
    {"prefetcht2", F_GRP0F, 0x18, 3, 4, 0, 0}, {"rdrand", F_GRP0F, 0xC7, 6, 1, 0, S},
    {"rdseed", F_GRP0F, 0xC7, 7, 1, 0, S},
    {"in", F_IN, 0, 0, 0, 0, S}, {"out", F_OUT, 0, 0, 0, 0, S},
    // SSE shifts: a = opcode of the xmm form, b = opcode of the imm8 form, c = its /digit
    {"psrlw", F_SSESHIFT, 0xD1, 0x71, 2}, {"psrld", F_SSESHIFT, 0xD2, 0x72, 2}, {"psrlq", F_SSESHIFT, 0xD3, 0x73, 2},
    {"psraw", F_SSESHIFT, 0xE1, 0x71, 4}, {"psrad", F_SSESHIFT, 0xE2, 0x72, 4}, {"psllw", F_SSESHIFT, 0xF1, 0x71, 6},
    {"pslld", F_SSESHIFT, 0xF2, 0x72, 6}, {"psllq", F_SSESHIFT, 0xF3, 0x73, 6}, {"psrldq", F_SSESHIFT, 0, 0x73, 3},
    {"pslldq", F_SSESHIFT, 0, 0x73, 7},
    {"punpckhbw", F_SSE, 0x66, 0x68}, {"punpckhwd", F_SSE, 0x66, 0x69}, {"punpckhdq", F_SSE, 0x66, 0x6A},
    {"packsswb", F_SSE, 0x66, 0x63}, {"packssdw", F_SSE, 0x66, 0x6B}, {"pmulhuw", F_SSE, 0x66, 0xE4},
    {"pmulhw", F_SSE, 0x66, 0xE5}, {"pmaddwd", F_SSE, 0x66, 0xF5}, {"paddusb", F_SSE, 0x66, 0xDC},
    {"paddusw", F_SSE, 0x66, 0xDD}, {"psubusb", F_SSE, 0x66, 0xD8}, {"psubusw", F_SSE, 0x66, 0xD9},
    {"paddsb", F_SSE, 0x66, 0xEC}, {"paddsw", F_SSE, 0x66, 0xED}, {"psubsb", F_SSE, 0x66, 0xE8},
    {"psubsw", F_SSE, 0x66, 0xE9}, {"pavgb", F_SSE, 0x66, 0xE0}, {"pavgw", F_SSE, 0x66, 0xE3},
    {"pminsw", F_SSE, 0x66, 0xEA}, {"pmaxsw", F_SSE, 0x66, 0xEE}, {"psadbw", F_SSE, 0x66, 0xF6},
    {"movddup", F_SSE, 0xF2, 0x12}, {"movshdup", F_SSE, 0xF3, 0x16}, {"movsldup", F_SSE, 0xF3, 0x12},
    {"haddps", F_SSE, 0xF2, 0x7C}, {"haddpd", F_SSE, 0x66, 0x7C}, {"pcmpgtq", F_SSE, 0x66, 0x38, 0x37},
    {"pcmpeqq", F_SSE, 0x66, 0x38, 0x29}, {"pminsd", F_SSE, 0x66, 0x38, 0x39}, {"pmaxsd", F_SSE, 0x66, 0x38, 0x3D},
    {"pminud", F_SSE, 0x66, 0x38, 0x3B}, {"pmaxud", F_SSE, 0x66, 0x38, 0x3F}, {"ptest", F_SSE, 0x66, 0x38, 0x17},
    {"packusdw", F_SSE, 0x66, 0x38, 0x2B}, {"pmovzxbw", F_SSE, 0x66, 0x38, 0x30}, {"pmovsxbw", F_SSE, 0x66, 0x38, 0x20},
    {"pshuflw", F_SSEI, 0xF2, 0x70}, {"pshufhw", F_SSEI, 0xF3, 0x70}, {"pinsrw", F_SSEI, 0x66, 0xC4},
    {"pextrw", F_SSEI, 0x66, 0xC5}, {"cmpsd", F_SSEI, 0xF2, 0xC2}, {"palignr", F_SSEI, 0x66, 0x3A, 0x0F},
    // string instructions: a = opcode for bytes, b = size
    {"movsb", F_STR, 0xA4, 1, 0}, {"movsw", F_STR, 0xA4, 2, 0}, {"movsl", F_STR, 0xA4, 4, 0}, {"movsq", F_STR, 0xA4, 8, 0},
    {"cmpsb", F_STR, 0xA6, 1, 0}, {"cmpsw", F_STR, 0xA6, 2, 0}, {"cmpsl", F_STR, 0xA6, 4, 0}, {"cmpsq", F_STR, 0xA6, 8, 0},
    {"stosb", F_STR, 0xAA, 1, 0}, {"stosw", F_STR, 0xAA, 2, 0}, {"stosl", F_STR, 0xAA, 4, 0}, {"stosq", F_STR, 0xAA, 8, 0},
    {"stosd", F_STR, 0xAA, 4, 0}, {"lodsb", F_STR, 0xAC, 1, 0}, {"lodsw", F_STR, 0xAC, 2, 0}, {"lodsl", F_STR, 0xAC, 4, 0},
    {"lodsd", F_STR, 0xAC, 4, 0}, {"lodsq", F_STR, 0xAC, 8, 0}, {"scasb", F_STR, 0xAE, 1, 0}, {"scasw", F_STR, 0xAE, 2, 0},
    {"scasl", F_STR, 0xAE, 4, 0}, {"scasd", F_STR, 0xAE, 4, 0}, {"scasq", F_STR, 0xAE, 8, 0},
    // SSE: a = mandatory prefix, b = opcode after 0F (c = third byte for 0F 38 / 0F 3A)
    {"movss", F_SSEMOV, 0xF3, 0x10, 0x11}, {"movsd", F_SSEMOV, 0xF2, 0x10, 0x11},
    {"movups", F_SSEMOV, 0, 0x10, 0x11}, {"movupd", F_SSEMOV, 0x66, 0x10, 0x11},
    {"movaps", F_SSEMOV, 0, 0x28, 0x29}, {"movapd", F_SSEMOV, 0x66, 0x28, 0x29},
    {"movdqa", F_SSEMOV, 0x66, 0x6F, 0x7F}, {"movdqu", F_SSEMOV, 0xF3, 0x6F, 0x7F},
    {"movlps", F_SSEMOV, 0, 0x12, 0x13}, {"movhps", F_SSEMOV, 0, 0x16, 0x17},
    {"movlpd", F_SSEMOV, 0x66, 0x12, 0x13}, {"movhpd", F_SSEMOV, 0x66, 0x16, 0x17},
    {"movd", F_MOVD, 0, 0, 0}, {"movq", F_MOVQ, 0, 0, 0},
    {"addss", F_SSE, 0xF3, 0x58}, {"addsd", F_SSE, 0xF2, 0x58}, {"addps", F_SSE, 0, 0x58}, {"addpd", F_SSE, 0x66, 0x58},
    {"subss", F_SSE, 0xF3, 0x5C}, {"subsd", F_SSE, 0xF2, 0x5C}, {"subps", F_SSE, 0, 0x5C}, {"subpd", F_SSE, 0x66, 0x5C},
    {"mulss", F_SSE, 0xF3, 0x59}, {"mulsd", F_SSE, 0xF2, 0x59}, {"mulps", F_SSE, 0, 0x59}, {"mulpd", F_SSE, 0x66, 0x59},
    {"divss", F_SSE, 0xF3, 0x5E}, {"divsd", F_SSE, 0xF2, 0x5E}, {"divps", F_SSE, 0, 0x5E}, {"divpd", F_SSE, 0x66, 0x5E},
    {"minss", F_SSE, 0xF3, 0x5D}, {"minsd", F_SSE, 0xF2, 0x5D}, {"minps", F_SSE, 0, 0x5D}, {"minpd", F_SSE, 0x66, 0x5D},
    {"maxss", F_SSE, 0xF3, 0x5F}, {"maxsd", F_SSE, 0xF2, 0x5F}, {"maxps", F_SSE, 0, 0x5F}, {"maxpd", F_SSE, 0x66, 0x5F},
    {"sqrtss", F_SSE, 0xF3, 0x51}, {"sqrtsd", F_SSE, 0xF2, 0x51}, {"sqrtps", F_SSE, 0, 0x51},
    {"sqrtpd", F_SSE, 0x66, 0x51}, {"rsqrtps", F_SSE, 0, 0x52}, {"rsqrtss", F_SSE, 0xF3, 0x52},
    {"rcpps", F_SSE, 0, 0x53}, {"rcpss", F_SSE, 0xF3, 0x53},
    {"andps", F_SSE, 0, 0x54}, {"andpd", F_SSE, 0x66, 0x54}, {"andnps", F_SSE, 0, 0x55}, {"andnpd", F_SSE, 0x66, 0x55},
    {"orps", F_SSE, 0, 0x56}, {"orpd", F_SSE, 0x66, 0x56}, {"xorps", F_SSE, 0, 0x57}, {"xorpd", F_SSE, 0x66, 0x57},
    {"ucomiss", F_SSE, 0, 0x2E}, {"ucomisd", F_SSE, 0x66, 0x2E}, {"comiss", F_SSE, 0, 0x2F}, {"comisd", F_SSE, 0x66, 0x2F},
    {"cvtss2sd", F_SSE, 0xF3, 0x5A}, {"cvtsd2ss", F_SSE, 0xF2, 0x5A}, {"cvtps2pd", F_SSE, 0, 0x5A},
    {"cvtpd2ps", F_SSE, 0x66, 0x5A}, {"cvtdq2ps", F_SSE, 0, 0x5B}, {"cvtps2dq", F_SSE, 0x66, 0x5B},
    {"cvttps2dq", F_SSE, 0xF3, 0x5B}, {"cvtdq2pd", F_SSE, 0xF3, 0xE6}, {"cvttpd2dq", F_SSE, 0x66, 0xE6},
    {"cvtpd2dq", F_SSE, 0xF2, 0xE6},
    {"unpcklps", F_SSE, 0, 0x14}, {"unpckhps", F_SSE, 0, 0x15}, {"unpcklpd", F_SSE, 0x66, 0x14},
    {"unpckhpd", F_SSE, 0x66, 0x15}, {"movhlps", F_SSE, 0, 0x12}, {"movlhps", F_SSE, 0, 0x16},
    {"movmskps", F_SSE, 0, 0x50}, {"movmskpd", F_SSE, 0x66, 0x50}, {"pmovmskb", F_SSE, 0x66, 0xD7},
    {"pxor", F_SSE, 0x66, 0xEF}, {"por", F_SSE, 0x66, 0xEB}, {"pand", F_SSE, 0x66, 0xDB}, {"pandn", F_SSE, 0x66, 0xDF},
    {"paddb", F_SSE, 0x66, 0xFC}, {"paddw", F_SSE, 0x66, 0xFD}, {"paddd", F_SSE, 0x66, 0xFE}, {"paddq", F_SSE, 0x66, 0xD4},
    {"psubb", F_SSE, 0x66, 0xF8}, {"psubw", F_SSE, 0x66, 0xF9}, {"psubd", F_SSE, 0x66, 0xFA}, {"psubq", F_SSE, 0x66, 0xFB},
    {"pcmpeqb", F_SSE, 0x66, 0x74}, {"pcmpeqw", F_SSE, 0x66, 0x75}, {"pcmpeqd", F_SSE, 0x66, 0x76},
    {"pcmpgtb", F_SSE, 0x66, 0x64}, {"pcmpgtw", F_SSE, 0x66, 0x65}, {"pcmpgtd", F_SSE, 0x66, 0x66},
    {"pmullw", F_SSE, 0x66, 0xD5}, {"pmuludq", F_SSE, 0x66, 0xF4}, {"pminub", F_SSE, 0x66, 0xDA},
    {"pmaxub", F_SSE, 0x66, 0xDE}, {"punpcklbw", F_SSE, 0x66, 0x60}, {"punpcklwd", F_SSE, 0x66, 0x61},
    {"punpckldq", F_SSE, 0x66, 0x62}, {"punpcklqdq", F_SSE, 0x66, 0x6C}, {"punpckhqdq", F_SSE, 0x66, 0x6D},
    {"packuswb", F_SSE, 0x66, 0x67}, {"pshufb", F_SSE, 0x66, 0x38, 0x00}, {"pmulld", F_SSE, 0x66, 0x38, 0x40},
    {"cvtsi2ss", F_CVTSI2, 0xF3, 0x2A}, {"cvtsi2sd", F_CVTSI2, 0xF2, 0x2A},
    {"cvttss2si", F_CVT2SI, 0xF3, 0x2C}, {"cvttsd2si", F_CVT2SI, 0xF2, 0x2C},
    {"cvtss2si", F_CVT2SI, 0xF3, 0x2D}, {"cvtsd2si", F_CVT2SI, 0xF2, 0x2D},
    {"shufps", F_SSEI, 0, 0xC6}, {"shufpd", F_SSEI, 0x66, 0xC6}, {"pshufd", F_SSEI, 0x66, 0x70},
    {"cmpps", F_SSEI, 0, 0xC2}, {"cmppd", F_SSEI, 0x66, 0xC2}, {"cmpss", F_SSEI, 0xF3, 0xC2},
    {"roundss", F_SSEI, 0x66, 0x3A, 0x0A}, {"roundsd", F_SSEI, 0x66, 0x3A, 0x0B},
    {"roundps", F_SSEI, 0x66, 0x3A, 0x08}, {"roundpd", F_SSEI, 0x66, 0x3A, 0x09},
};
#undef S

static const char *const ccs[] = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"};
static const struct { const char *n; int cc; } ccalias[] = {
    {"c", 2}, {"nae", 2}, {"nb", 3}, {"nc", 3}, {"z", 4}, {"nz", 5}, {"na", 6}, {"nbe", 7},
    {"pe", 10}, {"po", 11}, {"nge", 12}, {"nl", 13}, {"ng", 14}, {"nle", 15},
};
static int cc_of(const char *s) {
    for (int i = 0; i < 16; i++)
        if (!strcmp(s, ccs[i])) return i;
    for (size_t i = 0; i < sizeof(ccalias) / sizeof(ccalias[0]); i++)
        if (!strcmp(s, ccalias[i].n)) return ccalias[i].cc;
    return -1;
}

static int sfx_size(char ch) { return ch == 'b' ? 1 : ch == 'w' ? 2 : ch == 'l' ? 4 : ch == 'q' ? 8 : 0; }

// What a mnemonic is: its table entry (or a made-up one for jcc/setcc/cmovcc
// and movsbl-style moves) and the size its suffix gives.
typedef struct {
    Mn m;
    int size;  // from the suffix, 0 for none
    int size2; // movsbl: the source size (b)
} Decoded;

static const Mn *lookup(const char *n) {
    for (size_t i = 0; i < sizeof(mns) / sizeof(mns[0]); i++)
        if (!strcmp(mns[i].name, n)) return &mns[i];
    return NULL;
}

static int decode(const char *n, Decoded *d) {
    memset(d, 0, sizeof(*d));
    const Mn *m = lookup(n);
    if (m) return d->m = *m, 1;
    size_t len = strlen(n);
    char stem[32];
    if (len < 2 || len >= sizeof(stem)) return 0;
    if (n[0] == 'j' && cc_of(n + 1) >= 0) return d->m = (Mn){n, F_JCC, cc_of(n + 1)}, 1;
    if (!strncmp(n, "set", 3) && cc_of(n + 3) >= 0) return d->m = (Mn){n, F_SETCC, cc_of(n + 3)}, 1;
    if (!strncmp(n, "cmov", 4)) {
        if (cc_of(n + 4) >= 0) return d->m = (Mn){n, F_CMOV, cc_of(n + 4)}, 1;
        memcpy(stem, n + 4, len - 4);
        stem[len - 5] = 0;
        if (sfx_size(n[len - 1]) > 1 && cc_of(stem) >= 0)
            return d->m = (Mn){n, F_CMOV, cc_of(stem)}, d->size = sfx_size(n[len - 1]), 1;
    }
    // cmpltsd and friends: cmpsd with a predicate
    if (!strncmp(n, "cmp", 3) && len > 5) {
        static const char *const preds[] = {"eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"};
        const char *t = n + len - 2;
        int mand = !strcmp(t, "ss") ? 0xF3 : !strcmp(t, "sd") ? 0xF2 : !strcmp(t, "ps") ? 0 : !strcmp(t, "pd") ? 0x66 : -1;
        for (int i = 0; i < 8 && mand >= 0; i++)
            if (strlen(preds[i]) == len - 5 && !strncmp(n + 3, preds[i], len - 5))
                return d->m = (Mn){n, F_SSECMP, mand, 0, i}, 1;
    }
    // movsbl, movzwq, movslq (AT&T movsx/movzx/movsxd)
    if (len == 6 && (!strncmp(n, "movs", 4) || !strncmp(n, "movz", 4)) && sfx_size(n[4]) && sfx_size(n[5])) {
        int from = sfx_size(n[4]), to = sfx_size(n[5]);
        if (from >= to) return 0;
        if (from == 4) {
            if (n[3] != 's') return 0;
            return d->m = (Mn){n, F_MOVSXD}, d->size = to, d->size2 = from, 1;
        }
        return d->m = (Mn){n, F_MOVX, n[3] == 's'}, d->size = to, d->size2 = from, 1;
    }
    // cvtsi2sdl / cvtsi2sdq, cvttsd2siq
    memcpy(stem, n, len - 1);
    stem[len - 1] = 0;
    m = lookup(stem);
    if (m && (m->suffix || m->fam == F_CVTSI2 || m->fam == F_CVT2SI || m->fam == F_MOVX) && sfx_size(n[len - 1]))
        return d->m = *m, d->size = sfx_size(n[len - 1]), 1;
    return 0;
}

// The operand size: the suffix, else the first general register, else a
// memory operand's size (Intel "dword ptr").
static int infer_size(Insn *in, int sfx) {
    if (sfx) return sfx;
    for (int i = 0; i < in->nop; i++)
        if (is_gpr(&in->op[i])) return in->op[i].size;
    for (int i = 0; i < in->nop; i++)
        if (in->op[i].kind == OP_MEM && in->op[i].size) return in->op[i].size;
    return 0;
}

static int nops_ok(Ctx *c, int lo, int hi) {
    if (c->in->nop < lo || c->in->nop > hi) {
        if (lo == hi) as_error(c->a, "%s takes %d operand%s", c->in->mnem, lo, lo == 1 ? "" : "s");
        else as_error(c->a, "%s takes %d to %d operands", c->in->mnem, lo, hi);
        return 0;
    }
    return 1;
}

static int bad(Ctx *c) {
    as_error(c->a, "bad operands for %s", c->in->mnem);
    return -1;
}

static int need_size(Ctx *c, int sz) {
    if (sz) return 1;
    as_error(c->a, "can't tell the operand size of %s: add a suffix (b, w, l, q)%s", c->in->mnem,
             as_intel(c->a) ? " or \"byte/word/dword/qword ptr\"" : "");
    return 0;
}

// The size of general registers must agree with the operation size.
static int check_regs(Ctx *c, int sz, int first, int last) {
    for (int i = first; i <= last && i < c->in->nop; i++)
        if (is_gpr(&c->in->op[i]) && c->in->op[i].size != sz) {
            as_error(c->a, "register size does not match %s", c->in->mnem);
            return 0;
        }
    return 1;
}

static int imm_kind(int sz) { return sz == 8 ? FIX_ABS_S : FIX_ABS_U; }
static int imm_size(int sz) { return sz == 8 ? 4 : sz; }

// A constant immediate cut to the operation size and sign-extended again:
// what the CPU sees, used to pick the short imm8 forms.
static int imm_fits8(Ctx *c, Op *o, int sz) {
    if (!as_expr_is_const(c->a, o->e)) return 0;
    Val v = as_eval(c->a, o->e);
    if (v.sym || v.minus) return 0;
    int64_t x = v.off;
    if (sz == 2) x = (int16_t)x;
    else if (sz == 4) x = (int32_t)x;
    return fits8(x);
}

// The short imm8 form: the value cut to the operation size, as a byte.
static void imm8_form(Ctx *c, struct form *f, Op *o, int sz) {
    int64_t x = as_eval(c->a, o->e).off;
    if (sz == 2) x = (int16_t)x;
    else if (sz == 4) x = (int32_t)x;
    f->imm = 1, f->immop = NULL, f->immval = x, f->immkind = FIX_ABS_S;
}

static int enc_sse_rm(Ctx *c, int mand, int op, int op3, Op *reg, Op *rm, int size) {
    struct form f = F();
    f.mand = mand;
    f.size = size;
    if (op == 0x38 || op == 0x3A) opc3(&f, 0x0F, op, op3);
    else opc2(&f, 0x0F, op);
    f.regf = reg->num, f.regop = reg, f.rm = rm;
    return emit(c, &f);
}

// --- x87 ---

// Memory forms: opcode << 8 | /digit for each operand type, 0 for none.
typedef struct {
    const char *name;
    int m32, m64, m80; // float, double, long double (s, l, t suffixes)
} X87Mem;
static const X87Mem x87f[] = {
    {"fld", 0xD900, 0xDD00, 0xDB05}, {"fst", 0xD902, 0xDD02, 0}, {"fstp", 0xD903, 0xDD03, 0xDB07},
    {"fadd", 0xD800, 0xDC00, 0}, {"fmul", 0xD801, 0xDC01, 0}, {"fcom", 0xD802, 0xDC02, 0},
    {"fcomp", 0xD803, 0xDC03, 0}, {"fsub", 0xD804, 0xDC04, 0}, {"fsubr", 0xD805, 0xDC05, 0},
    {"fdiv", 0xD806, 0xDC06, 0}, {"fdivr", 0xD807, 0xDC07, 0},
};
static const X87Mem x87i[] = { // integers: 16 (s), 32 (l), 64 (ll, q) bits
    {"fild", 0xDF00, 0xDB00, 0xDF05}, {"fist", 0xDF02, 0xDB02, 0}, {"fistp", 0xDF03, 0xDB03, 0xDF07},
    {"fisttp", 0xDF01, 0xDB01, 0xDD01}, {"fiadd", 0xDE00, 0xDA00, 0}, {"fimul", 0xDE01, 0xDA01, 0},
    {"ficom", 0xDE02, 0xDA02, 0}, {"ficomp", 0xDE03, 0xDA03, 0}, {"fisub", 0xDE04, 0xDA04, 0},
    {"fisubr", 0xDE05, 0xDA05, 0}, {"fidiv", 0xDE06, 0xDA06, 0}, {"fidivr", 0xDE07, 0xDA07, 0},
};
static const struct { const char *name; int code; } x87m16[] = { // memory of no particular type
    {"fldcw", 0xD905}, {"fnstcw", 0xD907}, {"fstcw", 0x9BD907}, {"fnstsw", 0xDD07}, {"fstsw", 0x9BDD07},
    {"fldenv", 0xD904}, {"fnstenv", 0xD906}, {"fstenv", 0x9BD906}, {"frstor", 0xDD04}, {"fnsave", 0xDD06},
    {"fsave", 0x9BDD06}, {"fbld", 0xDF04}, {"fbstp", 0xDF06},
};
static const struct { const char *name; int code; } x87z[] = { // no operands
    {"fchs", 0xD9E0}, {"fabs", 0xD9E1}, {"ftst", 0xD9E4}, {"fxam", 0xD9E5}, {"fld1", 0xD9E8}, {"fldl2t", 0xD9E9},
    {"fldl2e", 0xD9EA}, {"fldpi", 0xD9EB}, {"fldlg2", 0xD9EC}, {"fldln2", 0xD9ED}, {"fldz", 0xD9EE},
    {"f2xm1", 0xD9F0}, {"fyl2x", 0xD9F1}, {"fptan", 0xD9F2}, {"fpatan", 0xD9F3}, {"fxtract", 0xD9F4},
    {"fprem1", 0xD9F5}, {"fdecstp", 0xD9F6}, {"fincstp", 0xD9F7}, {"fprem", 0xD9F8}, {"fyl2xp1", 0xD9F9},
    {"fsqrt", 0xD9FA}, {"fsincos", 0xD9FB}, {"frndint", 0xD9FC}, {"fscale", 0xD9FD}, {"fsin", 0xD9FE},
    {"fcos", 0xD9FF}, {"fnop", 0xD9D0}, {"fninit", 0xDBE3}, {"finit", 0x9BDBE3}, {"fnclex", 0xDBE2},
    {"fclex", 0x9BDBE2}, {"fucompp", 0xDAE9}, {"fcompp", 0xDED9},
};
// Register forms on %st(i): the opcode with i added to the last byte; def: the
// register when none is given (-1: one is needed)
static const struct { const char *name; int code, def; } x87r[] = {
    {"fld", 0xD9C0, -1}, {"fst", 0xDDD0, -1}, {"fstp", 0xDDD8, -1}, {"fxch", 0xD9C8, 1}, {"fucom", 0xDDE0, 1},
    {"fucomp", 0xDDE8, 1}, {"fcom", 0xD8D0, 1}, {"fcomp", 0xD8D8, 1}, {"fucomi", 0xDBE8, -1},
    {"fucompi", 0xDFE8, -1}, {"fcompi", 0xDFF0, -1},
    {"fucomip", 0xDFE8, -1}, {"fcomi", 0xDBF0, -1}, {"fcomip", 0xDFF0, -1}, {"ffree", 0xDDC0, -1},
    {"fcmovb", 0xDAC0, -1}, {"fcmove", 0xDAC8, -1}, {"fcmovbe", 0xDAD0, -1}, {"fcmovu", 0xDAD8, -1},
    {"fcmovnb", 0xDBC0, -1}, {"fcmovne", 0xDBC8, -1}, {"fcmovnbe", 0xDBD0, -1}, {"fcmovnu", 0xDBD8, -1},
};
// Arithmetic on registers: /digit of each (add 0, mul 1, sub 4, subr 5, div 6, divr 7)
static const struct { const char *name; int op; } x87a[] = {
    {"fadd", 0}, {"fmul", 1}, {"fsub", 4}, {"fsubr", 5}, {"fdiv", 6}, {"fdivr", 7}};

static int x87_bytes(Ctx *c, int code) {
    for (int i = 0; i < c->in->npfx; i++) put(c, c->in->pfx[i]);
    if (code > 0xFFFF) put(c, (uint8_t)(code >> 16));
    put(c, (uint8_t)(code >> 8));
    put(c, (uint8_t)code);
    return 0;
}

static int x87_mem(Ctx *c, int code, Op *m) {
    struct form f = F();
    if (code > 0xFFFF) put(c, (uint8_t)(code >> 16));
    opc1(&f, (code >> 8) & 0xFF), f.regf = code & 7, f.rm = m;
    return emit(c, &f);
}

static int is_st(const Op *o) { return o->kind == OP_REG && o->cls == RCST; }

// Encodes an x87 instruction; returns 0 if the mnemonic isn't one.
static int x87(Ctx *c, int *rc) {
    Insn *in = c->in;
    const char *n = in->mnem;
    size_t len = strlen(n);
    Op *o0 = &in->op[0], *o1 = &in->op[1];
    *rc = 0;
    for (size_t i = 0; i < sizeof(x87z) / sizeof(x87z[0]); i++)
        if (!strcmp(n, x87z[i].name)) {
            if (in->nop) return *rc = bad(c), 1;
            return *rc = x87_bytes(c, x87z[i].code), 1;
        }
    if ((!strcmp(n, "fnstsw") || !strcmp(n, "fstsw")) && in->nop == 1 && is_gpr(o0) && o0->size == 2 && o0->num == 0)
        return *rc = x87_bytes(c, n[1] == 'n' ? 0xDFE0 : 0x9BDFE0), 1;
    for (size_t i = 0; i < sizeof(x87m16) / sizeof(x87m16[0]); i++) {
        size_t l = strlen(x87m16[i].name);
        if (!strncmp(n, x87m16[i].name, l) && (n[l] == 0 || (n[l + 1] == 0 && sfx_size(n[l])))) {
            if (in->nop != 1 || o0->kind != OP_MEM) return *rc = bad(c), 1;
            return *rc = x87_mem(c, x87m16[i].code, o0), 1;
        }
    }
    // register forms: fld %st(1), fxch, fucomip %st(1), %st
    for (size_t i = 0; i < sizeof(x87r) / sizeof(x87r[0]); i++)
        if (!strcmp(n, x87r[i].name) && (in->nop == 0 || is_st(o0) || (in->nop == 2 && is_st(o1)))) {
            int r = x87r[i].def;
            if (in->nop >= 1) r = in->nop == 2 && o0->num == 0 && is_st(o1) ? o1->num : o0->num; // Intel order: st, st(i)
            if (in->nop == 2 && !(is_st(o0) && is_st(o1))) return *rc = bad(c), 1;
            if (r < 0) return *rc = bad(c), 1;
            return *rc = x87_bytes(c, x87r[i].code + r), 1;
        }
    // arithmetic: fadd %st(1), %st / fadd %st, %st(1) / faddp [%st, %st(1)]
    for (size_t i = 0; i < sizeof(x87a) / sizeof(x87a[0]); i++) {
        size_t l = strlen(x87a[i].name);
        if (strncmp(n, x87a[i].name, l) || (n[l] && strcmp(n + l, "p"))) continue;
        if (in->nop > 0 && !is_st(o0)) break; // a memory form
        int pop = n[l] == 'p', op = x87a[i].op;
        int dst = 1, src = 0; // st(dst) op= st(src)
        if (in->nop == 2) {
            if (!is_st(o0) || !is_st(o1)) return *rc = bad(c), 1;
            dst = o0->num, src = o1->num;
        } else if (in->nop == 1)
            dst = o0->num, src = 0;
        else if (!pop)
            return *rc = bad(c), 1;
        if (dst == 0 && !pop) return *rc = x87_bytes(c, 0xD8C0 | op << 3 | src), 1; // st(0) op= st(i)
        if (src != 0) return *rc = bad(c), 1;
        // st(i) op= st(0); in AT&T syntax GNU as swaps sub/subr and div/divr here (an old UnixWare quirk)
        if (!as_intel(c->a) && op >= 4) op ^= 1;
        static const int rev[8] = {0, 1, 2, 3, 5, 4, 7, 6}; // the DC/DE opcode map swaps them too
        return *rc = x87_bytes(c, (pop ? 0xDEC0 : 0xDCC0) | rev[op] << 3 | dst), 1;
    }
    // memory forms with a size suffix (flds, fldl, fldt, fildll) or an Intel "dword ptr"
    for (int ints = 0; ints < 2; ints++) {
        const X87Mem *t = ints ? x87i : x87f;
        int nt = ints ? (int)(sizeof(x87i) / sizeof(x87i[0])) : (int)(sizeof(x87f) / sizeof(x87f[0]));
        for (int i = 0; i < nt; i++) {
            size_t l = strlen(t[i].name);
            if (strncmp(n, t[i].name, l)) continue;
            const char *sfx = n + l;
            int size = 0; // operand size in bytes
            if (!*sfx) size = in->nop == 1 && o0->kind == OP_MEM ? o0->size : 0;
            else if (!strcmp(sfx, "s")) size = ints ? 2 : 4;
            else if (!strcmp(sfx, "l")) size = ints ? 4 : 8;
            else if (!strcmp(sfx, "t") && !ints) size = 10;
            else if ((!strcmp(sfx, "ll") || !strcmp(sfx, "q")) && ints) size = 8;
            else continue;
            if (len != l + strlen(sfx)) continue;
            if (in->nop != 1 || o0->kind != OP_MEM) return *rc = bad(c), 1;
            int code = 0;
            if (ints) code = size == 2 ? t[i].m32 : size == 4 ? t[i].m64 : size == 8 ? t[i].m80 : 0;
            else code = size == 4 ? t[i].m32 : size == 8 ? t[i].m64 : size == 10 ? t[i].m80 : 0;
            if (!code) {
                if (!size) as_error(c->a, "can't tell the operand size of %s: add a suffix (s, l, t)", n);
                else as_error(c->a, "bad operand size for %s", n);
                return *rc = -1, 1;
            }
            return *rc = x87_mem(c, code, o0), 1;
        }
    }
    return 0;
}

static int encode(Ctx *c) {
    Insn *in = c->in;
    Op *o0 = &in->op[0], *o1 = &in->op[1];
    Decoded d;
    if (!in->mnem[0]) { // a prefix alone
        for (int i = 0; i < in->npfx; i++) put(c, in->pfx[i]);
        return 0;
    }
    int rc;
    if (in->mnem[0] == 'f' && x87(c, &rc)) return rc;
    if (!decode(in->mnem, &d)) return as_error(c->a, "unknown instruction %s", in->mnem), -1;
    const Mn *m = &d.m;
    int sz = infer_size(in, d.size);
    struct form f = F();
    switch (m->fam) {
    case F_ALU:
        if (!nops_ok(c, 2, 2) || !need_size(c, sz) || !check_regs(c, sz, 0, 1)) return -1;
        f.size = sz;
        if (o1->kind == OP_IMM && is_rm(o0)) {
            f.immop = o1, f.immkind = imm_kind(sz);
            if (sz == 1 && is_gpr(o0) && o0->num == 0) {
                opc1(&f, 0x04 + 8 * m->a), f.imm = 1;
            } else if (sz == 1) {
                opc1(&f, 0x80), f.regf = m->a, f.rm = o0, f.imm = 1;
            } else if (imm_fits8(c, o1, sz)) {
                opc1(&f, 0x83), f.regf = m->a, f.rm = o0, imm8_form(c, &f, o1, sz);
            } else if (is_gpr(o0) && o0->num == 0) {
                opc1(&f, 0x05 + 8 * m->a), f.imm = imm_size(sz);
            } else {
                opc1(&f, 0x81), f.regf = m->a, f.rm = o0, f.imm = imm_size(sz);
            }
        } else if (is_gpr(o1) && is_rm(o0)) {
            opc1(&f, 8 * m->a + (sz == 1 ? 0 : 1)), f.regf = o1->num, f.regop = o1, f.rm = o0;
        } else if (o1->kind == OP_MEM && is_gpr(o0)) {
            opc1(&f, 8 * m->a + (sz == 1 ? 2 : 3)), f.regf = o0->num, f.regop = o0, f.rm = o1;
        } else
            return bad(c);
        return emit(c, &f);

    case F_MOVABS:
        if (!nops_ok(c, 2, 2)) return -1;
        if (is_gpr(o0) && o1->kind == OP_IMM) {
            if (!sz) sz = 8;
            f.size = sz, f.plus = o0, opc1(&f, sz == 1 ? 0xB0 : 0xB8), f.imm = sz, f.immop = o1, f.immkind = FIX_ABS;
            return emit(c, &f);
        }
        if (is_gpr(o0) && o0->num == 0 && o1->kind == OP_MEM && o1->base < 0 && o1->index < 0) {
            f.size = sz, opc1(&f, sz == 1 ? 0xA0 : 0xA1), f.imm = 8, f.immop = o1, f.immkind = FIX_ABS;
            if (o1->seg >= 0) put(c, segpfx[o1->seg]);
            return emit(c, &f);
        }
        if (is_gpr(o1) && o1->num == 0 && o0->kind == OP_MEM && o0->base < 0 && o0->index < 0) {
            f.size = sz, opc1(&f, sz == 1 ? 0xA2 : 0xA3), f.imm = 8, f.immop = o0, f.immkind = FIX_ABS;
            if (o0->seg >= 0) put(c, segpfx[o0->seg]);
            return emit(c, &f);
        }
        return bad(c);

    case F_MOV:
    mov:
        if (!nops_ok(c, 2, 2)) return -1;
        if (is_xmm(o0) || is_xmm(o1)) goto movdq;
        if (o0->kind == OP_REG && (o0->cls == RCCR || o0->cls == RCDR) && is_gpr(o1) && o1->size == 8) {
            f.d64 = 1, opc2(&f, 0x0F, o0->cls == RCCR ? 0x22 : 0x23), f.regf = o0->num, f.rm = o1;
            return emit(c, &f);
        }
        if (o1->kind == OP_REG && (o1->cls == RCCR || o1->cls == RCDR) && is_gpr(o0) && o0->size == 8) {
            f.d64 = 1, opc2(&f, 0x0F, o1->cls == RCCR ? 0x20 : 0x21), f.regf = o1->num, f.rm = o0;
            return emit(c, &f);
        }
        if (o1->kind == OP_REG && o1->cls == RCSEG && is_rm(o0)) { // mov %ds, %eax
            f.size = is_gpr(o0) ? (o0->size == 8 ? 8 : o0->size == 2 ? 2 : 0) : 0;
            opc1(&f, 0x8C), f.regf = o1->num, f.rm = o0;
            return emit(c, &f);
        }
        if (o0->kind == OP_REG && o0->cls == RCSEG && is_rm(o1)) { // mov %eax, %ds
            f.size = is_gpr(o1) && o1->size == 8 ? 8 : 0;
            opc1(&f, 0x8E), f.regf = o0->num, f.rm = o1;
            return emit(c, &f);
        }
        if (!need_size(c, sz) || !check_regs(c, sz, 0, 1)) return -1;
        f.size = sz;
        if (o1->kind == OP_IMM && is_gpr(o0)) {
            if (sz == 8) {
                Val v = as_eval(c->a, o1->e);
                if (!v.sym && !v.minus && (v.off < INT32_MIN || v.off > INT32_MAX)) {
                    f.plus = o0, opc1(&f, 0xB8), f.imm = 8, f.immop = o1, f.immkind = FIX_ABS;
                } else {
                    opc1(&f, 0xC7), f.regf = 0, f.rm = o0, f.imm = 4, f.immop = o1, f.immkind = FIX_ABS_S;
                }
            } else {
                f.plus = o0, opc1(&f, sz == 1 ? 0xB0 : 0xB8), f.imm = sz, f.immop = o1, f.immkind = FIX_ABS_U;
            }
        } else if (o1->kind == OP_IMM && o0->kind == OP_MEM) {
            opc1(&f, sz == 1 ? 0xC6 : 0xC7), f.regf = 0, f.rm = o0, f.imm = imm_size(sz), f.immop = o1;
            f.immkind = imm_kind(sz);
        } else if (is_gpr(o1) && is_rm(o0)) {
            opc1(&f, sz == 1 ? 0x88 : 0x89), f.regf = o1->num, f.regop = o1, f.rm = o0;
        } else if (o1->kind == OP_MEM && is_gpr(o0)) {
            opc1(&f, sz == 1 ? 0x8A : 0x8B), f.regf = o0->num, f.regop = o0, f.rm = o1;
        } else
            return bad(c);
        return emit(c, &f);

    case F_LEA:
        if (!nops_ok(c, 2, 2) || !is_gpr(o0) || o1->kind != OP_MEM || sz < 2) return bad(c);
        f.size = sz, opc1(&f, 0x8D), f.regf = o0->num, f.regop = o0, f.rm = o1;
        return emit(c, &f);

    case F_TEST:
        if (!nops_ok(c, 2, 2) || !need_size(c, sz) || !check_regs(c, sz, 0, 1)) return -1;
        f.size = sz;
        if (o1->kind == OP_IMM && is_rm(o0)) {
            f.imm = imm_size(sz), f.immop = o1, f.immkind = imm_kind(sz);
            if (is_gpr(o0) && o0->num == 0) opc1(&f, sz == 1 ? 0xA8 : 0xA9);
            else opc1(&f, sz == 1 ? 0xF6 : 0xF7), f.regf = 0, f.rm = o0;
        } else if (is_gpr(o1) && is_rm(o0)) {
            opc1(&f, sz == 1 ? 0x84 : 0x85), f.regf = o1->num, f.regop = o1, f.rm = o0;
        } else if (o1->kind == OP_MEM && is_gpr(o0)) {
            opc1(&f, sz == 1 ? 0x84 : 0x85), f.regf = o0->num, f.regop = o0, f.rm = o1;
        } else
            return bad(c);
        return emit(c, &f);

    case F_INCDEC:
    case F_GRP3:
        if (!nops_ok(c, 1, 1) || !need_size(c, sz) || !is_rm(o0) || !check_regs(c, sz, 0, 0)) return -1;
        f.size = sz, f.regf = m->a, f.rm = o0;
        opc1(&f, m->fam == F_INCDEC ? (sz == 1 ? 0xFE : 0xFF) : (sz == 1 ? 0xF6 : 0xF7));
        return emit(c, &f);

    case F_IMUL:
        if (!nops_ok(c, 1, 3) || !need_size(c, sz)) return -1;
        f.size = sz;
        if (in->nop == 1) {
            if (!is_rm(o0)) return bad(c);
            opc1(&f, sz == 1 ? 0xF6 : 0xF7), f.regf = 5, f.rm = o0;
            return emit(c, &f);
        }
        if (!is_gpr(o0) || sz == 1 || !check_regs(c, sz, 0, 1)) return bad(c);
        {
            Op *src = o1, *imm = NULL;
            if (in->nop == 2 && o1->kind == OP_IMM) src = o0, imm = o1;
            else if (in->nop == 3) imm = &in->op[2];
            if (!is_rm(src) || (imm && imm->kind != OP_IMM)) return bad(c);
            f.regf = o0->num, f.regop = o0, f.rm = src;
            if (!imm) opc2(&f, 0x0F, 0xAF);
            else if (imm_fits8(c, imm, sz)) opc1(&f, 0x6B), imm8_form(c, &f, imm, sz);
            else opc1(&f, 0x69), f.imm = imm_size(sz), f.immop = imm, f.immkind = imm_kind(sz);
        }
        return emit(c, &f);

    case F_SHIFT:
        if (!nops_ok(c, 1, 2) || !need_size(c, sz) || !is_rm(o0) || !check_regs(c, sz, 0, 0)) return -1;
        f.size = sz, f.regf = m->a, f.rm = o0;
        if (in->nop == 1) {
            opc1(&f, sz == 1 ? 0xD0 : 0xD1);
        } else if (o1->kind == OP_REG && o1->cls == RC8 && o1->num == 1) {
            opc1(&f, sz == 1 ? 0xD2 : 0xD3);
        } else if (o1->kind == OP_IMM) {
            Val v = as_eval(c->a, o1->e);
            if (!v.sym && !v.minus && v.off == 1) opc1(&f, sz == 1 ? 0xD0 : 0xD1);
            else opc1(&f, sz == 1 ? 0xC0 : 0xC1), f.imm = 1, f.immop = o1, f.immkind = FIX_ABS_U;
        } else
            return bad(c);
        return emit(c, &f);

    case F_SHLD: // shld $n/%cl, src, dst (Intel: dst, src, count)
        if (!nops_ok(c, 3, 3) || !need_size(c, sz) || !is_rm(o0) || !is_gpr(o1)) return bad(c);
        f.size = sz, f.regf = o1->num, f.regop = o1, f.rm = o0;
        if (in->op[2].kind == OP_IMM) opc2(&f, 0x0F, m->a), f.imm = 1, f.immop = &in->op[2], f.immkind = FIX_ABS_U;
        else if (in->op[2].kind == OP_REG && in->op[2].cls == RC8 && in->op[2].num == 1) opc2(&f, 0x0F, m->a + 1);
        else return bad(c);
        return emit(c, &f);

    case F_PUSH:
    case F_POP:
        if (!nops_ok(c, 1, 1)) return -1;
        if (o0->kind == OP_REG && o0->cls == RCSEG) {
            if (o0->num == 4) opc2(&f, 0x0F, m->fam == F_PUSH ? 0xA0 : 0xA1);
            else if (o0->num == 5) opc2(&f, 0x0F, m->fam == F_PUSH ? 0xA8 : 0xA9);
            else return bad(c);
            return emit(c, &f);
        }
        if (o0->kind == OP_IMM && m->fam == F_PUSH) {
            if (sz == 2) f.size = 2, opc1(&f, 0x68), f.imm = 2;
            else if (imm_fits8(c, o0, 8)) opc1(&f, 0x6A), f.imm = 1;
            else opc1(&f, 0x68), f.imm = 4;
            f.immop = o0, f.immkind = FIX_ABS_S;
            return emit(c, &f);
        }
        if (!sz) sz = 8;
        if (sz != 8 && sz != 2) return bad(c);
        f.size = sz, f.d64 = 1;
        if (is_gpr(o0)) f.plus = o0, opc1(&f, m->fam == F_PUSH ? 0x50 : 0x58);
        else if (o0->kind == OP_MEM) f.rm = o0, opc1(&f, m->fam == F_PUSH ? 0xFF : 0x8F), f.regf = m->fam == F_PUSH ? 6 : 0;
        else return bad(c);
        return emit(c, &f);

    case F_CALL:
    case F_JMP:
        if (!nops_ok(c, 1, 1)) return -1;
        if (is_target(o0)) {
            f.relop = o0;
            if (m->fam == F_CALL) opc1(&f, 0xE8), f.rel = 4;
            else if (c->o->relaxable) opc1(&f, 0xE9), f.rel = 4;
            else opc1(&f, 0xEB), f.rel = 1;
            return emit(c, &f);
        }
        if (o0->kind == OP_REG && o0->cls != RC64) return bad(c);
        if (!is_rm(o0)) return bad(c);
        f.d64 = 1, opc1(&f, 0xFF), f.regf = m->fam == F_CALL ? 2 : 4, f.rm = o0;
        return emit(c, &f);

    case F_JCC:
        if (!nops_ok(c, 1, 1) || !is_target(o0)) return bad(c);
        f.relop = o0;
        if (c->o->relaxable) opc2(&f, 0x0F, 0x80 + m->a), f.rel = 4;
        else opc1(&f, 0x70 + m->a), f.rel = 1;
        return emit(c, &f);

    case F_SETCC:
        if (!nops_ok(c, 1, 1) || !is_rm(o0) || (is_gpr(o0) && o0->size != 1)) return bad(c);
        opc2(&f, 0x0F, 0x90 + m->a), f.regf = 0, f.rm = o0;
        return emit(c, &f);

    case F_CMOV:
        if (!nops_ok(c, 2, 2) || !is_gpr(o0) || !is_rm(o1) || sz < 2 || !check_regs(c, sz, 0, 1)) return bad(c);
        f.size = sz, opc2(&f, 0x0F, 0x40 + m->a), f.regf = o0->num, f.regop = o0, f.rm = o1;
        return emit(c, &f);

    case F_MOVX:
    case F_MOVSXD: {
        if (!nops_ok(c, 2, 2) || !is_gpr(o0) || !is_rm(o1)) return bad(c);
        int to = d.size ? d.size : o0->size, from = d.size2;
        if (!from) from = is_gpr(o1) ? o1->size : o1->size;
        if (m->fam == F_MOVX && !d.size2 && d.size) from = d.size, to = o0->size; // movzbl-less "movzxb"
        if (!from) return need_size(c, 0), -1;
        if (o0->size != to || (is_gpr(o1) && o1->size != from) || from >= to) return bad(c);
        f.size = to, f.regf = o0->num, f.regop = o0, f.rm = o1;
        if (m->fam == F_MOVSXD || from == 4) {
            if (m->fam == F_MOVX && !m->a) return bad(c);
            opc1(&f, 0x63);
        } else
            opc2(&f, 0x0F, (m->a ? 0xBE : 0xB6) + (from == 2));
        return emit(c, &f);
    }

    case F_XCHG:
        if (!nops_ok(c, 2, 2) || !need_size(c, sz) || !check_regs(c, sz, 0, 1)) return -1;
        f.size = sz;
        if (is_gpr(o0) && is_gpr(o1) && sz > 1 && (o0->num == 0 || o1->num == 0) && !(sz == 4 && o0->num == 0 && o1->num == 0)) {
            f.plus = o0->num == 0 ? o1 : o0, opc1(&f, 0x90);
        } else if (is_gpr(o1) && is_rm(o0)) {
            opc1(&f, sz == 1 ? 0x86 : 0x87), f.regf = o1->num, f.regop = o1, f.rm = o0;
        } else if (is_gpr(o0) && o1->kind == OP_MEM) {
            opc1(&f, sz == 1 ? 0x86 : 0x87), f.regf = o0->num, f.regop = o0, f.rm = o1;
        } else
            return bad(c);
        return emit(c, &f);

    case F_BT:
        if (!nops_ok(c, 2, 2) || !need_size(c, sz) || !is_rm(o0) || sz == 1) return bad(c);
        f.size = sz, f.rm = o0;
        if (is_gpr(o1)) opc2(&f, 0x0F, m->b), f.regf = o1->num, f.regop = o1;
        else if (o1->kind == OP_IMM) opc2(&f, 0x0F, 0xBA), f.regf = m->a, f.imm = 1, f.immop = o1, f.immkind = FIX_ABS_U;
        else return bad(c);
        return emit(c, &f);

    case F_RM0F:
        if (!nops_ok(c, 2, 2) || !is_gpr(o0) || !is_rm(o1) || sz < 2 || !check_regs(c, sz, 0, 1)) return bad(c);
        f.size = sz, f.mand = m->b, opc2(&f, 0x0F, m->a), f.regf = o0->num, f.regop = o0, f.rm = o1;
        return emit(c, &f);

    case F_BSWAP:
        if (!nops_ok(c, 1, 1) || !is_gpr(o0) || o0->size < 4) return bad(c);
        f.size = o0->size, f.plus = o0, opc2(&f, 0x0F, 0xC8);
        return emit(c, &f);

    case F_XADD:
        if (!nops_ok(c, 2, 2) || !need_size(c, sz) || !is_rm(o0) || !is_gpr(o1) || !check_regs(c, sz, 0, 1)) return bad(c);
        f.size = sz, opc2(&f, 0x0F, m->a + (sz != 1)), f.regf = o1->num, f.regop = o1, f.rm = o0;
        return emit(c, &f);

    case F_RET:
        if (!nops_ok(c, 0, 1)) return -1;
        if (in->nop == 0) opc1(&f, 0xC3);
        else if (o0->kind == OP_IMM) opc1(&f, 0xC2), f.imm = 2, f.immop = o0, f.immkind = FIX_ABS_U;
        else return bad(c);
        return emit(c, &f);

    case F_INT:
        if (!nops_ok(c, 1, 1) || o0->kind != OP_IMM) return bad(c);
        opc1(&f, 0xCD), f.imm = 1, f.immop = o0, f.immkind = FIX_ABS_U;
        return emit(c, &f);

    case F_NOP:
        if (!nops_ok(c, 0, 1)) return -1;
        if (in->nop == 0) {
            opc1(&f, 0x90);
            return emit(c, &f);
        }
        if (!is_rm(o0) || !need_size(c, sz) || sz == 1) return bad(c);
        f.size = sz, opc2(&f, 0x0F, 0x1F), f.regf = 0, f.rm = o0;
        return emit(c, &f);

    case F_FIXED:
        if (!nops_ok(c, 0, 0)) return -1;
        for (int i = 0; i < in->npfx; i++) put(c, in->pfx[i]);
        for (const char *p = m->bytes; *p; p++) put(c, (uint8_t)*p);
        return 0;

    case F_STR:
        // the operands, if given ("movsb (%rsi), (%rdi)"), are always the same
        f.size = m->b == 1 ? 0 : m->b;
        opc1(&f, m->a + (m->b != 1));
        return emit(c, &f);

    case F_PFX:
        for (int i = 0; i < in->npfx; i++) put(c, in->pfx[i]);
        put(c, (uint8_t)m->a);
        return 0;

    case F_SSESHIFT:
        if (!nops_ok(c, 2, 2) || !is_xmm(o0)) return bad(c);
        if (o1->kind == OP_IMM) {
            f.mand = 0x66, opc2(&f, 0x0F, m->b), f.regf = m->c, f.rm = o0;
            f.imm = 1, f.immop = o1, f.immkind = FIX_ABS_U;
            return emit(c, &f);
        }
        if (!m->a || !is_rm(o1)) return bad(c);
        return enc_sse_rm(c, 0x66, m->a, 0, o0, o1, 0);

    case F_SSECMP: // cmpltsd %xmm1, %xmm0: cmpsd with the predicate built in
        if (!nops_ok(c, 2, 2) || !is_xmm(o0) || !is_rm(o1)) return bad(c);
        f.mand = m->a, opc2(&f, 0x0F, 0xC2), f.regf = o0->num, f.regop = o0, f.rm = o1;
        f.imm = 1, f.immval = m->c, f.immkind = FIX_ABS_U;
        return emit(c, &f);

    case F_IN:
    case F_OUT: { // in $port/%dx, %al/%ax/%eax; out %al/%ax/%eax, $port/%dx
        if (!nops_ok(c, 1, 2)) return -1;
        Op *acc = m->fam == F_IN ? o0 : (in->nop == 2 ? o1 : o0), *port = m->fam == F_IN ? (in->nop == 2 ? o1 : NULL) : (in->nop == 2 ? o0 : NULL);
        int asz = d.size ? d.size : is_gpr(acc) ? acc->size : 0;
        if (in->nop == 1) port = acc, acc = NULL;
        if (!asz || (acc && (!is_gpr(acc) || acc->num != 0 || acc->size != asz))) return bad(c);
        int dx = port && ((port->kind == OP_REG && port->cls == RC16 && port->num == 2) ||
                          (port->kind == OP_MEM && port->base == 2 && port->index < 0 && !port->e)); // %dx or (%dx)
        f.size = asz == 2 ? 2 : 0;
        int base = (m->fam == F_IN ? 0xE4 : 0xE6) + (asz != 1);
        if (dx) opc1(&f, base + 8);
        else if (port && port->kind == OP_IMM) opc1(&f, base), f.imm = 1, f.immop = port, f.immkind = FIX_ABS_U;
        else return bad(c);
        return emit(c, &f);
    }

    case F_GRP0F: {
        if (!nops_ok(c, 1, 1) || !is_rm(o0) || ((m->c & 4) && o0->kind != OP_MEM)) return bad(c);
        opc2(&f, 0x0F, m->a), f.regf = m->b, f.rm = o0;
        if (m->c & 1) {
            if (!need_size(c, sz)) return -1;
            f.size = sz;
        }
        if (m->c & 2) f.size = 8;
        return emit(c, &f);
    }

    case F_SSE:
        if (!nops_ok(c, 2, 2) || o0->kind != OP_REG || !is_rm(o1)) return bad(c);
        return enc_sse_rm(c, m->a, m->b, m->c, o0, o1, 0);

    case F_SSEI:
        if (!strcmp(m->name, "cmpsd") && in->nop == 0) { // the string instruction
            opc1(&f, 0xA7);
            return emit(c, &f);
        }
        if (!nops_ok(c, 3, 3) || o0->kind != OP_REG || !is_rm(o1) || in->op[2].kind != OP_IMM) return bad(c);
        f.mand = m->a, f.regf = o0->num, f.regop = o0, f.rm = o1;
        if (m->b == 0x3A) opc3(&f, 0x0F, 0x3A, m->c);
        else opc2(&f, 0x0F, m->b);
        f.imm = 1, f.immop = &in->op[2], f.immkind = FIX_ABS_U;
        return emit(c, &f);

    case F_SSEMOV:
        if (!strcmp(m->name, "movsd") && in->nop == 0) { // the string instruction
            opc1(&f, 0xA5);
            return emit(c, &f);
        }
        if (!nops_ok(c, 2, 2)) return -1;
        if (is_xmm(o0) && is_rm(o1)) return enc_sse_rm(c, m->a, m->b, 0, o0, o1, 0);
        if (o0->kind == OP_MEM && is_xmm(o1)) return enc_sse_rm(c, m->a, m->c, 0, o1, o0, 0);
        return bad(c);

    case F_MOVQ:
        if (!is_xmm(o0) && !is_xmm(o1)) { // movq as mov with a q suffix
            d.m = *lookup("mov"), d.size = 8;
            m = &d.m;
            sz = 8;
            goto mov;
        }
        /* fall through */
    case F_MOVD:
    movdq: {
        if (!nops_ok(c, 2, 2)) return -1;
        int q = m->fam == F_MOVQ || (m->fam == F_MOV && sz == 8) || (is_gpr(o0) && o0->size == 8) || (is_gpr(o1) && o1->size == 8);
        if (m->fam == F_MOV && !sz && !is_gpr(o0) && !is_gpr(o1)) q = 1;
        if (is_xmm(o0) && (is_xmm(o1) || (q && o1->kind == OP_MEM)))
            return enc_sse_rm(c, 0xF3, 0x7E, 0, o0, o1, 0);
        if (o0->kind == OP_MEM && is_xmm(o1) && q) return enc_sse_rm(c, 0x66, 0xD6, 0, o1, o0, 0);
        if (is_xmm(o0) && is_rm(o1)) return enc_sse_rm(c, 0x66, 0x6E, 0, o0, o1, q ? 8 : 0);
        if (is_rm(o0) && is_xmm(o1)) return enc_sse_rm(c, 0x66, 0x7E, 0, o1, o0, q ? 8 : 0);
        return bad(c);
    }

    case F_CVTSI2: {
        if (!nops_ok(c, 2, 2) || !is_xmm(o0) || !is_rm(o1)) return bad(c);
        int s2 = d.size ? d.size : is_gpr(o1) ? o1->size : o1->size ? o1->size : 4;
        if (s2 != 4 && s2 != 8) return bad(c);
        return enc_sse_rm(c, m->a, m->b, 0, o0, o1, s2);
    }

    case F_CVT2SI:
        if (!nops_ok(c, 2, 2) || !is_gpr(o0) || o0->size < 4 || !is_rm(o1)) return bad(c);
        return enc_sse_rm(c, m->a, m->b, 0, o0, o1, o0->size);
    }
    return as_error(c->a, "unknown instruction %s", in->mnem), -1;
}

int arch_encode(Asm *a, void *insn, int long_branch, Enc *out) {
    memset(out, 0, sizeof(*out));
    Ctx c = {a, insn, out};
    out->relaxable = long_branch; // read by encode() as "use the long form"
    int rc = encode(&c);
    // a jmp/jcc to a label has a short form and a long one
    Decoded d;
    out->relaxable = 0;
    if (!rc && c.in->nop == 1 && decode(c.in->mnem, &d) && (d.m.fam == F_JMP || d.m.fam == F_JCC) &&
        is_target(&c.in->op[0]))
        out->relaxable = 1, out->fix[0].branch = 2; // 2: a jump, not a call
    return rc;
}

void arch_nops(uint8_t *out, int n) {
    static const uint8_t nops[12][11] = {
        {0},
        {0x90},
        {0x66, 0x90},
        {0x0F, 0x1F, 0x00},
        {0x0F, 0x1F, 0x40, 0x00},
        {0x0F, 0x1F, 0x44, 0x00, 0x00},
        {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00},
        {0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00},
        {0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
        {0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
        {0x66, 0x2E, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
        {0x66, 0x66, 0x2E, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
    };
    while (n > 0) { // GNU as fills with 11-byte no-ops, then one for the rest
        int k = n > 11 ? 11 : n;
        memcpy(out, nops[k], (size_t)k);
        out += k, n -= k;
    }
}
