// exs Lua: the compiler. One pass from source text to bytecode for the stack machine in vm.c:
// the lexer feeds a recursive-descent parser that emits code as it goes.
//
// At the start of every statement the value stack holds exactly the active locals, one slot
// each; expressions push temporaries above them. The compiler tracks that depth statically,
// so every instruction knows the slot it works on.
#include "lua.h"

#include <stdlib.h>
#include <string.h>

// --- lexer -----------------------------------------------------------------------------------

enum {
    TK_AND = 257, TK_BREAK, TK_DO, TK_ELSE, TK_ELSEIF, TK_END, TK_FALSE, TK_FOR, TK_FUNCTION,
    TK_GOTO, TK_IF, TK_IN, TK_LOCAL, TK_NIL, TK_NOT, TK_OR, TK_REPEAT, TK_RETURN, TK_THEN,
    TK_TRUE, TK_UNTIL, TK_WHILE,
    TK_IDIV, TK_CONCAT, TK_DOTS, TK_EQ, TK_GE, TK_LE, TK_NE, TK_SHL, TK_SHR, TK_DBCOLON,
    TK_EOS, TK_FLT, TK_INT, TK_NAME, TK_STRING
};
#define FIRST_RESERVED TK_AND
#define NUM_RESERVED (TK_WHILE - TK_AND + 1)

static const char *const tokens[] = {
    "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if",
    "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while",
    "//", "..", "...", "==", ">=", "<=", "~=", "<<", ">>", "::", "<eof>",
    "<number>", "<integer>", "<name>", "<string>",
};

typedef struct Token {
    int tok;
    Value v; // numbers; strings and names as String
    int line;
} Token;

struct FuncState;

typedef struct LabelDesc {
    String *name;
    int pc;     // label: position; goto: its CLOSETOP (the JMP follows)
    int line;
    int nactvar;
    int close;  // goto: leaves a block with captured locals (unused; CLOSETOP always closes)
} LabelDesc;

typedef struct VarDesc {
    String *name;
    uint8_t kind; // 0 regular, 1 const, 2 close
    int slot;
    int locidx;
} VarDesc;

typedef struct LexState {
    lua_State *L;
    const char *src, *p, *end;
    int line, lastline;
    Token t, ahead;
    struct FuncState *fs;
    String *source;
    const char *chunkname;
    Buf buf;
    VarDesc *vars;
    int nvars, varcap;
    LabelDesc *labels, *gotos;
    int nlabels, labelcap, ngotos, gotocap;
    String *envname;
    Table *kcache; // keeps strings and constants reachable while compiling (unused by GC)
} LexState;

static _Noreturn void lex_error(LexState *ls, const char *msg, int tok);

static void save(LexState *ls, int c) { buf_addc(&ls->buf, (char)c); }
static int cur(LexState *ls) { return ls->p < ls->end ? (unsigned char)*ls->p : -1; }
static void nextc(LexState *ls) { ls->p++; }
static void save_next(LexState *ls) {
    save(ls, cur(ls));
    nextc(ls);
}

static void inc_line(LexState *ls) {
    int c = cur(ls);
    nextc(ls);
    if ((cur(ls) == '\n' || cur(ls) == '\r') && cur(ls) != c) nextc(ls);
    ls->line++;
}

