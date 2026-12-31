// exs Lua: precompiled chunks. luac writes a compiled function with lua_dump; lua (and load)
// read it back with lua_undump. The format is exs's own: "\x1bLua", 0x54, then "exs" and a
// format number, then the function tree. proto_list prints the bytecode (luac -l).
#include "lua.h"

#include <stdlib.h>
#include <string.h>

#define FORMAT 1
static const char header[] = "\x1bLua\x54" "exs";

int is_bytecode(const char *s, size_t len) { return len > 0 && s[0] == '\x1b'; }

// --- writing ---------------------------------------------------------------------------------

typedef struct Dump {
    void (*w)(const void *, size_t, void *);
    void *ud;
    int strip;
} Dump;

static void dbytes(Dump *d, const void *p, size_t n) { d->w(p, n, d->ud); }
static void dint(Dump *d, int64_t x) {
    // variable length: 7 bits per byte, zigzag
    uint64_t u = ((uint64_t)x << 1) ^ (uint64_t)(x >> 63);
    unsigned char b[10];
    int n = 0;
    do {
        b[n] = u & 0x7f;
        u >>= 7;
        if (u) b[n] |= 0x80;
        n++;
    } while (u);
    dbytes(d, b, (size_t)n);
}
static void dstr(Dump *d, String *s) {
    if (!s) {
        dint(d, 0);
        return;
    }
    dint(d, (int64_t)s->len + 1);
    dbytes(d, s->s, s->len);
}

static void dproto(Dump *d, Proto *p) {
    dstr(d, d->strip ? NULL : p->source);
    dint(d, p->linedefined);
    dint(d, p->lastline);
    dint(d, p->nparams);
    dint(d, p->vararg);
    dint(d, p->maxstack);
    dint(d, p->ncode);
    for (int i = 0; i < p->ncode; i++) dint(d, p->code[i]);
    for (int i = 0; i < p->ncode; i++) dint(d, d->strip ? 0 : p->lines[i]);
    for (int i = 0; i < 2 * p->ncode; i++) dint(d, d->strip ? -1 : p->names[i]);
    dint(d, p->nk);
    for (int i = 0; i < p->nk; i++) {
        Value *k = &p->k[i];
        dint(d, k->t);
        switch (k->t) {
        case T_BOOL: dint(d, k->u.b); break;
        case T_INT: dint(d, k->u.i); break;
        case T_FLT: dbytes(d, &k->u.n, 8); break;
        case T_STR: dstr(d, strv(k)); break;
        }
    }
    dint(d, p->nup);
    for (int i = 0; i < p->nup; i++) {
        dint(d, p->upv_instack[i]);
        dint(d, p->upv_idx[i]);
        dstr(d, d->strip ? NULL : p->upv_names[i]);
    }
    dint(d, p->np);
    for (int i = 0; i < p->np; i++) dproto(d, p->p[i]);
    dint(d, d->strip ? 0 : p->nloc);
    if (!d->strip)
        for (int i = 0; i < p->nloc; i++) {
            dstr(d, p->locs[i].name);
            dint(d, p->locs[i].startpc);
            dint(d, p->locs[i].endpc);
        }
}

void lua_dump(lua_State *L, Proto *p, int strip, void (*w)(const void *, size_t, void *), void *ud) {
    (void)L;
    Dump d = {w, ud, strip};
    dbytes(&d, header, sizeof header - 1);
    unsigned char fmt = FORMAT;
    dbytes(&d, &fmt, 1);
    dproto(&d, p);
}

// --- reading ---------------------------------------------------------------------------------

typedef struct Undump {
    lua_State *L;
    const unsigned char *p, *end;
    const char *name;
    String *source;
} Undump;

static _Noreturn void bad(Undump *u, const char *why) {
    char id[80];
    chunk_id(id, u->name, sizeof id);
    lua_pushfstr(u->L, "%s: bad binary format (%s)", id, why);
    lua_throw(u->L, ST_ERRSYNTAX);
}

static int64_t uint_(Undump *u) {
    uint64_t r = 0;
    int shift = 0;
    for (;;) {
        if (u->p >= u->end) bad(u, "truncated chunk");
        unsigned char b = *u->p++;
        if (shift < 64) r |= (uint64_t)(b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) break;
    }
    return (int64_t)((r >> 1) ^ (0 - (r & 1)));
}

static int small(Undump *u, int64_t lo, int64_t hi) {
    int64_t x = uint_(u);
    if (x < lo || x > hi) bad(u, "corrupt chunk");
    return (int)x;
}

static String *ustr(Undump *u) {
    int64_t n = uint_(u);
    if (n == 0) return NULL;
    if (n < 0 || n - 1 > u->end - u->p) bad(u, "truncated chunk");
    String *s = str_new(u->L, (const char *)u->p, (size_t)(n - 1));
    u->p += n - 1;
    return s;
}

static Proto *uproto(Undump *u, String *psource, int depth) {
    lua_State *L = u->L;
    if (depth > 200) bad(u, "too deep");
    Proto *p = proto_new(L);
    p->source = ustr(u);
    if (!p->source) p->source = psource;
    p->linedefined = small(u, 0, INT32_MAX);
    p->lastline = small(u, 0, INT32_MAX);
    p->nparams = (uint8_t)small(u, 0, 250);
    p->vararg = (uint8_t)small(u, 0, 1);
    p->maxstack = small(u, 0, MAXSTACK);
    int n = small(u, 1, 1 << 26);
    p->code = lmalloc(L, n * sizeof(uint32_t));
    p->lines = lmalloc(L, n * sizeof(int));
    p->names = lmalloc(L, 2 * n * sizeof(int32_t));
    p->ncode = n;
    for (int i = 0; i < n; i++) p->code[i] = (uint32_t)uint_(u);
    for (int i = 0; i < n; i++) p->lines[i] = (int)uint_(u);
    for (int i = 0; i < 2 * n; i++) p->names[i] = (int32_t)uint_(u);
    n = small(u, 0, 1 << 24);
    p->k = lmalloc(L, (n ? n : 1) * sizeof(Value));
    p->nk = n;
    for (int i = 0; i < n; i++) setnil(&p->k[i]);
    for (int i = 0; i < n; i++) {
        Value *k = &p->k[i];
        int t = small(u, T_NIL, T_STR);
        switch (t) {
        case T_NIL: setnil(k); break;
        case T_BOOL: setbool(k, uint_(u)); break;
        case T_INT: setint(k, uint_(u)); break;
        case T_FLT: {
            double d;
            if (u->end - u->p < 8) bad(u, "truncated chunk");
            memcpy(&d, u->p, 8);
            u->p += 8;
            setflt(k, d);
            break;
        }
        case T_STR: {
            String *s = ustr(u);
            if (!s) bad(u, "corrupt chunk");
            setstr(k, s);
            break;
        }
        }
    }
    if (!n) {
        lfree(L, p->k, sizeof(Value));
        p->k = NULL;
    }
    n = small(u, 0, 255);
    p->nup = (uint8_t)n;
    if (n) {
        p->upv_instack = lmalloc(L, n);
        p->upv_idx = lmalloc(L, n);
        p->upv_names = lmalloc(L, n * sizeof(String *));
        for (int i = 0; i < n; i++) {
            p->upv_instack[i] = (uint8_t)small(u, 0, 1);
            p->upv_idx[i] = (uint8_t)small(u, 0, 255);
            p->upv_names[i] = ustr(u);
        }
    }
    n = small(u, 0, 1 << 20);
    p->np = n;
    p->p = n ? lmalloc(L, n * sizeof(Proto *)) : NULL;
    for (int i = 0; i < n; i++) p->p[i] = NULL;
    for (int i = 0; i < n; i++) p->p[i] = uproto(u, p->source, depth + 1);
    n = small(u, 0, 1 << 24);
    p->nloc = n;
    p->locs = n ? lmalloc(L, n * sizeof(LocVar)) : NULL;
    for (int i = 0; i < n; i++) {
        p->locs[i].name = ustr(u);
        p->locs[i].startpc = (int)uint_(u);
        p->locs[i].endpc = (int)uint_(u);
    }
    // check what the VM trusts: constant, upvalue and function indexes, jumps, slots
    for (int i = 0; i < p->ncode; i++) {
        uint32_t ins = p->code[i];
        int op = OP(ins);
        if (op >= NUM_OPCODES) bad(u, "bad opcode");
        uint32_t a = ARG_A(ins);
        switch (op) {
        case OP_LOADK:
        case OP_GETFIELD:
        case OP_SETFIELD:
        case OP_SELF:
            if (a >= (uint32_t)p->nk || (op != OP_LOADK && p->k[a].t != T_STR)) bad(u, "bad constant");
            break;
        case OP_GETTABUP:
        case OP_SETTABUP:
            if (ARG_A12(ins) >= p->nup || ARG_B12(ins) >= (uint32_t)p->nk || p->k[ARG_B12(ins)].t != T_STR)
                bad(u, "bad constant");
            break;
        case OP_GETUPVAL:
        case OP_SETUPVAL:
            if (a >= p->nup) bad(u, "bad upvalue");
            break;
        case OP_CLOSURE:
            if (a >= (uint32_t)p->np) bad(u, "bad function");
            break;
        case OP_JMP:
        case OP_JMPF:
        case OP_JMPT:
        case OP_JMPFK:
        case OP_JMPTK: {
            int t = i + 1 + ARG_SJ(ins);
            if (t < 0 || t > p->ncode) bad(u, "bad jump");
            break;
        }
        case OP_FORPREP:
        case OP_FORLOOP:
        case OP_TFORLOOP:
        case OP_SETLIST: {
            if (i + 1 >= p->ncode) bad(u, "truncated code");
            if (op != OP_SETLIST) {
                int t = i + 2 + ARG_SJ(p->code[i + 1]);
                if (t < 0 || t > p->ncode) bad(u, "bad jump");
            }
            i++;
            break;
        }
        }
    }
    if (OP(p->code[p->ncode - 1]) != OP_RETURN) bad(u, "code must end in RETURN");
    for (int i = 0; i < p->np; i++)
        if (p->p[i]->nup) {
            Proto *c = p->p[i];
            for (int j = 0; j < c->nup; j++)
                if (!c->upv_instack[j] && c->upv_idx[j] >= p->nup) bad(u, "bad upvalue");
        }
    return p;
}