#define is_newline(c) ((c) == '\n' || (c) == '\r')
static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alnum(int c) { return is_alpha(c) || is_digit(c); }
static int is_xdigit(int c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int hexval(int c) { return is_digit(c) ? c - '0' : (c | 0x20) - 'a' + 10; }
static int is_space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

static const char *tok2str(LexState *ls, int tok, char *b) {
    (void)ls;
    if (tok < FIRST_RESERVED) {
        if (tok >= 32 && tok < 127) snprintf(b, 32, "'%c'", tok);
        else snprintf(b, 32, "'<\\%d>'", tok);
        return b;
    }
    const char *s = tokens[tok - FIRST_RESERVED];
    if (tok < TK_EOS) snprintf(b, 32, "'%s'", s);
    else snprintf(b, 32, "%s", s);
    return b;
}

static void chunkid(char *out, const char *source, size_t n) {
    if (*source == '=') {
        snprintf(out, n, "%s", source + 1);
    } else if (*source == '@') {
        size_t l = strlen(source + 1);
        if (l < n) snprintf(out, n, "%s", source + 1);
        else snprintf(out, n, "...%s", source + 1 + l - (n - 4));
    } else {
        const char *nl = strchr(source, '\n');
        size_t l = nl ? (size_t)(nl - source) : strlen(source);
        size_t max = n - 15;
        if (l > max) l = max;
        if (nl || l < strlen(source)) snprintf(out, n, "[string \"%.*s...\"]", (int)l, source);
        else snprintf(out, n, "[string \"%s\"]", source);
    }
}

static _Noreturn void lex_error(LexState *ls, const char *msg, int tok) {
    char id[80], tb[40];
    chunkid(id, ls->chunkname, sizeof id);
    lua_State *L = ls->L;
    if (tok) {
        const char *near;
        if (tok == TK_NAME || tok == TK_STRING || tok == TK_FLT || tok == TK_INT) {
            buf_addc(&ls->buf, 0);
            near = ls->buf.s;
            lua_pushfstr(L, "%s:%d: %s near '%s'", id, ls->line, msg, near);
        } else {
            lua_pushfstr(L, "%s:%d: %s near %s", id, ls->line, msg, tok2str(ls, tok, tb));
        }
    } else {
        lua_pushfstr(L, "%s:%d: %s", id, ls->line, msg);
    }
    lua_throw(L, ST_ERRSYNTAX);
}

static _Noreturn void syntax_error(LexState *ls, const char *msg) {
    // the token that was just read
    if (ls->t.tok == TK_NAME || ls->t.tok == TK_STRING) {
        ls->buf.n = 0;
        buf_add(&ls->buf, strv(&ls->t.v)->s, strv(&ls->t.v)->len);
    } else if (ls->t.tok == TK_INT || ls->t.tok == TK_FLT) {
        char b[64];
        int n = num2str(&ls->t.v, b);
        ls->buf.n = 0;
        buf_add(&ls->buf, b, (size_t)n);
    }
    lex_error(ls, msg, ls->t.tok);
}

static int skip_sep(LexState *ls) { // [=*[ or ]=*]: returns count+2, 1 for a lone bracket, 0 bad
    int count = 0, s = cur(ls);
    save_next(ls);
    while (cur(ls) == '=') {
        save_next(ls);
        count++;
    }
    return cur(ls) == s ? count + 2 : (count == 0 ? 1 : 0);
}

static void read_long_string(LexState *ls, Token *t, int sep) {
    int line = ls->line;
    save_next(ls); // second [
    if (is_newline(cur(ls))) inc_line(ls);
    for (;;) {
        int c = cur(ls);
        if (c == -1) {
            char msg[64];
            snprintf(msg, sizeof msg, "unfinished long %s (starting at line %d)", t ? "string" : "comment", line);
            lex_error(ls, msg, TK_EOS);
        } else if (c == ']') {
            if (skip_sep(ls) == sep) {
                save_next(ls);
                break;
            }
        } else if (is_newline(c)) {
            save(ls, '\n');
            inc_line(ls);
            if (!t) ls->buf.n = 0;
        } else {
            if (t) save_next(ls);
            else nextc(ls);
        }
    }
    if (t) setstr(&t->v, str_new(ls->L, ls->buf.s + sep, ls->buf.n - 2 * (size_t)sep));
}

static void utf8_encode(LexState *ls, unsigned long x) {
    char b[8];
    int n = 0;
    if (x < 0x80) b[n++] = (char)x;
    else {
        unsigned mfb = 0x3f;
        char tmp[8];
        int k = 0;
        do {
            tmp[k++] = (char)(0x80 | (x & 0x3f));
            x >>= 6;
            mfb >>= 1;
        } while (x > mfb);
        tmp[k++] = (char)((~mfb << 1) | x);
        while (k) b[n++] = tmp[--k];
    }
    buf_add(&ls->buf, b, (size_t)n);
}

static void esc_error(LexState *ls, const char *msg) {
    if (cur(ls) != -1) save_next(ls);
    lex_error(ls, msg, TK_STRING);
}

static void read_string(LexState *ls, int del, Token *t) {
    save_next(ls);
    while (cur(ls) != del) {
        int c = cur(ls);
        switch (c) {
        case -1: lex_error(ls, "unfinished string", TK_EOS);
        case '\n':
        case '\r': lex_error(ls, "unfinished string", TK_STRING);
        case '\\': {
            save_next(ls);
            int e = cur(ls), v;
            switch (e) {
            case 'a': v = '\a'; goto read_save;
            case 'b': v = '\b'; goto read_save;
            case 'f': v = '\f'; goto read_save;
            case 'n': v = '\n'; goto read_save;
            case 'r': v = '\r'; goto read_save;
            case 't': v = '\t'; goto read_save;
            case 'v': v = '\v'; goto read_save;
            case 'x': {
                nextc(ls);
                save(ls, 'x');
                int a = cur(ls);
                if (!is_xdigit(a)) esc_error(ls, "hexadecimal digit expected");
                save_next(ls);
                int b = cur(ls);
                if (!is_xdigit(b)) esc_error(ls, "hexadecimal digit expected");
                nextc(ls);
                ls->buf.n -= 3;
                save(ls, hexval(a) * 16 + hexval(b));
                continue;
            }
            case 'u': {
                nextc(ls);
                size_t mark = ls->buf.n - 1;
                if (cur(ls) != '{') esc_error(ls, "missing '{' in \\u{xxxx}");
                nextc(ls);
                unsigned long r = 0;
                int nd = 0;
                while (is_xdigit(cur(ls))) {
                    r = r * 16 + (unsigned long)hexval(cur(ls));
                    if (r > 0x7fffffffUL) esc_error(ls, "UTF-8 value too large");
                    nextc(ls);
                    nd++;
                }
                if (!nd) esc_error(ls, "hexadecimal digit expected");
                if (cur(ls) != '}') esc_error(ls, "missing '}' in \\u{xxxx}");
                nextc(ls);
                ls->buf.n = mark;
                utf8_encode(ls, r);
                continue;
            }
            case '\n':
            case '\r':
                inc_line(ls);
                ls->buf.n--;
                save(ls, '\n');
                continue;
            case '\\':
            case '"':
            case '\'': v = e; goto read_save;
            case -1: continue; // error on the next loop
            case 'z': {
                ls->buf.n--;
                nextc(ls);
                while (is_space(cur(ls))) {
                    if (is_newline(cur(ls))) inc_line(ls);
                    else nextc(ls);
                }
                continue;
            }
            default: {
                if (!is_digit(e)) esc_error(ls, "invalid escape sequence");
                int r = 0;
                for (int i = 0; i < 3 && is_digit(cur(ls)); i++) {
                    r = 10 * r + cur(ls) - '0';
                    nextc(ls);
                }
                if (r > 255) esc_error(ls, "decimal escape too large");
                ls->buf.n--;
                save(ls, r);
                continue;
            }
            }
        read_save:
            nextc(ls);
            ls->buf.n--;
            save(ls, v);
            break;
        }
        default: save_next(ls);
        }
    }
    save_next(ls);
    setstr(&t->v, str_new(ls->L, ls->buf.s + 1, ls->buf.n - 2));
}

static void read_numeral(LexState *ls, Token *t) {
    const char *expo = "Ee";
    int first = cur(ls);
    save_next(ls);
    if (first == '0' && (cur(ls) == 'x' || cur(ls) == 'X')) {
        expo = "Pp";
        save_next(ls);
    }
    for (;;) {
        int c = cur(ls);
        if (c != -1 && strchr(expo, c) && c) {
            save_next(ls);
            if (cur(ls) == '+' || cur(ls) == '-') save_next(ls);
        } else if (is_xdigit(c) || c == '.') save_next(ls);
        else break;
    }
    if (is_alpha(cur(ls))) save_next(ls); // makes it malformed
    Value v;
    if (!str2number(ls->buf.s, ls->buf.n, &v)) {
        lex_error(ls, "malformed number", TK_FLT);
    }
    t->v = v;
    t->tok = v.t == T_INT ? TK_INT : TK_FLT;
}

static int llex(LexState *ls, Token *t) {
    ls->buf.n = 0;
    for (;;) {
        int c = cur(ls);
        switch (c) {
        case '\n':
        case '\r': inc_line(ls); break;
        case ' ':
        case '\f':
        case '\t':
        case '\v': nextc(ls); break;
        case '-':
            nextc(ls);
            if (cur(ls) != '-') return '-';
            nextc(ls);
            if (cur(ls) == '[') {
                int sep = skip_sep(ls);
                ls->buf.n = 0;
                if (sep >= 2) {
                    read_long_string(ls, NULL, sep);
                    ls->buf.n = 0;
                    break;
                }
            }
            while (!is_newline(cur(ls)) && cur(ls) != -1) nextc(ls);
            break;
        case '[': {
            int sep = skip_sep(ls);
            if (sep >= 2) {
                read_long_string(ls, t, sep);
                return TK_STRING;
            } else if (sep == 0) lex_error(ls, "invalid long string delimiter", TK_STRING);
            return '[';
        }
        case '=':
            nextc(ls);
            if (cur(ls) == '=') { nextc(ls); return TK_EQ; }
            return '=';
        case '<':
            nextc(ls);
            if (cur(ls) == '=') { nextc(ls); return TK_LE; }
            if (cur(ls) == '<') { nextc(ls); return TK_SHL; }
            return '<';
        case '>':
            nextc(ls);
            if (cur(ls) == '=') { nextc(ls); return TK_GE; }
            if (cur(ls) == '>') { nextc(ls); return TK_SHR; }
            return '>';
        case '/':
            nextc(ls);
            if (cur(ls) == '/') { nextc(ls); return TK_IDIV; }
            return '/';
        case '~':
            nextc(ls);
            if (cur(ls) == '=') { nextc(ls); return TK_NE; }
            return '~';
        case ':':
            nextc(ls);
            if (cur(ls) == ':') { nextc(ls); return TK_DBCOLON; }
            return ':';
        case '"':
        case '\'': read_string(ls, c, t); return TK_STRING;
        case '.':
            save_next(ls);
            if (cur(ls) == '.') {
                save_next(ls);
                if (cur(ls) == '.') { save_next(ls); return TK_DOTS; }
                return TK_CONCAT;
            }
            if (!is_digit(cur(ls))) return '.';
            read_numeral(ls, t);
            return t->tok;
        case '0': case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9':
            read_numeral(ls, t);
            return t->tok;
        case -1: return TK_EOS;
        default:
            if (is_alpha(c)) {
                do save_next(ls); while (is_alnum(cur(ls)));
                String *s = str_new(ls->L, ls->buf.s, ls->buf.n);
                setstr(&t->v, s);
                if (s->reserved) return FIRST_RESERVED + s->reserved - 1;
                return TK_NAME;
            }
            nextc(ls);
            return c;
        }
    }
}

static void next_token(LexState *ls) {
    ls->lastline = ls->line;
    if (ls->ahead.tok != TK_EOS) {
        ls->t = ls->ahead;
        ls->ahead.tok = TK_EOS;
    } else {
        ls->t.tok = llex(ls, &ls->t);
        ls->t.line = ls->line;
    }
}

static int lookahead(LexState *ls) {
    ls->ahead.tok = llex(ls, &ls->ahead);
    ls->ahead.line = ls->line;
    return ls->ahead.tok;
}

// --- function state --------------------------------------------------------------------------

typedef struct BlockCnt {
    struct BlockCnt *prev;
    int firstlabel, firstgoto;
    int nactvar;
    int isloop;
    int breaks; // index into the break list
    int insidetbc;
} BlockCnt;

typedef struct FuncState {
    Proto *f;
    struct FuncState *prev;
    LexState *ls;
    BlockCnt *bl;
    int pc, codecap;
    int nk, kcap;
    int np, pcap;
    int nloc, loccap;
    int nup;
    int depth;
    int nactvar;
    int firstlocal; // index in ls->vars
    int firstlabel;
    int *breaklist;
    int nbreak, breakcap;
    Table *kmap;
    String *upnames[256];
    uint8_t upinstack[256], upidx[256], upkind[256];
    int lastclosetop;
} FuncState;

static void emit_raw(FuncState *fs, uint32_t ins, int32_t n0, int32_t n1) {
    lua_State *L = fs->ls->L;
    Proto *f = fs->f;
    if (fs->pc == fs->codecap) {
        int ncap = fs->codecap ? fs->codecap * 2 : 64;
        f->code = lrealloc(L, f->code, fs->codecap * sizeof(uint32_t), ncap * sizeof(uint32_t));
        f->lines = lrealloc(L, f->lines, fs->codecap * sizeof(int), ncap * sizeof(int));
        f->names = lrealloc(L, f->names, fs->codecap * 2 * sizeof(int32_t), ncap * 2 * sizeof(int32_t));
        fs->codecap = ncap;
    }
    f->code[fs->pc] = ins;
    f->lines[fs->pc] = fs->ls->lastline;
    f->names[2 * fs->pc] = n0;
    f->names[2 * fs->pc + 1] = n1;
    fs->pc++;
}

static void adjdepth(FuncState *fs, int d) {
    fs->depth += d;
    if (fs->depth > fs->f->maxstack) fs->f->maxstack = fs->depth;
}

static int emit(FuncState *fs, uint32_t ins, int d) {
    emit_raw(fs, ins, -1, -1);
    adjdepth(fs, d);
    return fs->pc - 1;
}

static int emit_named(FuncState *fs, uint32_t ins, int d, int32_t n0, int32_t n1) {
    emit_raw(fs, ins, n0, n1);
    adjdepth(fs, d);
    return fs->pc - 1;
}

static int add_k(FuncState *fs, const Value *v) {
    lua_State *L = fs->ls->L;
    Value key = *v;
    if (v->t == T_FLT) { // keep 1 and 1.0 apart, and NaN out of the map
        if (v->u.n != v->u.n) goto add;
        lua_Integer i;
        if (flt_to_int(v->u.n, &i)) goto add;
    }
    {
        const Value *old = tab_get(fs->kmap, &key);
        if (old->t == T_INT) return (int)old->u.i;
    }
add:
    if (fs->nk == fs->kcap) {
        int ncap = fs->kcap ? fs->kcap * 2 : 16;
        fs->f->k = lrealloc(L, fs->f->k, fs->kcap * sizeof(Value), ncap * sizeof(Value));
        fs->kcap = ncap;
    }
    fs->f->k[fs->nk] = *v;
    if (!(v->t == T_FLT && (v->u.n != v->u.n))) {
        lua_Integer dummy;
        if (!(v->t == T_FLT && flt_to_int(v->u.n, &dummy))) {
            Value idx;
            setint(&idx, fs->nk);
            tab_set(L, fs->kmap, &key, &idx);
        }
    }
    return fs->nk++;
}

static int str_k(FuncState *fs, String *s) {
    Value v;
    setstr(&v, s);
    return add_k(fs, &v);
}

static int jump(FuncState *fs, int op) { // emits a jump to be patched; returns its pc
    int d = (op == OP_JMP) ? 0 : (op == OP_JMPF || op == OP_JMPT) ? -1 : 0;
    return emit(fs, MK_A(op, JOFF), d);
}

static void patch_to(FuncState *fs, int pc, int target) {
    int off = target - (pc + 1);
    if (off + JOFF < 0 || off + JOFF > MAXA) syntax_error(fs->ls, "control structure too long");
    fs->f->code[pc] = MK_A(OP(fs->f->code[pc]), off + JOFF);
}

static void patch_here(FuncState *fs, int pc) { patch_to(fs, pc, fs->pc); }

static void emit_jump_back(FuncState *fs, int target) {
    int pc = emit(fs, MK_A(OP_JMP, JOFF), 0);
    patch_to(fs, pc, target);
}

// --- expressions -----------------------------------------------------------------------------

enum {
    E_VOID, E_NIL, E_TRUE, E_FALSE, E_K, E_INT, E_LOCAL, E_UPVAL, E_GLOBAL, E_INDEXED,
    E_FIELD, E_CALL, E_VARARG, E_PUSHED
};

typedef struct ExpDesc {
    int k;
    int info;    // E_K: constant; E_INT: value (small); E_LOCAL: slot; E_UPVAL: index;
                 // E_GLOBAL: name constant; E_FIELD: key constant; E_CALL/E_VARARG: pc;
                 // E_INDEXED: slot of the table
    int aux;     // E_GLOBAL: _ENV upvalue; E_LOCAL: variable index
    int32_t name; // what the value is called, for error messages
    lua_Integer ival;
} ExpDesc;

static void init_exp(ExpDesc *e, int k, int info) {
    e->k = k;
    e->info = info;
    e->aux = 0;
    e->name = -1;
}

static void discharge(FuncState *fs, ExpDesc *e) {
    switch (e->k) {
    case E_VOID: return;
    case E_NIL: emit(fs, MK_A(OP_LOADNIL, 1), 1); break;
    case E_TRUE: emit(fs, MK_A(OP_LOADTRUE, 0), 1); break;
    case E_FALSE: emit(fs, MK_A(OP_LOADFALSE, 0), 1); break;
    case E_K: emit(fs, MK_A(OP_LOADK, e->info), 1); break;
    case E_INT: {
        if (e->ival >= -JOFF && e->ival < JOFF) emit(fs, MK_A(OP_LOADI, (uint32_t)(e->ival + JOFF)), 1);
        else {
            Value v;
            setint(&v, e->ival);
            emit(fs, MK_A(OP_LOADK, add_k(fs, &v)), 1);
        }
        break;
    }
    case E_LOCAL: emit(fs, MK_A(OP_GETLOCAL, e->info), 1); break;
    case E_UPVAL: emit(fs, MK_A(OP_GETUPVAL, e->info), 1); break;
    case E_GLOBAL:
        if (e->info <= MAX12 && e->aux <= MAX12) emit(fs, MK_AB(OP_GETTABUP, e->aux, e->info), 1);
        else {
            emit(fs, MK_A(OP_GETUPVAL, e->aux), 1);
            emit(fs, MK_A(OP_GETFIELD, e->info), 0);
        }
        break;
    case E_INDEXED: emit_named(fs, MK_A(OP_GETTABLE, 0), -1, e->aux, -1); break;
    case E_FIELD: emit_named(fs, MK_A(OP_GETFIELD, e->info), 0, e->aux, -1); break;
    case E_CALL:
    case E_VARARG:
    case E_PUSHED: break; // already there (one value)
    }
    e->k = E_PUSHED;
}

static void set_multret(FuncState *fs, ExpDesc *e) {
    uint32_t *ins = &fs->f->code[e->info];
    if (e->k == E_CALL) {
        *ins = MK_AB(OP_CALL, ARG_A12(*ins), 0);
        adjdepth(fs, -1); // counted as one value; the real count is only known at run time
    } else if (e->k == E_VARARG) {
        *ins = MK_A(OP_VARARG, 0);
        adjdepth(fs, -1);
    }
}

static void set_returns(FuncState *fs, ExpDesc *e, int n) { // n >= 0
    uint32_t *ins = &fs->f->code[e->info];
    if (e->k == E_CALL) *ins = MK_AB(OP_CALL, ARG_A12(*ins), n + 1);
    else *ins = MK_A(OP_VARARG, n + 1);
    adjdepth(fs, n - 1);
}

static int hasmultret(int k) { return k == E_CALL || k == E_VARARG; }

// --- variables -------------------------------------------------------------------------------

static void check(LexState *ls, int c) {
    if (ls->t.tok != c) {
        char b[40], msg[64];
        snprintf(msg, sizeof msg, "%s expected", tok2str(ls, c, b));
        syntax_error(ls, msg);
    }
}

static void checknext(LexState *ls, int c) {
    check(ls, c);
    next_token(ls);
}

static int testnext(LexState *ls, int c) {
    if (ls->t.tok == c) {
        next_token(ls);
        return 1;
    }
    return 0;
}

static void check_match(LexState *ls, int what, int who, int where) {
    if (!testnext(ls, what)) {
        if (where == ls->line) {
            char b[40], msg[64];
            snprintf(msg, sizeof msg, "%s expected", tok2str(ls, what, b));
            syntax_error(ls, msg);
        } else {
            char b1[40], b2[40], msg[128];
            snprintf(msg, sizeof msg, "%s expected (to close %s at line %d)", tok2str(ls, what, b1),
                     tok2str(ls, who, b2), where);
            syntax_error(ls, msg);
        }
    }
}

static String *str_checkname(LexState *ls) {
    check(ls, TK_NAME);
    String *s = strv(&ls->t.v);
    next_token(ls);
    return s;
}

static int new_localvar(LexState *ls, String *name) {
    FuncState *fs = ls->fs;
    lua_State *L = ls->L;
    if (ls->nvars - fs->firstlocal >= 200) syntax_error(ls, "too many local variables");
    if (ls->nvars == ls->varcap) {
        int ncap = ls->varcap ? ls->varcap * 2 : 32;
        ls->vars = lrealloc(L, ls->vars, ls->varcap * sizeof(VarDesc), ncap * sizeof(VarDesc));
        ls->varcap = ncap;
    }
    VarDesc *v = &ls->vars[ls->nvars++];
    v->name = name;
    v->kind = 0;
    v->slot = -1;
    v->locidx = -1;
    return ls->nvars - 1;
}

static VarDesc *getlocvar(FuncState *fs, int i) { return &fs->ls->vars[fs->firstlocal + i]; }

static void activate_vars(FuncState *fs, int n) { // the next n declared become visible
    lua_State *L = fs->ls->L;
    Proto *f = fs->f;
    for (int i = 0; i < n; i++) {
        VarDesc *v = getlocvar(fs, fs->nactvar);
        v->slot = fs->nactvar;
        if (fs->nloc == fs->loccap) {
            int ncap = fs->loccap ? fs->loccap * 2 : 16;
            f->locs = lrealloc(L, f->locs, fs->loccap * sizeof(LocVar), ncap * sizeof(LocVar));
            fs->loccap = ncap;
        }
        f->locs[fs->nloc].name = v->name;
        f->locs[fs->nloc].startpc = fs->pc;
        f->locs[fs->nloc].endpc = -1;
        v->locidx = fs->nloc++;
        fs->nactvar++;
    }
}

static void remove_vars(FuncState *fs, int tolevel) {
    LexState *ls = fs->ls;
    while (fs->nactvar > tolevel) {
        VarDesc *v = getlocvar(fs, --fs->nactvar);
        if (v->locidx >= 0) fs->f->locs[v->locidx].endpc = fs->pc;
    }
    ls->nvars = fs->firstlocal + fs->nactvar;
}

static int search_upvalue(FuncState *fs, String *name) {
    for (int i = 0; i < fs->nup; i++)
        if (fs->upnames[i] == name) return i;
    return -1;
}

static int new_upvalue(FuncState *fs, String *name, int instack, int idx, int kind) {
    if (fs->nup >= 255) syntax_error(fs->ls, "too many upvalues");
    fs->upnames[fs->nup] = name;
    fs->upinstack[fs->nup] = (uint8_t)instack;
    fs->upidx[fs->nup] = (uint8_t)idx;
    fs->upkind[fs->nup] = (uint8_t)kind;
    return fs->nup++;
}

static int search_var(FuncState *fs, String *n, ExpDesc *e) {
    for (int i = fs->nactvar - 1; i >= 0; i--) {
        VarDesc *v = getlocvar(fs, i);
        if (v->name == n) {
            init_exp(e, E_LOCAL, v->slot);
            e->aux = i;
            return 1;
        }
    }
    return 0;
}

static void mark_block_captured(FuncState *fs, int level) { (void)fs; (void)level; }

// finds name in fs and its enclosing functions
static void singlevaraux(FuncState *fs, String *n, ExpDesc *e, int base) {
    if (!fs) {
        init_exp(e, E_VOID, 0);
        return;
    }
    if (search_var(fs, n, e)) {
        if (!base) mark_block_captured(fs, e->info);
        return;
    }
    int idx = search_upvalue(fs, n);
    if (idx < 0) {
        singlevaraux(fs->prev, n, e, 0);
        if (e->k == E_VOID) return;
        if (e->k == E_LOCAL) {
            int kind = getlocvar(fs->prev, e->aux)->kind;
            idx = new_upvalue(fs, n, 1, e->info, kind);
        } else idx = new_upvalue(fs, n, 0, e->info, e->aux);
    }
    init_exp(e, E_UPVAL, idx);
    e->aux = fs->upkind[idx];
}

static void singlevar(LexState *ls, ExpDesc *e) {
    String *name = str_checkname(ls);
    FuncState *fs = ls->fs;
    singlevaraux(fs, name, e, 1);
    if (e->k == E_LOCAL) {
        e->name = NAMEINFO(NK_LOCAL, str_k(fs, name));
        return;
    }
    if (e->k == E_UPVAL) {
        e->name = NAMEINFO(NK_UPVAL, str_k(fs, name));
        return;
    }
    // a global: _ENV.name
    ExpDesc env;
    singlevaraux(fs, ls->envname, &env, 1);
    int k = str_k(fs, name);
    if (env.k == E_UPVAL) {
        init_exp(e, E_GLOBAL, k);
        e->aux = env.info;
    } else { // _ENV is a local
        discharge(fs, &env);
        init_exp(e, E_FIELD, k);
        e->aux = -1;
    }
    e->name = NAMEINFO(NK_GLOBAL, k);
}

// --- blocks, labels and gotos ----------------------------------------------------------------

static void enter_block(FuncState *fs, BlockCnt *bl, int isloop) {
    bl->isloop = isloop;
    bl->nactvar = fs->nactvar;
    bl->firstlabel = fs->ls->nlabels;
    bl->firstgoto = fs->ls->ngotos;
    bl->breaks = fs->nbreak;
    bl->insidetbc = fs->bl ? fs->bl->insidetbc : 0;
    bl->prev = fs->bl;
    fs->bl = bl;
}

static String *str_of(LexState *ls, const char *s) { return str_newz(ls->L, s); }

static _Noreturn void undef_goto(LexState *ls, LabelDesc *g) {
    char msg[200];
    snprintf(msg, sizeof msg, "no visible label '%s' for <goto> at line %d", g->name->s, g->line);
    char id[80];
    chunkid(id, ls->chunkname, sizeof id);
    lua_pushfstr(ls->L, "%s:%d: %s", id, g->line, msg);
    lua_throw(ls->L, ST_ERRSYNTAX);
}

static void solve_goto(LexState *ls, int gi, LabelDesc *lb) {
    LabelDesc *g = &ls->gotos[gi];
    FuncState *fs = ls->fs;
    if (g->nactvar < lb->nactvar) {
        VarDesc *v = getlocvar(fs, g->nactvar);
        char id[80], msg[200];
        chunkid(id, ls->chunkname, sizeof id);
        snprintf(msg, sizeof msg, "<goto %s> at line %d jumps into the scope of local '%s'", g->name->s,
                 g->line, v->name->s);
        lua_pushfstr(ls->L, "%s:%d: %s", id, g->line, msg);
        lua_throw(ls->L, ST_ERRSYNTAX);
    }
    fs->f->code[g->pc] = MK_A(OP_CLOSETOP, lb->nactvar);
    patch_to(fs, g->pc + 1, lb->pc);
    memmove(&ls->gotos[gi], &ls->gotos[gi + 1], (size_t)(ls->ngotos - gi - 1) * sizeof(LabelDesc));
    ls->ngotos--;
}

static void leave_block(FuncState *fs, int emit_close) {
    BlockCnt *bl = fs->bl;
    LexState *ls = fs->ls;
    if (emit_close && fs->nactvar > bl->nactvar) emit(fs, MK_A(OP_CLOSETOP, bl->nactvar), 0);
    if (bl->isloop) { // breaks jump here
        for (int i = bl->breaks; i < fs->nbreak; i++) patch_here(fs, fs->breaklist[i]);
        fs->nbreak = bl->breaks;
    }
    int ending = fs->nactvar;
    (void)ending;
    remove_vars(fs, bl->nactvar);
    fs->depth = fs->nactvar;
    ls->nlabels = bl->firstlabel;
    // pending gotos move out: they now leave this block's locals too
    for (int i = bl->firstgoto; i < ls->ngotos; i++)
        if (ls->gotos[i].nactvar > bl->nactvar) ls->gotos[i].nactvar = bl->nactvar;
    fs->bl = bl->prev;
    if (!bl->prev && ls->ngotos > bl->firstgoto) undef_goto(ls, &ls->gotos[bl->firstgoto]);
}

static void new_goto(LexState *ls, String *name, int line) {
    FuncState *fs = ls->fs;
    // a visible label: backward jump
    for (int i = fs->firstlabel; i < ls->nlabels; i++) {
        LabelDesc *lb = &ls->labels[i];
        if (lb->name == name) {
            emit(fs, MK_A(OP_CLOSETOP, lb->nactvar), 0);
            emit_jump_back(fs, lb->pc);
            return;
        }
    }
    if (ls->ngotos == ls->gotocap) {
        int ncap = ls->gotocap ? ls->gotocap * 2 : 16;
        ls->gotos = lrealloc(ls->L, ls->gotos, ls->gotocap * sizeof(LabelDesc), ncap * sizeof(LabelDesc));
        ls->gotocap = ncap;
    }
    LabelDesc *g = &ls->gotos[ls->ngotos++];
    g->name = name;
    g->line = line;
    g->nactvar = fs->nactvar;
    g->pc = emit(fs, MK_A(OP_CLOSETOP, fs->nactvar), 0);
    jump(fs, OP_JMP);
}

static int block_follow(LexState *ls, int withuntil) {
    switch (ls->t.tok) {
    case TK_ELSE:
    case TK_ELSEIF:
    case TK_END:
    case TK_EOS: return 1;
    case TK_UNTIL: return withuntil;
    default: return 0;
    }
}

static void statement(LexState *ls);

static void label_stat(LexState *ls, String *name, int line) {
    FuncState *fs = ls->fs;
    for (int i = fs->firstlabel; i < ls->nlabels; i++)
        if (ls->labels[i].name == name) {
            char id[80], msg[200];
            chunkid(id, ls->chunkname, sizeof id);
            snprintf(msg, sizeof msg, "label '%s' already defined on line %d", name->s, ls->labels[i].line);
            lua_pushfstr(ls->L, "%s:%d: %s", id, line, msg);
            lua_throw(ls->L, ST_ERRSYNTAX);
        }
    checknext(ls, TK_DBCOLON);
    if (ls->nlabels == ls->labelcap) {
        int ncap = ls->labelcap ? ls->labelcap * 2 : 16;
        ls->labels = lrealloc(ls->L, ls->labels, ls->labelcap * sizeof(LabelDesc), ncap * sizeof(LabelDesc));
        ls->labelcap = ncap;
    }
    int li = ls->nlabels++;
    ls->labels[li].name = name;
    ls->labels[li].line = line;
    ls->labels[li].pc = fs->pc;
    ls->labels[li].nactvar = fs->nactvar;
    // other no-op statements (labels emit no code): a label at the end of its block counts as
    // outside the block's locals
    while (ls->t.tok == ';' || ls->t.tok == TK_DBCOLON) statement(ls);
    if (block_follow(ls, 0)) ls->labels[li].nactvar = fs->bl->nactvar;
    LabelDesc copy = ls->labels[li];
    for (int i = fs->bl->firstgoto; i < ls->ngotos;) {
        if (ls->gotos[i].name == name) solve_goto(ls, i, &copy);
        else i++;
    }
}

// --- functions -------------------------------------------------------------------------------

static void open_func(LexState *ls, FuncState *fs, BlockCnt *bl) {
    lua_State *L = ls->L;
    memset(fs, 0, sizeof *fs);
    fs->prev = ls->fs;
    fs->ls = ls;
    ls->fs = fs;
    fs->f = proto_new(L);
    fs->f->source = ls->source;
    fs->kmap = tab_new(L, 0, 0);
    // keep the new proto and its constant map reachable (through the cache table)
    Value key, val;
    setgc(&key, T_PROTO, fs->f);
    (void)key;
    settab(&val, fs->kmap);
    tab_setint(L, ls->kcache, tab_len(ls->kcache) + 1, &val);
    fs->firstlocal = ls->nvars;
    fs->firstlabel = ls->nlabels;
    enter_block(fs, bl, 0);
}

static Proto *close_func(LexState *ls) {
    FuncState *fs = ls->fs;
    lua_State *L = ls->L;
    Proto *f = fs->f;
    emit(fs, MK_A(OP_RETURN, fs->nactvar), 0);
    leave_block(fs, 0);
    // trim the arrays
    f->code = lrealloc(L, f->code, fs->codecap * sizeof(uint32_t), fs->pc * sizeof(uint32_t));
    f->lines = lrealloc(L, f->lines, fs->codecap * sizeof(int), fs->pc * sizeof(int));
    f->names = lrealloc(L, f->names, fs->codecap * 2 * sizeof(int32_t), fs->pc * 2 * sizeof(int32_t));
    f->ncode = fs->pc;
    f->k = lrealloc(L, f->k, fs->kcap * sizeof(Value), fs->nk * sizeof(Value));
    f->nk = fs->nk;
    f->p = lrealloc(L, f->p, fs->pcap * sizeof(Proto *), fs->np * sizeof(Proto *));
    f->np = fs->np;
    f->locs = lrealloc(L, f->locs, fs->loccap * sizeof(LocVar), fs->nloc * sizeof(LocVar));
    f->nloc = fs->nloc;
    f->nup = (uint8_t)fs->nup;
    f->upv_instack = lmalloc(L, fs->nup ? fs->nup : 1);
    f->upv_idx = lmalloc(L, fs->nup ? fs->nup : 1);
    f->upv_names = lmalloc(L, (fs->nup ? fs->nup : 1) * sizeof(String *));
    if (!fs->nup) { // lmalloc'd 1 byte placeholders; keep sizes consistent for lfree
        lfree(L, f->upv_instack, 1);
        lfree(L, f->upv_idx, 1);
        lfree(L, f->upv_names, sizeof(String *));
        f->upv_instack = f->upv_idx = NULL;
        f->upv_names = NULL;
    }
    for (int i = 0; i < fs->nup; i++) {
        f->upv_instack[i] = fs->upinstack[i];
        f->upv_idx[i] = fs->upidx[i];
        f->upv_names[i] = fs->upnames[i];
    }
    f->lastline = ls->line;
    lfree(L, fs->breaklist, fs->breakcap * sizeof(int));
    ls->fs = fs->prev;
    return f;
}

static void add_proto(FuncState *fs, Proto *p) {
    lua_State *L = fs->ls->L;
    if (fs->np == fs->pcap) {
        int ncap = fs->pcap ? fs->pcap * 2 : 4;
        fs->f->p = lrealloc(L, fs->f->p, fs->pcap * sizeof(Proto *), ncap * sizeof(Proto *));
        fs->pcap = ncap;
    }
    fs->f->p[fs->np++] = p;
}

static void expr(LexState *ls, ExpDesc *e);
static void block(LexState *ls);

static void body(LexState *ls, ExpDesc *e, int ismethod, int line) {
    FuncState nfs;
    BlockCnt bl;
    open_func(ls, &nfs, &bl);
    nfs.f->linedefined = line;
    if (ismethod) {
        new_localvar(ls, str_of(ls, "self"));
        activate_vars(&nfs, 1);
    }
    checknext(ls, '(');
    int nparams = ismethod;
    if (ls->t.tok != ')') {
        do {
            if (ls->t.tok == TK_NAME) {
                new_localvar(ls, str_checkname(ls));
                activate_vars(&nfs, 1);
                nparams++;
            } else if (ls->t.tok == TK_DOTS) {
                next_token(ls);
                nfs.f->vararg = 1;
                break;
            } else syntax_error(ls, "<name> expected");
        } while (testnext(ls, ','));
    }
    nfs.f->nparams = (uint8_t)nparams;
    nfs.depth = nfs.nactvar;
    if (nfs.depth > nfs.f->maxstack) nfs.f->maxstack = nfs.depth;
    checknext(ls, ')');
    block(ls);
    nfs.f->lastline = ls->line;
    check_match(ls, TK_END, TK_FUNCTION, line);
    Proto *p = close_func(ls);
    FuncState *fs = ls->fs;
    add_proto(fs, p);
    emit(fs, MK_A(OP_CLOSURE, fs->np - 1), 1);
    init_exp(e, E_PUSHED, 0);
}

// --- expressions (continued) -----------------------------------------------------------------

static int explist(LexState *ls, ExpDesc *e) {
    int n = 1;
    expr(ls, e);
    while (testnext(ls, ',')) {
        discharge(ls->fs, e);
        expr(ls, e);
        n++;
    }
    return n;
}

static void funcargs(LexState *ls, ExpDesc *f, int line, int funcslot) {
    FuncState *fs = ls->fs;
    ExpDesc args;
    switch (ls->t.tok) {
    case '(':
        next_token(ls);
        if (ls->t.tok == ')') init_exp(&args, E_VOID, 0);
        else {
            explist(ls, &args);
            if (hasmultret(args.k)) set_multret(fs, &args);
            else discharge(fs, &args);
        }
        check_match(ls, ')', '(', line);
        break;
    case '{': {
        void constructor(LexState * ls, ExpDesc * t);
        constructor(ls, &args);
        break;
    }
    case TK_STRING:
        init_exp(&args, E_K, str_k(fs, strv(&ls->t.v)));
        discharge(fs, &args);
        next_token(ls);
        break;
    default: syntax_error(ls, "function arguments expected");
    }
    ls->lastline = line;
    int pc = emit_named(fs, MK_AB(OP_CALL, funcslot, 2), 0, f->name, -1);
    fs->depth = funcslot + 1;
    if (fs->depth > fs->f->maxstack) fs->f->maxstack = fs->depth;
    init_exp(f, E_CALL, pc);
}

void constructor(LexState *ls, ExpDesc *t) {
    FuncState *fs = ls->fs;
    int line = ls->line;
    int tslot = fs->depth;
    int pc = emit(fs, MK_AB(OP_NEWTABLE, 0, 0), 1);
    int narr = 0, nhash = 0, pending = 0;
    lua_Integer next_index = 1;
    checknext(ls, '{');
    ExpDesc last;
    init_exp(&last, E_VOID, 0);
    while (ls->t.tok != '}') {
        if (last.k != E_VOID) { // close the previous list item
            discharge(fs, &last);
            init_exp(&last, E_VOID, 0);
            pending++;
            if (pending == 50) {
                emit(fs, MK_AB(OP_SETLIST, tslot, pending), -pending);
                emit(fs, (uint32_t)next_index, 0);
                next_index += pending;
                pending = 0;
            }
        }
        if (ls->t.tok == TK_NAME && lookahead(ls) == '=') {
            ExpDesc k, v;
            init_exp(&k, E_K, str_k(fs, strv(&ls->t.v)));
            next_token(ls);
            checknext(ls, '=');
            discharge(fs, &k);
            expr(ls, &v);
            discharge(fs, &v);
            emit(fs, MK_A(OP_SETINDEXT, tslot), -2);
            nhash++;
        } else if (ls->t.tok == '[') {
            ExpDesc k, v;
            next_token(ls);
            expr(ls, &k);
            discharge(fs, &k);
            checknext(ls, ']');
            checknext(ls, '=');
            expr(ls, &v);
            discharge(fs, &v);
            emit(fs, MK_A(OP_SETINDEXT, tslot), -2);
            nhash++;
        } else {
            expr(ls, &last);
            narr++;
        }
        if (!testnext(ls, ',') && !testnext(ls, ';')) break;
    }
    check_match(ls, '}', '{', line);
    if (last.k != E_VOID) {
        if (hasmultret(last.k)) {
            set_multret(fs, &last);
            emit(fs, MK_AB(OP_SETLIST, tslot, 0), 0);
            emit(fs, (uint32_t)next_index, 0);
            narr--;
            fs->depth = tslot + 1;
            pending = 0;
        } else {
            discharge(fs, &last);
            pending++;
        }
    }
    if (pending) {
        emit(fs, MK_AB(OP_SETLIST, tslot, pending), -pending);
        emit(fs, (uint32_t)next_index, 0);
    }
    fs->f->code[pc] = MK_AB(OP_NEWTABLE, narr > MAX12 ? MAX12 : narr, nhash > MAX12 ? MAX12 : nhash);
    init_exp(t, E_PUSHED, 0);
}

static void primaryexp(LexState *ls, ExpDesc *e) {
    switch (ls->t.tok) {
    case '(': {
        int line = ls->line;
        next_token(ls);
        expr(ls, e);
        check_match(ls, ')', '(', line);
        discharge(ls->fs, e); // (f()) is one value
        e->name = -1;
        return;
    }
    case TK_NAME: singlevar(ls, e); return;
    default: syntax_error(ls, "unexpected symbol");
    }
}

static void field_key(FuncState *fs, ExpDesc *e, String *key) { // e becomes e.key
    discharge(fs, e);
    int k = str_k(fs, key);
    int32_t objname = e->name;
    init_exp(e, E_FIELD, k);
    e->aux = objname;
    e->name = NAMEINFO(NK_FIELD, k);
}

static void suffixedexp(LexState *ls, ExpDesc *e) {
    FuncState *fs = ls->fs;
    int line = ls->line;
    primaryexp(ls, e);
    for (;;) {
        switch (ls->t.tok) {
        case '.': {
            next_token(ls);
            String *key = str_checkname(ls);
            field_key(fs, e, key);
            break;
        }
        case '[': {
            discharge(fs, e);
            int32_t objname = e->name;
            next_token(ls);
            ExpDesc k;
            expr(ls, &k);
            int32_t keyname = -1;
            if (k.k == E_K && fs->f->k[k.info].t == T_STR) keyname = NAMEINFO(NK_FIELD, k.info);
            discharge(fs, &k);
            checknext(ls, ']');
            init_exp(e, E_INDEXED, fs->depth - 2);
            e->aux = objname;
            e->name = keyname;
            break;
        }
        case ':': {
            next_token(ls);
            String *key = str_checkname(ls);
            discharge(fs, e);
            int k = str_k(fs, key);
            int funcslot = fs->depth - 1;
            emit_named(fs, MK_A(OP_SELF, k), 1, e->name, -1);
            e->name = NAMEINFO(NK_METHOD, k);
            funcargs(ls, e, line, funcslot);
            break;
        }
        case '(':
        case TK_STRING:
        case '{': {
            discharge(fs, e);
            funcargs(ls, e, line, fs->depth - 1);
            break;
        }
        default: return;
        }
    }
}

static void simpleexp(LexState *ls, ExpDesc *e) {
    FuncState *fs = ls->fs;
    switch (ls->t.tok) {
    case TK_FLT: init_exp(e, E_K, add_k(fs, &ls->t.v)); break;
    case TK_INT:
        init_exp(e, E_INT, 0);
        e->ival = ls->t.v.u.i;
        break;
    case TK_STRING: init_exp(e, E_K, str_k(fs, strv(&ls->t.v))); break;
    case TK_NIL: init_exp(e, E_NIL, 0); break;
    case TK_TRUE: init_exp(e, E_TRUE, 0); break;
    case TK_FALSE: init_exp(e, E_FALSE, 0); break;
    case TK_DOTS:
        if (!fs->f->vararg) syntax_error(ls, "cannot use '...' outside a vararg function");
        init_exp(e, E_VARARG, emit(fs, MK_A(OP_VARARG, 2), 1));
        break;
    case '{': constructor(ls, e); return;
    case TK_FUNCTION: {
        int line = ls->line;
        next_token(ls);
        body(ls, e, 0, line);
        return;
    }
    default: suffixedexp(ls, e); return;
    }
    next_token(ls);
}

enum {
    OPR_ADD, OPR_SUB, OPR_MUL, OPR_MOD, OPR_POW, OPR_DIV, OPR_IDIV,
    OPR_BAND, OPR_BOR, OPR_BXOR, OPR_SHL, OPR_SHR, OPR_CONCAT,
    OPR_EQ, OPR_LT, OPR_LE, OPR_NE, OPR_GT, OPR_GE, OPR_AND, OPR_OR, OPR_NOBINOPR
};

static int getbinopr(int op) {
    switch (op) {
    case '+': return OPR_ADD;
    case '-': return OPR_SUB;
    case '*': return OPR_MUL;
    case '%': return OPR_MOD;
    case '^': return OPR_POW;
    case '/': return OPR_DIV;
    case TK_IDIV: return OPR_IDIV;
    case '&': return OPR_BAND;
    case '|': return OPR_BOR;
    case '~': return OPR_BXOR;
    case TK_SHL: return OPR_SHL;
    case TK_SHR: return OPR_SHR;
    case TK_CONCAT: return OPR_CONCAT;
    case TK_NE: return OPR_NE;
    case TK_EQ: return OPR_EQ;
    case '<': return OPR_LT;
    case TK_LE: return OPR_LE;
    case '>': return OPR_GT;
    case TK_GE: return OPR_GE;
    case TK_AND: return OPR_AND;
    case TK_OR: return OPR_OR;
    default: return OPR_NOBINOPR;
    }
}

static const struct { uint8_t left, right; } priority[] = {
    {10, 10}, {10, 10}, {11, 11}, {11, 11}, {14, 13}, {11, 11}, {11, 11},
    {6, 6}, {4, 4}, {5, 5}, {7, 7}, {7, 7}, {9, 8},
    {3, 3}, {3, 3}, {3, 3}, {3, 3}, {3, 3}, {3, 3}, {2, 2}, {1, 1},
};
#define UNARY_PRIORITY 12

static const uint8_t binop_code[] = {
    OP_ADD, OP_SUB, OP_MUL, OP_MOD, OP_POW, OP_DIV, OP_IDIV,
    OP_BAND, OP_BOR, OP_BXOR, OP_SHL, OP_SHR, OP_CONCAT,
    OP_EQ, OP_LT, OP_LE, OP_NE, OP_GT, OP_GE,
};

// constant folding: only for numbers, and never if it would raise an error or make a NaN/-0
static int fold_unary(FuncState *fs, int op, ExpDesc *e) {
    if (op == '-') {
        if (e->k == E_INT) {
            e->ival = (lua_Integer)(0u - (lua_Unsigned)e->ival);
            return 1;
        }
        if (e->k == E_K && fs->f->k[e->info].t == T_FLT) {
            double d = -fs->f->k[e->info].u.n;
            if (d != d || d == 0) return 0;
            Value v;
            setflt(&v, d);
            e->info = add_k(fs, &v);
            return 1;
        }
    }
    return 0;
}

static int subexpr(LexState *ls, ExpDesc *e, int limit);

static void unary(LexState *ls, ExpDesc *e, int op) {
    FuncState *fs = ls->fs;
    int line = ls->line;
    next_token(ls);
    subexpr(ls, e, UNARY_PRIORITY);
    if (fold_unary(fs, op, e)) return;
    int32_t nm = e->name;
    discharge(fs, e);
    ls->lastline = line;
    int code = op == '-' ? OP_UNM : op == '~' ? OP_BNOT : op == TK_NOT ? OP_NOT : OP_LEN;
    emit_named(fs, MK_A(code, 0), 0, nm, -1);
    init_exp(e, E_PUSHED, 0);
}

static int subexpr(LexState *ls, ExpDesc *e, int limit) {
    FuncState *fs = ls->fs;
    int tok = ls->t.tok;
    if (tok == TK_NOT || tok == '-' || tok == '#' || tok == '~') unary(ls, e, tok);
    else simpleexp(ls, e);
    int op = getbinopr(ls->t.tok);
    while (op != OPR_NOBINOPR && priority[op].left > limit) {
        int line = ls->line;
        next_token(ls);
        if (op == OPR_AND || op == OPR_OR) {
            discharge(fs, e);
            int j = jump(fs, op == OPR_AND ? OP_JMPFK : OP_JMPTK);
            adjdepth(fs, -1); // the value is dropped when it falls through
            ExpDesc e2;
            int nextop = subexpr(ls, &e2, priority[op].right);
            discharge(fs, &e2);
            patch_here(fs, j);
            init_exp(e, E_PUSHED, 0);
            op = nextop;
            continue;
        }
        int32_t n1 = e->name;
        if (op == OPR_CONCAT) { // a .. b .. c: one CONCAT for the whole chain
            discharge(fs, e);
            int n = 1;
            ExpDesc e2;
            int nextop;
            for (;;) {
                nextop = subexpr(ls, &e2, priority[OPR_CONCAT].right == 8 ? 9 - 1 + 1 : 8);
                (void)0;
                break;
            }
            discharge(fs, &e2);
            n++;
            // flatten a right-nested CONCAT just emitted
            if (fs->pc > 0 && OP(fs->f->code[fs->pc - 1]) == OP_CONCAT && e2.k == E_PUSHED &&
                fs->f->code[fs->pc - 1] >> 8 >= 2 && fs->lastclosetop != fs->pc) {
                uint32_t prev = fs->f->code[fs->pc - 1];
                if (fs->f->lines[fs->pc - 1] == line || 1) {
                    n += (int)ARG_A(prev) - 1;
                    fs->pc--;
                }
            }
            ls->lastline = line;
            emit(fs, MK_A(OP_CONCAT, n), -(n - 1));
            init_exp(e, E_PUSHED, 0);
            op = nextop;
            continue;
        }
        discharge(fs, e);
        ExpDesc e2;
        int nextop = subexpr(ls, &e2, priority[op].right);
        int32_t n2 = e2.name;
        discharge(fs, &e2);
        ls->lastline = line;
        emit_named(fs, MK_A(binop_code[op], 0), -1, n1, n2);
        init_exp(e, E_PUSHED, 0);
        op = nextop;
    }
    return op;
}

static void expr(LexState *ls, ExpDesc *e) { subexpr(ls, e, 0); }

// --- statements ------------------------------------------------------------------------------

static void block(LexState *ls) {
    FuncState *fs = ls->fs;
    BlockCnt bl;
    enter_block(fs, &bl, 0);
    while (!block_follow(ls, 1)) {
        if (ls->t.tok == TK_RETURN) {
            statement(ls);
            break;
        }
        statement(ls);
    }
    leave_block(fs, 1);
}

typedef struct LHS {
    struct LHS *prev;
    ExpDesc v;
} LHS;

static void check_readonly(LexState *ls, ExpDesc *e) {
    FuncState *fs = ls->fs;
    String *name = NULL;
    if (e->k == E_LOCAL) {
        VarDesc *v = getlocvar(fs, e->aux);
        if (v->kind) name = v->name;
    } else if (e->k == E_UPVAL) {
        if (fs->upkind[e->info]) name = fs->upnames[e->info];
    }
    if (name) {
        char id[80];
        chunkid(id, ls->chunkname, sizeof id);
        lua_pushfstr(ls->L, "%s:%d: attempt to assign to const variable '%s'", id, ls->line, name->s);
        lua_throw(ls->L, ST_ERRSYNTAX);
    }
}

// store the value on top into v (popping it)
static void store_var(FuncState *fs, ExpDesc *v) {
    switch (v->k) {
    case E_LOCAL: emit(fs, MK_A(OP_SETLOCAL, v->info), -1); break;
    case E_UPVAL: emit(fs, MK_A(OP_SETUPVAL, v->info), -1); break;
    case E_GLOBAL:
        if (v->info <= MAX12 && v->aux <= MAX12) emit(fs, MK_AB(OP_SETTABUP, v->aux, v->info), -1);
        else { // rare: many constants
            ExpDesc env;
            init_exp(&env, E_UPVAL, v->aux);
            // stack: value -> value env -> env value
            discharge(fs, &env);
            emit(fs, MK_A(OP_NOP, 0), 0);
            syntax_error(fs->ls, "too many constants");
        }
        break;
    case E_FIELD: emit_named(fs, MK_A(OP_SETFIELD, v->info), -2, v->aux, -1); break;
    case E_INDEXED: emit_named(fs, MK_A(OP_SETTABLE, 0), -3, v->aux, -1); break;
    }
}

// makes a table target of a multiple assignment indexable from a known slot
static void lhs_fix(FuncState *fs, ExpDesc *v) {
    if (v->k == E_FIELD) {
        ExpDesc k;
        init_exp(&k, E_K, v->info);
        discharge(fs, &k);
        v->k = E_INDEXED;
        v->info = fs->depth - 2;
    } else if (v->k == E_GLOBAL && (v->info > MAX12 || v->aux > MAX12)) {
        syntax_error(fs->ls, "too many constants");
    }
}

static void adjust_assign(LexState *ls, int nvars, int nexps, ExpDesc *e) {
    FuncState *fs = ls->fs;
    int needed = nvars - nexps;
    if (hasmultret(e->k)) {
        int extra = needed + 1;
        if (extra < 0) extra = 0;
        set_returns(fs, e, extra);
        if (needed < 0) emit(fs, MK_A(OP_POP, -needed), needed);
    } else {
        if (e->k != E_VOID) discharge(fs, e);
        if (needed > 0) emit(fs, MK_A(OP_LOADNIL, needed), needed);
        else if (needed < 0) emit(fs, MK_A(OP_POP, -needed), needed);
    }
}

static void rest_assign(LexState *ls, LHS *lh, int nvars) {
    FuncState *fs = ls->fs;
    check_readonly(ls, &lh->v);
    if (testnext(ls, ',')) {
        LHS nv;
        nv.prev = lh;
        suffixedexp(ls, &nv.v);
        if (nv.v.k == E_CALL || nv.v.k == E_PUSHED) syntax_error(ls, "syntax error");
        lhs_fix(fs, &nv.v);
        rest_assign(ls, &nv, nvars + 1);
        return;
    }
    checknext(ls, '=');
    ExpDesc e;
    int nexps = explist(ls, &e);
    if (nvars == 1 && nexps == 1) {
        // single assignment: the table/key (if any) are right below the value
        if (lh->v.k == E_INDEXED && !hasmultret(e.k)) {
            discharge(fs, &e);
            store_var(fs, &lh->v);
            return;
        }
    }
    adjust_assign(ls, nvars, nexps, &e);
    // values are on top, last variable's on top of all; store them in reverse
    int temps = 0;
    for (LHS *p = lh; p; p = p->prev) {
        ExpDesc *v = &p->v;
        if (v->k == E_INDEXED) {
            emit_named(fs, MK_A(OP_SETTABLEAT, v->info), -1, v->aux, -1);
            temps += 2;
        } else if (v->k == E_FIELD) { // only the single-variable case keeps fields
            store_var(fs, v);
        } else store_var(fs, v);
    }
    if (temps) emit(fs, MK_A(OP_POP, temps), -temps);
}

static void exprstat(LexState *ls) {
    FuncState *fs = ls->fs;
    LHS v;
    v.prev = NULL;
    suffixedexp(ls, &v.v);
    if (ls->t.tok == '=' || ls->t.tok == ',') {
        if (v.v.k == E_CALL || v.v.k == E_PUSHED) syntax_error(ls, "syntax error");
        if (ls->t.tok == ',') lhs_fix(fs, &v.v);
        rest_assign(ls, &v, 1);
    } else {
        if (v.v.k != E_CALL) syntax_error(ls, "syntax error");
        set_returns(fs, &v.v, 0);
    }
}

static void test_then_block(LexState *ls, int *escapes, int *nesc) {
    FuncState *fs = ls->fs;
    next_token(ls); // if / elseif
    ExpDesc c;
    expr(ls, &c);
    checknext(ls, TK_THEN);
    int jf;
    if (c.k == E_TRUE || c.k == E_K || c.k == E_INT) jf = -1; // always true
    else {
        discharge(fs, &c);
        jf = jump(fs, OP_JMPF);
    }
    block(ls);
    if (ls->t.tok == TK_ELSE || ls->t.tok == TK_ELSEIF) escapes[(*nesc)++] = jump(fs, OP_JMP);
    if (jf >= 0) patch_here(fs, jf);
}

static void if_stat(LexState *ls, int line) {
    int escapes[1024], nesc = 0;
    test_then_block(ls, escapes, &nesc);
    while (ls->t.tok == TK_ELSEIF) {
        if (nesc >= 1000) syntax_error(ls, "too many elseif");
        test_then_block(ls, escapes, &nesc);
    }
    if (testnext(ls, TK_ELSE)) block(ls);
    check_match(ls, TK_END, TK_IF, line);
    for (int i = 0; i < nesc; i++) patch_here(ls->fs, escapes[i]);
}

static void add_break(FuncState *fs, int pc) {
    if (fs->nbreak == fs->breakcap) {
        int ncap = fs->breakcap ? fs->breakcap * 2 : 8;
        fs->breaklist = lrealloc(fs->ls->L, fs->breaklist, fs->breakcap * sizeof(int), ncap * sizeof(int));
        fs->breakcap = ncap;
    }
    fs->breaklist[fs->nbreak++] = pc;
}

static void break_stat(LexState *ls, int line) {
    FuncState *fs = ls->fs;
    BlockCnt *bl = fs->bl;
    while (bl && !bl->isloop) bl = bl->prev;
    if (!bl) {
        char id[80];
        chunkid(id, ls->chunkname, sizeof id);
        lua_pushfstr(ls->L, "%s:%d: break outside loop at line %d", id, ls->line, line);
        lua_throw(ls->L, ST_ERRSYNTAX);
    }
    emit(fs, MK_A(OP_CLOSETOP, bl->nactvar), 0);
    add_break(fs, jump(fs, OP_JMP));
}

static void while_stat(LexState *ls, int line) {
    FuncState *fs = ls->fs;
    next_token(ls);
    int start = fs->pc;
    ExpDesc c;
    expr(ls, &c);
    discharge(fs, &c);
    int exit = jump(fs, OP_JMPF);
    checknext(ls, TK_DO);
    BlockCnt bl;
    enter_block(fs, &bl, 1);
    block(ls);
    emit_jump_back(fs, start);
    check_match(ls, TK_END, TK_WHILE, line);
    leave_block(fs, 1);
    patch_here(fs, exit);
}

static void repeat_stat(LexState *ls, int line) {
    FuncState *fs = ls->fs;
    int start = fs->pc;
    BlockCnt loop, scope;
    enter_block(fs, &loop, 1);
    enter_block(fs, &scope, 0);
    next_token(ls);
    while (!block_follow(ls, 1)) {
        if (ls->t.tok == TK_RETURN) {
            statement(ls);
            break;
        }
        statement(ls);
    }
    check_match(ls, TK_UNTIL, TK_REPEAT, line);
    ExpDesc c;
    expr(ls, &c);
    discharge(fs, &c);
    if (fs->nactvar > scope.nactvar) {
        int jf = jump(fs, OP_JMPF);
        emit(fs, MK_A(OP_CLOSETOP, scope.nactvar), 0);
        int jexit = jump(fs, OP_JMP);
        patch_here(fs, jf);
        emit(fs, MK_A(OP_CLOSETOP, scope.nactvar), 0);
        emit_jump_back(fs, start);
        patch_here(fs, jexit);
    } else {
        int jf = jump(fs, OP_JMPF);
        patch_to(fs, jf, start);
    }
    leave_block(fs, 0);
    leave_block(fs, 0);
}

static void fornum(LexState *ls, String *varname, int line) {
    FuncState *fs = ls->fs;
    int base = fs->nactvar;
    new_localvar(ls, str_of(ls, "(for state)"));
    new_localvar(ls, str_of(ls, "(for state)"));
    new_localvar(ls, str_of(ls, "(for state)"));
    new_localvar(ls, varname);
    checknext(ls, '=');
    ExpDesc e;
    expr(ls, &e);
    discharge(fs, &e);
    checknext(ls, ',');
    expr(ls, &e);
    discharge(fs, &e);
    if (testnext(ls, ',')) {
        expr(ls, &e);
        discharge(fs, &e);
    } else emit(fs, MK_A(OP_LOADI, JOFF + 1), 1);
    activate_vars(fs, 3);
    checknext(ls, TK_DO);
    ls->lastline = line;
    emit(fs, MK_A(OP_FORPREP, base), 0);
    int prep = emit(fs, MK_A(OP_EXTRAARG, JOFF), 0);
    int bodystart = fs->pc;
    BlockCnt bl;
    enter_block(fs, &bl, 0);
    activate_vars(fs, 1);
    adjdepth(fs, 1);
    block(ls);
    leave_block(fs, 1);
    ls->lastline = line;
    emit(fs, MK_A(OP_FORLOOP, base), 0);
    int loop = emit(fs, MK_A(OP_EXTRAARG, JOFF), 0);
    patch_to(fs, loop, bodystart);
    patch_here(fs, prep);
}

static void forlist(LexState *ls, String *first) {
    FuncState *fs = ls->fs;
    int base = fs->nactvar;
    new_localvar(ls, str_of(ls, "(for state)"));
    new_localvar(ls, str_of(ls, "(for state)"));
    new_localvar(ls, str_of(ls, "(for state)"));
    new_localvar(ls, first);
    int nvars = 1;
    while (testnext(ls, ',')) {
        new_localvar(ls, str_checkname(ls));
        nvars++;
    }
    checknext(ls, TK_IN);
    int line = ls->line;
    ExpDesc e;
    int nexps = explist(ls, &e);
    adjust_assign(ls, 3, nexps, &e);
    activate_vars(fs, 3);
    checknext(ls, TK_DO);
    int jcall = jump(fs, OP_JMP);
    int bodystart = fs->pc;
    BlockCnt bl;
    enter_block(fs, &bl, 0);
    activate_vars(fs, nvars);
    adjdepth(fs, nvars);
    block(ls);
    leave_block(fs, 1);
    patch_here(fs, jcall);
    ls->lastline = line;
    adjdepth(fs, 3); // the call's function and arguments
    adjdepth(fs, -3);
    emit(fs, MK_AB(OP_TFORCALL, base, nvars), 0);
    if (fs->depth + 3 > fs->f->maxstack) fs->f->maxstack = fs->depth + 3;
    if (base + 3 + nvars > fs->f->maxstack) fs->f->maxstack = base + 3 + nvars;
    emit(fs, MK_A(OP_TFORLOOP, base), 0);
    int loop = emit(fs, MK_A(OP_EXTRAARG, JOFF), 0);
    patch_to(fs, loop, bodystart);
}

static void for_stat(LexState *ls, int line) {
    FuncState *fs = ls->fs;
    BlockCnt bl;
    enter_block(fs, &bl, 1);
    next_token(ls);
    String *varname = str_checkname(ls);
    switch (ls->t.tok) {
    case '=': fornum(ls, varname, line); break;
    case ',':
    case TK_IN: forlist(ls, varname); break;
    default: syntax_error(ls, "'=' or 'in' expected");
    }
    check_match(ls, TK_END, TK_FOR, line);
    leave_block(fs, 1);
}

static void func_stat(LexState *ls, int line) {
    FuncState *fs = ls->fs;
    next_token(ls);
    ExpDesc v;
    singlevar(ls, &v);
    int ismethod = 0;
    while (ls->t.tok == '.') {
        next_token(ls);
        field_key(fs, &v, str_checkname(ls));
    }
    if (ls->t.tok == ':') {
        next_token(ls);
        field_key(fs, &v, str_checkname(ls));
        ismethod = 1;
    }
    check_readonly(ls, &v);
    ExpDesc b;
    body(ls, &b, ismethod, line);
    ls->lastline = line;
    store_var(fs, &v);
}

static void localfunc(LexState *ls) {
    FuncState *fs = ls->fs;
    new_localvar(ls, str_checkname(ls));
    activate_vars(fs, 1);
    ExpDesc b;
    body(ls, &b, 0, ls->line);
    // the closure was pushed right into the new variable's slot
}

static int getlocalattribute(LexState *ls) {
    if (testnext(ls, '<')) {
        String *a = str_checkname(ls);
        checknext(ls, '>');
        if (strcmp(a->s, "const") == 0) return 1;
        if (strcmp(a->s, "close") == 0) return 2;
        char msg[100];
        snprintf(msg, sizeof msg, "unknown attribute '%s'", a->s);
        syntax_error(ls, msg);
    }
    return 0;
}

static void local_stat(LexState *ls) {
    FuncState *fs = ls->fs;
    int nvars = 0, tbc = -1;
    int first = ls->nvars;
    do {
        int vi = new_localvar(ls, str_checkname(ls));
        int kind = getlocalattribute(ls);
        ls->vars[vi].kind = (uint8_t)kind;
        if (kind == 2) {
            if (tbc >= 0) syntax_error(ls, "multiple to-be-closed variables in local list");
            tbc = nvars;
        }
        nvars++;
    } while (testnext(ls, ','));
    ExpDesc e;
    int nexps;
    if (testnext(ls, '=')) nexps = explist(ls, &e);
    else {
        init_exp(&e, E_VOID, 0);
        nexps = 0;
    }
    adjust_assign(ls, nvars, nexps, &e);
    (void)first;
    int base = fs->nactvar;
    activate_vars(fs, nvars);
    if (tbc >= 0) {
        fs->bl->insidetbc = 1;
        emit(fs, MK_A(OP_TBC, base + tbc), 0);
    }
}

static void ret_stat(LexState *ls) {
    FuncState *fs = ls->fs;
    int first = fs->depth;
    if (block_follow(ls, 1) || ls->t.tok == ';') {
        emit(fs, MK_A(OP_RETURN, first), 0);
    } else {
        ExpDesc e;
        int n = explist(ls, &e);
        if (hasmultret(e.k)) {
            if (e.k == E_CALL && n == 1 && !fs->bl->insidetbc) {
                uint32_t ins = fs->f->code[e.info];
                fs->f->code[e.info] = MK_A(OP_TAILCALL, ARG_A12(ins));
                adjdepth(fs, -1);
                emit(fs, MK_A(OP_RETURN, first), 0);
            } else {
                set_multret(fs, &e);
                emit(fs, MK_A(OP_RETURN, first), 0);
            }
        } else {
            discharge(fs, &e);
            emit(fs, MK_A(OP_RETURN, first), 0);
        }
    }
    testnext(ls, ';');
    fs->depth = fs->nactvar;
}

static void statement(LexState *ls) {
    int line = ls->line;
    FuncState *fs = ls->fs;
    switch (ls->t.tok) {
    case ';': next_token(ls); break;
    case TK_IF: if_stat(ls, line); break;
    case TK_WHILE: while_stat(ls, line); break;
    case TK_DO:
        next_token(ls);
        block(ls);
        check_match(ls, TK_END, TK_DO, line);
        break;
    case TK_FOR: for_stat(ls, line); break;
    case TK_REPEAT: repeat_stat(ls, line); break;
    case TK_FUNCTION: func_stat(ls, line); break;
    case TK_LOCAL:
        next_token(ls);
        if (testnext(ls, TK_FUNCTION)) localfunc(ls);
        else local_stat(ls);
        break;
    case TK_DBCOLON: {
        next_token(ls);
        String *name = str_checkname(ls);
        label_stat(ls, name, line);
        break;
    }
    case TK_RETURN:
        next_token(ls);
        ret_stat(ls);
        break;
    case TK_BREAK:
        next_token(ls);
        break_stat(ls, line);
        break;
    case TK_GOTO: {
        next_token(ls);
        String *name = str_checkname(ls);
        new_goto(ls, name, line);
        break;
    }
    default: exprstat(ls); break;
    }
    fs->depth = fs->nactvar;
}

// --- entry -----------------------------------------------------------------------------------

Proto *lua_compile(lua_State *L, const char *src, size_t len, const char *chunkname) {
    static int reserved_done;
    (void)reserved_done;
    // mark the reserved words (fixed strings)
    for (int i = 0; i < NUM_RESERVED; i++) {
        String *s = str_newz(L, tokens[i]);
        s->reserved = (uint8_t)(i + 1);
        s->marked |= 2;
    }
    LexState ls;
    memset(&ls, 0, sizeof ls);
    ls.L = L;
    ls.src = ls.p = src;
    ls.end = src + len;
    ls.line = 1;
    ls.chunkname = chunkname;
    ls.ahead.tok = TK_EOS;
    ls.source = str_newz(L, chunkname);
    ls.envname = str_newz(L, "_ENV");
    L->G->gcstopped++;
    ls.kcache = tab_new(L, 0, 0);
    // skip a first line starting with '#'
    if (ls.p < ls.end && *ls.p == '#') {
        while (ls.p < ls.end && *ls.p != '\n') ls.p++;
    }
    ErrJmp ej;
    ej.prev = L->errjmp;
    L->errjmp = &ej;
    Proto *result = NULL;
    if (setjmp(ej.b) == 0) {
        FuncState fs;
        BlockCnt bl;
        open_func(&ls, &fs, &bl);
        fs.f->vararg = 1;
        new_upvalue(&fs, ls.envname, 1, 0, 0);
        next_token(&ls);
        while (!block_follow(&ls, 1)) {
            if (ls.t.tok == TK_RETURN) {
                statement(&ls);
                break;
            }
            statement(&ls);
        }
        check(&ls, TK_EOS);
        result = close_func(&ls);
        L->errjmp = ej.prev;
    } else {
        L->errjmp = ej.prev;
        L->G->gcstopped--;
        buf_free(&ls.buf);
        lfree(L, ls.vars, ls.varcap * sizeof(VarDesc));
        lfree(L, ls.labels, ls.labelcap * sizeof(LabelDesc));
        lfree(L, ls.gotos, ls.gotocap * sizeof(LabelDesc));
        lua_throw(L, ej.status);
    }
    L->G->gcstopped--;
    buf_free(&ls.buf);
    lfree(L, ls.vars, ls.varcap * sizeof(VarDesc));
    lfree(L, ls.labels, ls.labelcap * sizeof(LabelDesc));
    lfree(L, ls.gotos, ls.gotocap * sizeof(LabelDesc));
    return result;
}

void chunk_id(char *out, const char *source, size_t n) { chunkid(out, source, n); }