Proto *lua_undump(lua_State *L, const char *s, size_t len, const char *chunkname) {
    Undump u = {L, (const unsigned char *)s, (const unsigned char *)s + len, chunkname, NULL};
    if (len < sizeof header || memcmp(s, header, sizeof header - 1) != 0) {
        if (len >= 5 && memcmp(s, "\x1bLua", 4) == 0) bad(&u, "not an exs Lua chunk; recompile with exs luac");
        bad(&u, "not a precompiled chunk");
    }
    u.p += sizeof header - 1;
    if (*u.p++ != FORMAT) bad(&u, "format mismatch");
    L->G->gcstopped++;
    ErrJmp ej;
    ej.prev = L->errjmp;
    L->errjmp = &ej;
    Proto *p = NULL;
    if (setjmp(ej.b) == 0) p = uproto(&u, str_newz(L, chunkname), 0);
    L->errjmp = ej.prev;
    L->G->gcstopped--;
    if (!p) lua_throw(L, ej.status);
    if (u.p != u.end) {
        // extra bytes after the function: ignore, as Lua does not check either
    }
    return p;
}

// --- listing ---------------------------------------------------------------------------------

static void print_k(FILE *out, const Value *k) {
    switch (k->t) {
    case T_NIL: fprintf(out, "nil"); break;
    case T_BOOL: fprintf(out, k->u.b ? "true" : "false"); break;
    case T_INT:
    case T_FLT: {
        char b[64];
        num2str(k, b);
        fprintf(out, "%s", b);
        break;
    }
    case T_STR: {
        String *s = strv(k);
        fputc('"', out);
        for (size_t i = 0; i < s->len && i < 60; i++) {
            unsigned char c = (unsigned char)s->s[i];
            if (c == '"' || c == '\\') fprintf(out, "\\%c", c);
            else if (c < 32 || c >= 127) fprintf(out, "\\%d", c);
            else fputc(c, out);
        }
        if (s->len > 60) fprintf(out, "...");
        fputc('"', out);
        break;
    }
    }
}

void proto_list(Proto *p, FILE *out, int full) {
    char id[80];
    chunk_id(id, p->source ? p->source->s : "=?", sizeof id);
    fprintf(out, "\n%s <%s:%d,%d> (%d instructions)\n", p->linedefined ? "function" : "main", id,
            p->linedefined, p->lastline, p->ncode);
    fprintf(out, "%d%s params, %d slots, %d upvalue%s, %d local%s, %d constant%s, %d function%s\n",
            p->nparams, p->vararg ? "+" : "", p->maxstack, p->nup, p->nup == 1 ? "" : "s", p->nloc,
            p->nloc == 1 ? "" : "s", p->nk, p->nk == 1 ? "" : "s", p->np, p->np == 1 ? "" : "s");
    for (int pc = 0; pc < p->ncode; pc++) {
        uint32_t i = p->code[pc];
        int op = OP(i);
        fprintf(out, "\t%d\t[%d]\t%-10s", pc + 1, p->lines[pc], opnames[op]);
        switch (op) {
        case OP_LOADK:
            fprintf(out, "\t%u\t; ", ARG_A(i));
            print_k(out, &p->k[ARG_A(i)]);
            break;
        case OP_GETFIELD:
        case OP_SETFIELD:
        case OP_SELF:
            fprintf(out, "\t%u\t; ", ARG_A(i));
            print_k(out, &p->k[ARG_A(i)]);
            break;
        case OP_GETTABUP:
        case OP_SETTABUP:
            fprintf(out, "\t%u %u\t; %s ", ARG_A12(i), ARG_B12(i),
                    p->upv_names && p->upv_names[ARG_A12(i)] ? p->upv_names[ARG_A12(i)]->s : "-");
            print_k(out, &p->k[ARG_B12(i)]);
            break;
        case OP_LOADI:
        case OP_JMP:
        case OP_JMPF:
        case OP_JMPT:
        case OP_JMPFK:
        case OP_JMPTK:
            fprintf(out, "\t%d", ARG_SJ(i));
            if (op != OP_LOADI) fprintf(out, "\t; to %d", pc + 2 + ARG_SJ(i));
            break;
        case OP_NEWTABLE:
        case OP_CALL:
        case OP_TFORCALL: fprintf(out, "\t%u %u", ARG_A12(i), ARG_B12(i)); break;
        case OP_SETLIST:
            fprintf(out, "\t%u %u %u", ARG_A12(i), ARG_B12(i), p->code[pc + 1]);
            pc++;
            break;
        case OP_FORPREP:
        case OP_FORLOOP:
        case OP_TFORLOOP:
            fprintf(out, "\t%u\t; to %d", ARG_A(i), pc + 3 + ARG_SJ(p->code[pc + 1]));
            pc++;
            break;
        case OP_TAILCALL: fprintf(out, "\t%u", ARG_A12(i)); break;
        case OP_LOADTRUE:
        case OP_LOADFALSE:
        case OP_GETTABLE:
        case OP_SETTABLE:
        case OP_NOT:
        case OP_LEN:
        case OP_UNM:
        case OP_BNOT: break;
        default:
            if (op >= OP_ADD && op <= OP_GE && op != OP_CONCAT) break;
            fprintf(out, "\t%u", ARG_A(i));
        }
        fputc('\n', out);
    }
    if (full) {
        fprintf(out, "constants (%d):\n", p->nk);
        for (int i = 0; i < p->nk; i++) {
            fprintf(out, "\t%d\t", i);
            print_k(out, &p->k[i]);
            fputc('\n', out);
        }
        fprintf(out, "locals (%d):\n", p->nloc);
        for (int i = 0; i < p->nloc; i++)
            fprintf(out, "\t%d\t%s\t%d\t%d\n", i, p->locs[i].name ? p->locs[i].name->s : "?",
                    p->locs[i].startpc + 1, p->locs[i].endpc + 1);
        fprintf(out, "upvalues (%d):\n", p->nup);
        for (int i = 0; i < p->nup; i++)
            fprintf(out, "\t%d\t%s\t%d\t%d\n", i, p->upv_names && p->upv_names[i] ? p->upv_names[i]->s : "-",
                    p->upv_instack[i], p->upv_idx[i]);
    }
    for (int i = 0; i < p->np; i++) proto_list(p->p[i], out, full);
}
