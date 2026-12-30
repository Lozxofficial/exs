// The compiler: syntax tree -> bytecode for the stack machine in run.c.
//
// Every expression is compiled in a context: void (leaves nothing on the
// stack), scalar (leaves one value) or list (leaves any number of values,
// above a mark the consumer pushed). Lexical variables live in the pad of
// the sub's frame; closures capture the containers themselves.

enum {
    OP_NOP, OP_CONST, OP_UNDEF, OP_POP, OP_DUP, OP_SWAP, OP_PUSHMARK, OP_PAD, OP_CAP, OP_GVSV, OP_GVAV,
    OP_GVHV, OP_ARGS, OP_INTRO, OP_STATIC, OP_STATIC_ONCE, OP_SASSIGN, OP_SASSIGN2, OP_AASSIGN, OP_AV_FLATTEN,
    OP_HV_FLATTEN, OP_AV_COUNT, OP_HV_COUNT, OP_AV_LAST, OP_SET_AV_LAST, OP_AELEM, OP_HELEM, OP_ASLICE,
    OP_HSLICE, OP_KVSLICE, OP_LSLICE, OP_RV2SV, OP_RV2AV, OP_RV2HV, OP_REFGEN, OP_REFGEN_LIST, OP_ANONLIST,
    OP_ANONHASH, OP_ANONSUB, OP_FUNCREF, OP_BIN, OP_NEG, OP_NOT, OP_BITNOT, OP_PREINC, OP_PREDEC, OP_POSTINC,
    OP_POSTDEC, OP_ASSIGNOP, OP_JMP, OP_JMPF, OP_JMPT, OP_AND, OP_OR, OP_DOR, OP_JMP_IF_LIST, OP_CONCAT_N,
    OP_JOIN_LIST, OP_CALL, OP_CALL_SV, OP_CALL_AMP, OP_METHOD, OP_METHOD_DYN, OP_RETURN, OP_WANTARRAY,
    OP_FUNC, OP_ITER_INIT, OP_ITER_RANGE, OP_ITER_NEXT_PAD, OP_ITER_NEXT_GV, OP_ITER_PUSH, OP_ITER_KEEP,
    OP_ITER_RESULT, OP_MARKSTATE, OP_UNWIND, OP_SAVE_GVSV, OP_LOCAL_GVSV, OP_LOCAL_GVAV, OP_LOCAL_GVHV,
    OP_LOCAL_ELEM, OP_EVAL_CALL, OP_EVAL_STR, OP_MATCH, OP_QR, OP_SUBST_INIT, OP_SUBST_NEXT, OP_TRANS,
    OP_MATCHVAR, OP_PRINT, OP_SORT, OP_READLINE, OP_FH, OP_DEFINED_SUB, OP_EXISTS, OP_DELETE, OP_UNDEF_X,
    OP_RANGE, OP_LIST_REPEAT, OP_FILETEST, OP_BACKTICK, OP_BAREWORD, OP_BINDSUB, OP_GLOB_ASSIGN, OP_SPLIT,
    OP_SCALAR_LAST, OP_DIE_NOLOOP, OP_STRINGIFY, OP_CHOMP, OP_GOTO, OP_BLESS_DEFAULT, OP_SETPKG, OP_LOCAL_DYN,
    OP_PADFREE, OP_NUM_OPS
};

static const char *op_names[] = {
    "nop", "const", "undef", "pop", "dup", "swap", "pushmark", "pad", "cap", "gvsv", "gvav", "gvhv", "args", "intro",
    "static", "static_once", "sassign", "sassign2", "aassign", "av_flatten", "hv_flatten", "av_count", "hv_count",
    "av_last", "set_av_last", "aelem", "helem", "aslice", "hslice", "kvslice", "lslice", "rv2sv", "rv2av", "rv2hv",
    "refgen", "refgen_list", "anonlist", "anonhash", "anonsub", "funcref", "binary", "neg", "not", "bitnot",
    "preinc", "predec", "postinc", "postdec", "assignop", "jmp", "jmpf", "jmpt", "and", "or", "dor",
    "jmp_if_list", "concat", "join_list", "call", "call_sv", "call_amp", "method", "method_dyn", "return",
    "wantarray", "func", "iter_init", "iter_range", "iter_next_pad", "iter_next_gv", "iter_push", "iter_keep",
    "iter_result", "markstate", "unwind", "save_gvsv", "local_gvsv", "local_gvav", "local_gvhv", "local_elem",
    "eval_call", "eval_str", "match", "qr", "subst_init", "subst_next", "trans", "matchvar", "print", "sort",
    "readline", "fh", "defined_sub", "exists", "delete", "undef_x", "range", "list_repeat", "filetest",
    "backtick", "bareword", "bindsub", "glob_assign", "split", "scalar_last", "die_noloop", "stringify",
    "chomp", "goto", "bless_default", "setpkg", "local_dyn", "padfree"};

// number of operands of each opcode
static const uint8_t op_nargs[OP_NUM_OPS] = {
    [OP_NOP] = 1, [OP_PADFREE] = 1, [OP_CONST] = 1, [OP_PAD] = 1, [OP_CAP] = 1, [OP_GVSV] = 1, [OP_GVAV] = 1, [OP_GVHV] = 1, [OP_INTRO] = 1,
    [OP_STATIC] = 2, [OP_STATIC_ONCE] = 3, [OP_SASSIGN] = 1, [OP_SASSIGN2] = 1, [OP_AASSIGN] = 1, [OP_AELEM] = 1,
    [OP_HELEM] = 1, [OP_ASLICE] = 1, [OP_HSLICE] = 1, [OP_KVSLICE] = 1, [OP_LSLICE] = 1, [OP_RV2SV] = 1,
    [OP_RV2AV] = 1, [OP_RV2HV] = 1, [OP_ANONSUB] = 1, [OP_FUNCREF] = 1, [OP_BIN] = 1, [OP_ASSIGNOP] = 1,
    [OP_JMP] = 1, [OP_JMPF] = 1, [OP_JMPT] = 1, [OP_AND] = 1, [OP_OR] = 1, [OP_DOR] = 1, [OP_JMP_IF_LIST] = 1,
    [OP_CONCAT_N] = 1, [OP_CALL] = 2, [OP_CALL_SV] = 2, [OP_CALL_AMP] = 2, [OP_METHOD] = 3, [OP_METHOD_DYN] = 1,
    [OP_FUNC] = 2, [OP_ITER_INIT] = 2, [OP_ITER_RANGE] = 1, [OP_ITER_NEXT_PAD] = 3, [OP_ITER_NEXT_GV] = 3,
    [OP_ITER_PUSH] = 1, [OP_ITER_KEEP] = 1, [OP_ITER_RESULT] = 2, [OP_MARKSTATE] = 1, [OP_UNWIND] = 1,
    [OP_SAVE_GVSV] = 1, [OP_LOCAL_GVSV] = 1, [OP_LOCAL_GVAV] = 1, [OP_LOCAL_GVHV] = 1, [OP_LOCAL_ELEM] = 1,
    [OP_EVAL_CALL] = 1, [OP_EVAL_STR] = 2, [OP_MATCH] = 3, [OP_QR] = 2, [OP_SUBST_INIT] = 4, [OP_SUBST_NEXT] = 2,
    [OP_TRANS] = 2, [OP_MATCHVAR] = 1, [OP_PRINT] = 1, [OP_SORT] = 2, [OP_READLINE] = 1, [OP_FH] = 1,
    [OP_DEFINED_SUB] = 1, [OP_EXISTS] = 1, [OP_DELETE] = 2, [OP_UNDEF_X] = 1, [OP_RANGE] = 1, [OP_LIST_REPEAT] = 1,
    [OP_FILETEST] = 1, [OP_BACKTICK] = 1, [OP_BAREWORD] = 3, [OP_BINDSUB] = 1, [OP_GLOB_ASSIGN] = 1,
    [OP_SPLIT] = 3, [OP_DIE_NOLOOP] = 1, [OP_CHOMP] = 1, [OP_BLESS_DEFAULT] = 1, [OP_SETPKG] = 1,
};

// --- compiler state ----------------------------------------------------------

typedef struct LocalVar {
    char *key; // "$x", "@y", "%z"
    int slot;
    bool our;
    const char *pkg;
    bool state;
    int static_idx;
    bool is_cap;  // eval STRING: a capture of the running sub (slot is its index)
    Proto *sp;    // eval STRING: whose statics
} LocalVar;

// the lexicals an eval STRING can see, saved when its caller is compiled
typedef struct EvalScope {
    const char *pkg;
    LocalVar *v;
    int nv;
} EvalScope;

typedef struct Loop {
    const char *label;
    int break_state, next_state;
    int *breaks, nbreaks;
    int *nexts, nnexts;
    int redo_target;
} Loop;

typedef struct FuncState {
    Proto *p;
    struct FuncState *outer;
    LocalVar *v;
    int nv, capv;
    Loop *loops;
    int nloops, caploops;
    const char *pkg;
    bool in_sub;
    bool *block_local; // per open block: a `local` happened in it
    int nblocks, capblocks;
} FuncState;

typedef struct Compiler {
    const char *file;
} Compiler;

static const char *cur_file = "-";
static void compile_expr(FuncState *fs, Node *n, int ctx);
static void compile_stmt(FuncState *fs, Node *n);
static void compile_block_body(FuncState *fs, Node *b);
static void compile_lv(FuncState *fs, Node *n);
static void compile_agg(FuncState *fs, Node *n, bool lv);
static Proto *compile_sub(FuncState *outer, Node *body, const char *name, const char *pkg, bool is_eval, int line);
static Regex *compile_regex_const(const char *pat, size_t n, const char *flags, int line);

static int cur_line;
static void register_end_block(Proto *p); // run.c
static int slice_lv; // the next slice is an lvalue

static void cdie(int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char msg[512];
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    die_fmt("%s at %s line %d.\n", msg, cur_file, line);
}

static Proto *proto_new(const char *name, const char *pkg) {
    Proto *p = xcalloc(1, sizeof *p);
    p->name = name;
    p->pkg = pkg;
    p->file = cur_file;
    return p;
}

static int emit_word(FuncState *fs, int32_t w) {
    Proto *p = fs->p;
    if (p->ncode == p->capcode) {
        p->capcode = p->capcode ? p->capcode * 2 : 64;
        p->code = xrealloc(p->code, p->capcode * sizeof(int32_t));
        p->lines = xrealloc(p->lines, p->capcode * sizeof(int));
    }
    p->code[p->ncode] = w;
    p->lines[p->ncode] = cur_line;
    return p->ncode++;
}

static int emit(FuncState *fs, int op) { return emit_word(fs, op); }

static int emit1(FuncState *fs, int op, int a) {
    int at = emit_word(fs, op);
    emit_word(fs, a);
    return at;
}

static int emit2(FuncState *fs, int op, int a, int b) {
    int at = emit_word(fs, op);
    emit_word(fs, a);
    emit_word(fs, b);
    return at;
}

static int emit3(FuncState *fs, int op, int a, int b, int c) {
    int at = emit_word(fs, op);
    emit_word(fs, a);
    emit_word(fs, b);
    emit_word(fs, c);
    return at;
}

static int here(FuncState *fs) { return fs->p->ncode; }

// a jump with its target to fill in later: returns the operand's position
static int emit_jump(FuncState *fs, int op) {
    emit_word(fs, op);
    return emit_word(fs, -1);
}

static void patch(FuncState *fs, int at, int target) { fs->p->code[at] = target; }

static int add_const(FuncState *fs, SV *v) {
    Proto *p = fs->p;
    v->f |= F_RO;
    if (p->nconst == p->capconst) {
        p->capconst = p->capconst ? p->capconst * 2 : 16;
        p->consts = xrealloc(p->consts, p->capconst * sizeof(SV *));
    }
    p->consts[p->nconst] = v;
    return p->nconst++;
}

static int const_str(FuncState *fs, const char *s, size_t n) {
    Proto *p = fs->p;
    for (int i = 0; i < p->nconst; i++) {
        SV *c = p->consts[i];
        if ((c->f & F_POK) && !(c->f & F_NUMSTR) && c->len == n && !memcmp(c->pv, s, n)) return i;
    }
    return add_const(fs, sv_pvn(s, n));
}

static int add_ptr(FuncState *fs, void *x) {
    Proto *p = fs->p;
    for (int i = 0; i < p->nptrs; i++)
        if (p->ptrs[i] == x) return i;
    if (p->nptrs == p->capptrs) {
        p->capptrs = p->capptrs ? p->capptrs * 2 : 16;
        p->ptrs = xrealloc(p->ptrs, p->capptrs * sizeof(void *));
    }
    p->ptrs[p->nptrs] = x;
    return p->nptrs++;
}

static int new_slot(FuncState *fs, char kind) {
    Proto *p = fs->p;
    p->padkind = xrealloc(p->padkind, p->npad + 1);
    p->padkind[p->npad] = kind;
    return p->npad++;
}

static void push_block(FuncState *fs) {
    if (fs->nblocks == fs->capblocks) {
        fs->capblocks = fs->capblocks ? fs->capblocks * 2 : 8;
        fs->block_local = xrealloc(fs->block_local, fs->capblocks * sizeof(bool));
    }
    fs->block_local[fs->nblocks++] = false;
}

static LocalVar *declare(FuncState *fs, char sigil, const char *name, int flags) {
    if (fs->nv == fs->capv) {
        fs->capv = fs->capv ? fs->capv * 2 : 16;
        fs->v = xrealloc(fs->v, fs->capv * sizeof(LocalVar));
    }
    LocalVar *v = &fs->v[fs->nv++];
    memset(v, 0, sizeof *v);
    size_t n = strlen(name);
    v->key = xmalloc(n + 2);
    v->key[0] = sigil;
    memcpy(v->key + 1, name, n + 1);
    if (flags & MY_OUR) {
        v->our = true;
        v->pkg = fs->pkg;
        v->slot = -1;
    } else if (flags & MY_STATE) {
        v->state = true;
        Proto *p = fs->p;
        p->statics = xrealloc(p->statics, (p->nstatics + 1) * sizeof(SV *));
        p->static_init = xrealloc(p->static_init, p->nstatics + 1);
        p->statics[p->nstatics] = sigil == '$' ? sv_new() : sigil == '@' ? (SV *)av_new() : (SV *)hv_new();
        p->static_init[p->nstatics] = 0;
        v->static_idx = p->nstatics++;
        v->slot = -1;
    } else
        v->slot = new_slot(fs, sigil);
    return v;
}

enum { VAR_PAD, VAR_CAP, VAR_GV, VAR_STATIC };

typedef struct VarRef {
    int kind;
    int idx;
    GV *gv;
    Proto *sp; // VAR_STATIC: whose statics
} VarRef;

static int add_capture(FuncState *fs, bool from_pad, int idx, char kind) {
    Proto *p = fs->p;
    for (int i = 0; i < p->ncaps; i++)
        if (p->caps[i].from_pad == from_pad && p->caps[i].idx == idx) return i;
    p->caps = xrealloc(p->caps, (p->ncaps + 1) * sizeof(CapDesc));
    p->caps[p->ncaps].from_pad = from_pad;
    p->caps[p->ncaps].idx = idx;
    p->caps[p->ncaps].kind = kind;
    return p->ncaps++;
}

static bool resolve_lex(FuncState *fs, const char *key, VarRef *out) {
    for (int i = fs->nv - 1; i >= 0; i--) {
        LocalVar *v = &fs->v[i];
        if (strcmp(v->key, key)) continue;
        if (v->our) {
            out->kind = VAR_GV;
            out->gv = gv_fetch(v->pkg, key + 1, strlen(key + 1), true);
        } else if (v->state) {
            out->kind = VAR_STATIC;
            out->idx = v->static_idx;
            out->sp = v->sp ? v->sp : fs->p;
        } else if (v->is_cap) {
            out->kind = VAR_CAP;
            out->idx = v->slot;
        } else {
            out->kind = VAR_PAD;
            out->idx = v->slot;
        }
        return true;
    }
    if (!fs->outer) return false;
    VarRef r;
    if (!resolve_lex(fs->outer, key, &r)) return false;
    if (r.kind == VAR_PAD || r.kind == VAR_CAP) {
        out->kind = VAR_CAP;
        out->idx = add_capture(fs, r.kind == VAR_PAD, r.idx, key[0]);
    } else
        *out = r;
    return true;
}

static void resolve(FuncState *fs, char sigil, const char *name, VarRef *out) {
    char key[256];
    snprintf(key, sizeof key, "%c%s", sigil, name);
    bool qualified = strstr(name, "::") != NULL;
    if (!qualified && resolve_lex(fs, key, out)) return;
    out->kind = VAR_GV;
    out->gv = gv_fetch(fs->pkg, name, strlen(name), true);
}

// pushes the container of a variable (SV, AV or HV)
static void push_var(FuncState *fs, char sigil, const char *name) {
    VarRef r;
    resolve(fs, sigil, name, &r);
    switch (r.kind) {
    case VAR_PAD: emit1(fs, OP_PAD, r.idx); break;
    case VAR_CAP: emit1(fs, OP_CAP, r.idx); break;
    case VAR_STATIC: emit2(fs, OP_STATIC, add_ptr(fs, r.sp), r.idx); break;
    case VAR_GV:
        emit1(fs, sigil == '$' ? OP_GVSV : sigil == '@' ? OP_GVAV : OP_GVHV, add_ptr(fs, r.gv));
        break;
    }
}

static bool is_match_var(const char *name) {
    if (isdigit((unsigned char)name[0]) && strcmp(name, "0")) return true;
    return !strcmp(name, "&") || !strcmp(name, "`") || !strcmp(name, "'") || !strcmp(name, "+");
}

static int match_var_code(const char *name) {
    if (isdigit((unsigned char)name[0])) return atoi(name);
    if (!strcmp(name, "&")) return 0;
    if (!strcmp(name, "`")) return -1;
    if (!strcmp(name, "'")) return -2;
    return -3; // $+
}

// --- contexts ----------------------------------------------------------------

// does this node give a list (so that = is a list assignment)?
static bool is_list_lhs(Node *n) {
    switch (n->t) {
    case N_AVAR: case N_HVAR: case N_ARGS: case N_DEREF_AV: case N_DEREF_HV: case N_SLICE: case N_HSLICE:
        return true;
    case N_LIST: return (n->flags & NF_PAREN) != 0;
    case N_MY:
        if ((n->flags >> 8) & NF_PAREN) return true;
        return n->nk == 1 && (n->k[0]->t == N_AVAR || n->k[0]->t == N_HVAR);
    case N_LOCAL: return is_list_lhs(n->a);
    }
    return false;
}

// does a node yield the same single value in any context?
static bool ctx_free(Node *n) {
    switch (n->t) {
    case N_NUM: case N_STR: case N_INTERP: case N_SVAR: case N_ELEM: case N_HELEM: case N_ANONARRAY:
    case N_ANONHASH: case N_ANONSUB: case N_BINOP: case N_NOT: case N_NEG: case N_STRINGIFY: case N_PREINC:
    case N_PREDEC: case N_POSTINC: case N_POSTDEC: case N_DEREF_SV: case N_UNDEF:
        return n->t != N_BINOP || n->op != OPB_LIST_REPEAT;
    case N_REFGEN: return n->a->t != N_LIST;
    case N_ASSIGN: return !is_list_lhs(n->a);
    }
    return false;
}

static void compile_scalar(FuncState *fs, Node *n) { compile_expr(fs, n, CTX_SCALAR); }

static void compile_list(FuncState *fs, Node *n) { compile_expr(fs, n, CTX_LIST); }

// a value left on the stack in `ctx`: nothing for void
static void finish_scalar(FuncState *fs, int ctx) {
    if (ctx == CTX_VOID) emit(fs, OP_POP);
}

// --- regular expressions -----------------------------------------------------

static Regex *compile_regex_const(const char *pat, size_t n, const char *flags, int line) {
    char err[600];
    Regex *re = rx_compile(pat, n, rx_flags_from(flags), err, sizeof err);
    if (!re) cdie(line, "%s", err);
    return re;
}

// pushes the pattern (if not constant) and returns the regex pointer index or -1
static int compile_pattern(FuncState *fs, Node *pat, const char *flags, int line) {
    if (pat->t == N_STR) {
        Regex *re = compile_regex_const(pat->s, pat->slen, flags, line);
        return add_ptr(fs, re);
    }
    compile_scalar(fs, pat);
    return -1;
}

static int match_flags(const char *f) {
    int r = 0;
    for (; f && *f; f++) {
        if (*f == 'g') r |= 1;
        else if (*f == 'r') r |= 2;
        else if (*f == 'c') r |= 4;
        else if (*f == 'e') r |= 8;
        else if (*f == 'o') r |= 0;
    }
    return r;
}

static bool lvalue_able(Node *n) {
    switch (n->t) {
    case N_SVAR: case N_ELEM: case N_HELEM: case N_DEREF_SV: case N_MY: case N_LOCAL: return true;
    case N_ASSIGN: return !is_list_lhs(n->a);
    }
    return false;
}

static void compile_target(FuncState *fs, Node *a, int line) {
    if (!a) {
        push_var(fs, '$', "_");
        return;
    }
    if (lvalue_able(a))
        compile_lv(fs, a);
    else
        compile_scalar(fs, a);
    (void)line;
}

static void compile_match(FuncState *fs, Node *n, int ctx) {
    bool qr = n->flags & (1 << 20);
    if (qr) {
        int ri = compile_pattern(fs, n->b, n->s, n->line);
        emit2(fs, OP_QR, ri, const_str(fs, n->s, strlen(n->s)));
        finish_scalar(fs, ctx);
        return;
    }
    compile_target(fs, n->a, n->line);
    int ri = compile_pattern(fs, n->b, n->s, n->line);
    int fl = match_flags(n->s);
    if (n->flags & NF_NEG) fl |= 16;
    int c = ctx == CTX_LIST && !(n->flags & NF_NEG) ? CTX_LIST : CTX_SCALAR;
    emit3(fs, OP_MATCH, ri, fl | (c << 8), ri < 0 ? const_str(fs, n->s, strlen(n->s)) : 0);
    if (c == CTX_SCALAR) finish_scalar(fs, ctx);
}

static void compile_subst(FuncState *fs, Node *n, int ctx) {
    // target; [pattern]; SUBST_INIT slot re flags done; loop: replacement; SUBST_NEXT slot loop; done:
    int fl = match_flags(n->s);
    if ((fl & 2) && n->a && !lvalue_able(n->a))
        compile_scalar(fs, n->a);
    else
        compile_target(fs, n->a, n->line);
    int ri = compile_pattern(fs, n->b, n->s, n->line);
    int slot = new_slot(fs, 0);
    int at = here(fs);
    emit_word(fs, OP_SUBST_INIT);
    emit_word(fs, slot);
    emit_word(fs, ri);
    emit_word(fs, fl | (ri < 0 ? (const_str(fs, n->s, strlen(n->s)) << 8) : 0));
    int done = emit_word(fs, -1);
    int loop = here(fs);
    compile_scalar(fs, n->c);
    emit2(fs, OP_SUBST_NEXT, slot, loop);
    patch(fs, done, here(fs));
    (void)at;
    finish_scalar(fs, ctx);
}

typedef struct TransTable {
    int16_t map[256]; // -1: not in the list, -2: delete
    bool ret_new;     // /r
} TransTable;

static void compile_trans(FuncState *fs, Node *n, int ctx) {
    TransTable *t = xcalloc(1, sizeof *t);
    const char *from = n->b->s, *to = n->c->s;
    size_t fl = n->b->slen, tl = n->c->slen;
    bool del = strchr(n->s, 'd') != NULL, comp = strchr(n->s, 'c') != NULL;
    int squeeze = strchr(n->s, 's') != NULL;
    t->ret_new = strchr(n->s, 'r') != NULL;
    for (int i = 0; i < 256; i++) t->map[i] = -1;
    if (comp) {
        bool in[256] = {0};
        for (size_t i = 0; i < fl; i++) in[(unsigned char)from[i]] = true;
        size_t k = 0;
        for (int c = 0; c < 256; c++)
            if (!in[c]) {
                if (tl == 0) t->map[c] = del ? -2 : c;
                else if (k < tl) t->map[c] = (unsigned char)to[k];
                else t->map[c] = del ? -2 : (unsigned char)to[tl - 1];
                k++;
            }
    } else {
        for (size_t i = 0; i < fl; i++) {
            unsigned char c = from[i];
            if (t->map[c] != -1) continue;
            if (tl == 0) t->map[c] = del ? -2 : c;
            else if (i < tl) t->map[c] = (unsigned char)to[i];
            else t->map[c] = del ? -2 : (unsigned char)to[tl - 1];
        }
    }
    if (t->ret_new && n->a && !lvalue_able(n->a))
        compile_scalar(fs, n->a);
    else
        compile_target(fs, n->a, n->line);
    emit2(fs, OP_TRANS, add_ptr(fs, t), squeeze);
    finish_scalar(fs, ctx);
}

// --- aggregates and lvalues --------------------------------------------------

// pushes an AV or HV for an array/hash expression
static void compile_agg(FuncState *fs, Node *n, bool lv) {
    switch (n->t) {
    case N_AVAR: push_var(fs, '@', n->s); return;
    case N_HVAR: push_var(fs, '%', n->s); return;
    case N_ARGS: emit(fs, OP_ARGS); return;
    case N_DEREF_AV: case N_DEREF_HV:
        if (lv && lvalue_able(n->a))
            compile_lv(fs, n->a);
        else
            compile_scalar(fs, n->a);
        emit1(fs, n->t == N_DEREF_AV ? OP_RV2AV : OP_RV2HV, lv ? 1 : 0);
        return;
    case N_MY:
        if (n->nk == 1 && (n->k[0]->t == N_AVAR || n->k[0]->t == N_HVAR)) {
            compile_expr(fs, n, CTX_VOID);
            compile_agg(fs, n->k[0], lv);
            return;
        }
        break;
    case N_LOCAL:
        compile_lv(fs, n);
        return;
    }
    cdie(n->line, "Can't use that as an array or hash");
}

static bool is_array_node(Node *n) { return n->t == N_AVAR || n->t == N_ARGS || n->t == N_DEREF_AV || (n->t == N_MY && n->nk == 1 && n->k[0]->t == N_AVAR) || (n->t == N_LOCAL && is_array_node(n->a)); }
static bool is_hash_node(Node *n) { return n->t == N_HVAR || n->t == N_DEREF_HV || (n->t == N_MY && n->nk == 1 && n->k[0]->t == N_HVAR) || (n->t == N_LOCAL && is_hash_node(n->a)); }

static void compile_my_intro(FuncState *fs, Node *n) {
    // declares the variables of `my` and resets them
    for (int i = 0; i < n->nk; i++) {
        Node *v = n->k[i];
        if (v->t == N_UNDEF) continue;
        char sig = v->t == N_SVAR ? '$' : v->t == N_AVAR ? '@' : '%';
        LocalVar *lv = declare(fs, sig, v->s, n->flags & 0xff);
        if (!lv->our && !lv->state) emit1(fs, OP_INTRO, lv->slot);
    }
}

// pushes the container(s) of an lvalue
static void compile_lv(FuncState *fs, Node *n) {
    cur_line = n->line;
    switch (n->t) {
    case N_SVAR:
        if (is_match_var(n->s)) cdie(n->line, "Modification of a read-only value attempted");
        push_var(fs, '$', n->s);
        return;
    case N_AVAR: case N_HVAR: case N_ARGS: case N_DEREF_AV: case N_DEREF_HV:
        compile_agg(fs, n, true);
        return;
    case N_ELEM:
        compile_agg(fs, n->a, true);
        compile_scalar(fs, n->b);
        emit1(fs, OP_AELEM, 1);
        return;
    case N_HELEM:
        compile_agg(fs, n->a, true);
        compile_scalar(fs, n->b);
        emit1(fs, OP_HELEM, 1);
        return;
    case N_DEREF_SV:
        if (lvalue_able(n->a))
            compile_lv(fs, n->a);
        else
            compile_scalar(fs, n->a);
        emit1(fs, OP_RV2SV, 1);
        return;
    case N_MY:
        compile_my_intro(fs, n);
        for (int i = 0; i < n->nk; i++) {
            Node *v = n->k[i];
            if (v->t == N_UNDEF) {
                emit(fs, OP_UNDEF);
                continue;
            }
            char sig = v->t == N_SVAR ? '$' : v->t == N_AVAR ? '@' : '%';
            push_var(fs, sig, v->s);
        }
        return;
    case N_LOCAL: {
        Node *a = n->a;
        if (fs->nblocks) fs->block_local[fs->nblocks - 1] = true;
        if (a->t == N_LIST) {
            for (int i = 0; i < a->nk; i++) {
                Node *l = mk(N_LOCAL, n->line);
                l->a = a->k[i];
                compile_lv(fs, l);
            }
            return;
        }
        if (a->t == N_SVAR || a->t == N_AVAR || a->t == N_HVAR) {
            char sig = a->t == N_SVAR ? '$' : a->t == N_AVAR ? '@' : '%';
            VarRef r;
            resolve(fs, sig, a->s, &r);
            if (r.kind != VAR_GV) cdie(n->line, "Can't localize lexical variable %c%s", sig, a->s);
            emit1(fs, sig == '$' ? OP_LOCAL_GVSV : sig == '@' ? OP_LOCAL_GVAV : OP_LOCAL_GVHV, add_ptr(fs, r.gv));
            return;
        }
        if (a->t == N_HELEM || a->t == N_ELEM) {
            compile_agg(fs, a->a, true);
            compile_scalar(fs, a->b);
            emit1(fs, OP_LOCAL_ELEM, a->t == N_HELEM);
            return;
        }
        if (a->t == N_FH) { // local *FH
            emit1(fs, OP_LOCAL_GVSV, add_ptr(fs, gv_fetch(fs->pkg, a->s, strlen(a->s), true)));
            return;
        }
        if (a->t == N_DEREF_SV || a->t == N_DEREF_AV || a->t == N_DEREF_HV) {
            compile_scalar(fs, a->a);
            emit1(fs, OP_LOCAL_DYN, a->t == N_DEREF_SV ? '$' : a->t == N_DEREF_AV ? '@' : '%');
            return;
        }
        cdie(n->line, "Can't localize that");
        return;
    }
    case N_LIST:
        for (int i = 0; i < n->nk; i++) {
            if (n->k[i]->t == N_UNDEF && !n->k[i]->a) emit(fs, OP_UNDEF);
            else compile_lv(fs, n->k[i]);
        }
        return;
    case N_UNDEF:
        emit(fs, OP_UNDEF);
        return;
    case N_ASSIGN:
        compile_expr(fs, n, CTX_SCALAR); // ($x = 5) =~ s/...//: the container
        return;
    case N_TERNARY: {
        compile_scalar(fs, n->a);
        int jf = emit_jump(fs, OP_JMPF);
        compile_lv(fs, n->b);
        int je = emit_jump(fs, OP_JMP);
        patch(fs, jf, here(fs));
        compile_lv(fs, n->c);
        patch(fs, je, here(fs));
        return;
    }
    case N_SLICE: case N_HSLICE:
        slice_lv = 1;
        compile_expr(fs, n, CTX_LIST); // the elements are aliases
        return;
    case N_PREINC: case N_PREDEC:
        compile_expr(fs, n, CTX_SCALAR);
        return;
    case N_FUNC:
        if (n->op == BI_SUBSTR || n->op == BI_LOCAL_DUMMY) break;
        compile_scalar(fs, n);
        return;
    default:
        compile_scalar(fs, n); // a temporary
        return;
    }
    cdie(n->line, "Can't modify that");
}

// --- calls -------------------------------------------------------------------

static void compile_args(FuncState *fs, Node *n) {
    for (int i = 0; i < n->nk; i++) compile_list(fs, n->k[i]);
}

static GV *sub_gv_for(FuncState *fs, const char *name) {
    if (!strncmp(name, "CORE::GLOBAL::", 14)) name += 14;
    else if (!strncmp(name, "CORE::", 6)) name += 6;
    return gv_fetch(fs->pkg, name, strlen(name), true);
}

// the function ends: return the value of `n` in the caller's context
static void compile_return_value(FuncState *fs, Node *n) {
    if (!n) {
        emit(fs, OP_PUSHMARK);
        emit(fs, OP_RETURN);
        return;
    }
    if (ctx_free(n)) {
        emit(fs, OP_PUSHMARK);
        compile_scalar(fs, n);
        emit(fs, OP_RETURN);
        return;
    }
    int jl = emit_jump(fs, OP_JMP_IF_LIST);
    emit(fs, OP_PUSHMARK);
    compile_scalar(fs, n);
    emit(fs, OP_RETURN);
    patch(fs, jl, here(fs));
    emit(fs, OP_PUSHMARK);
    compile_list(fs, n);
    emit(fs, OP_RETURN);
}

// --- builtins ----------------------------------------------------------------

static void compile_func(FuncState *fs, Node *n, int ctx) {
    int id = n->op;
    int line = n->line;
    Node *a0 = n->nk > 0 ? n->k[0] : NULL;
    switch (id) {
    case BI_SCALAR:
        if (!a0) cdie(line, "Not enough arguments for scalar");
        compile_scalar(fs, a0);
        finish_scalar(fs, ctx);
        return;
    case BI_DEFINED:
        if (a0 && (a0->t == N_FUNCVAR || (a0->t == N_CALL && (a0->flags & NF_AMP)))) {
            emit1(fs, OP_DEFINED_SUB, add_ptr(fs, sub_gv_for(fs, a0->s)));
            finish_scalar(fs, ctx);
            return;
        }
        if (a0 && (is_array_node(a0) || is_hash_node(a0))) {
            compile_agg(fs, a0, false);
            emit(fs, is_array_node(a0) ? OP_AV_COUNT : OP_HV_COUNT);
            emit(fs, OP_NOT);
            emit(fs, OP_NOT);
            finish_scalar(fs, ctx);
            return;
        }
        break;
    case BI_EXISTS: case BI_DELETE:
        if (!a0) cdie(line, "Not enough arguments for %s", builtin_name(id));
        if (a0->t == N_HELEM || a0->t == N_ELEM) {
            compile_agg(fs, a0->a, false);
            compile_scalar(fs, a0->b);
            if (id == BI_EXISTS) emit1(fs, OP_EXISTS, a0->t == N_HELEM ? 'h' : 'a');
            else emit2(fs, OP_DELETE, a0->t == N_HELEM ? 'h' : 'a', CTX_SCALAR);
            finish_scalar(fs, ctx);
            return;
        }
        if (id == BI_EXISTS && (a0->t == N_FUNCVAR || a0->t == N_CALL)) {
            emit1(fs, OP_DEFINED_SUB, add_ptr(fs, sub_gv_for(fs, a0->s)));
            finish_scalar(fs, ctx);
            return;
        }
        if (id == BI_DELETE && (a0->t == N_HSLICE || a0->t == N_SLICE)) {
            emit(fs, OP_PUSHMARK);
            compile_list(fs, a0->b);
            compile_agg(fs, a0->a, false);
            emit2(fs, OP_DELETE, a0->t == N_HSLICE ? 'H' : 'A', ctx);
            return;
        }
        if (id == BI_DELETE && a0->t == N_LOCAL) {
            compile_expr(fs, a0, CTX_VOID);
            emit(fs, OP_UNDEF);
            finish_scalar(fs, ctx);
            return;
        }
        cdie(line, "%s argument is not a HASH or ARRAY element or slice", builtin_name(id));
        return;
    case BI_KEYS: case BI_VALUES: case BI_EACH:
        if (!a0) cdie(line, "Not enough arguments for %s", builtin_name(id));
        emit(fs, OP_PUSHMARK);
        if (is_array_node(a0) || is_hash_node(a0))
            compile_agg(fs, a0, false);
        else {
            compile_scalar(fs, a0); // a reference
            emit1(fs, OP_RV2HV, 2); // either kind
        }
        emit2(fs, OP_FUNC, id, ctx == CTX_VOID ? CTX_SCALAR : ctx);
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    case BI_SHIFT: case BI_POP:
        emit(fs, OP_PUSHMARK);
        if (a0)
            compile_agg(fs, a0, true);
        else if (fs->in_sub)
            emit(fs, OP_ARGS);
        else
            push_var(fs, '@', "ARGV");
        emit2(fs, OP_FUNC, id, CTX_SCALAR);
        finish_scalar(fs, ctx);
        return;
    case BI_PUSH: case BI_UNSHIFT: case BI_SPLICE:
        if (!a0) cdie(line, "Not enough arguments for %s", builtin_name(id));
        emit(fs, OP_PUSHMARK);
        compile_agg(fs, a0, true);
        for (int i = 1; i < n->nk; i++) {
            if (id == BI_SPLICE && i < 3) compile_scalar(fs, n->k[i]);
            else compile_list(fs, n->k[i]);
        }
        emit2(fs, OP_FUNC, id, id == BI_SPLICE ? (ctx == CTX_VOID ? CTX_SCALAR : ctx) : CTX_SCALAR);
        if (id == BI_SPLICE && ctx == CTX_VOID) emit(fs, OP_POP);
        else if (id != BI_SPLICE) finish_scalar(fs, ctx);
        return;
    case BI_CHOMP: case BI_CHOP:
        emit(fs, OP_PUSHMARK);
        for (int i = 0; i < n->nk; i++) {
            Node *k = n->k[i];
            if (is_array_node(k) || is_hash_node(k)) {
                compile_agg(fs, k, true);
                emit(fs, is_array_node(k) ? OP_AV_FLATTEN : OP_HV_FLATTEN);
            } else
                compile_lv(fs, k);
        }
        emit2(fs, OP_FUNC, id, CTX_SCALAR);
        finish_scalar(fs, ctx);
        return;
    case BI_POS:
        emit(fs, OP_PUSHMARK);
        compile_target(fs, a0, line);
        emit2(fs, OP_FUNC, id, CTX_SCALAR);
        finish_scalar(fs, ctx);
        return;
    case BI_SPLIT: {
        // split /PAT/, EXPR, LIMIT
        Node *pat = a0;
        int ri = -1;
        int mode = 0; // 0 regex constant, 1 dynamic, 2 awk mode (' ')
        if (!pat) {
            mode = 2;
        } else if (pat->t == N_MATCH) {
            if (pat->b->t == N_STR && pat->b->slen == 1 && pat->b->s[0] == ' ' && 0)
                mode = 2;
            else {
                ri = compile_pattern(fs, pat->b, pat->s, line);
                mode = ri < 0 ? 1 : 0;
            }
        } else if (pat->t == N_STR && pat->slen == 1 && pat->s[0] == ' ') {
            mode = 2;
        } else {
            compile_scalar(fs, pat);
            mode = 1;
        }
        if (n->nk > 1) compile_scalar(fs, n->k[1]);
        else push_var(fs, '$', "_");
        if (n->nk > 2) compile_scalar(fs, n->k[2]);
        else emit1(fs, OP_CONST, add_const(fs, sv_iv(0)));
        emit3(fs, OP_SPLIT, ri, mode, ctx == CTX_VOID ? CTX_SCALAR : ctx);
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    }
    case BI_JOIN: case BI_SPRINTF: case BI_PACK:
        emit(fs, OP_PUSHMARK);
        if (a0) compile_scalar(fs, a0);
        for (int i = 1; i < n->nk; i++) compile_list(fs, n->k[i]);
        emit2(fs, OP_FUNC, id, CTX_SCALAR);
        finish_scalar(fs, ctx);
        return;
    case BI_SUBSTR:
        emit(fs, OP_PUSHMARK);
        if (n->nk >= 4 && a0 && lvalue_able(a0))
            compile_lv(fs, a0);
        else if (a0)
            compile_scalar(fs, a0);
        for (int i = 1; i < n->nk; i++) compile_scalar(fs, n->k[i]);
        emit2(fs, OP_FUNC, id, CTX_SCALAR);
        finish_scalar(fs, ctx);
        return;
    case BI_INDEX: case BI_RINDEX: case BI_ATAN2: case BI_BLESS: case BI_MKDIR: case BI_RENAME:
    case BI_LINK: case BI_SYMLINK: case BI_WAITPID: case BI_TRUNCATE: case BI_SEEK: case BI_VEC:
        emit(fs, OP_PUSHMARK);
        for (int i = 0; i < n->nk; i++) compile_scalar(fs, n->k[i]);
        if (id == BI_BLESS && n->nk == 1) emit1(fs, OP_CONST, const_str(fs, fs->pkg, strlen(fs->pkg)));
        emit2(fs, OP_FUNC, id, CTX_SCALAR);
        finish_scalar(fs, ctx);
        return;
    case BI_OPEN: case BI_OPENDIR: case BI_READ: case BI_SYSREAD:
        emit(fs, OP_PUSHMARK);
        for (int i = 0; i < n->nk; i++) {
            Node *k = n->k[i];
            if (i == 0 && k->t == N_FH)
                emit1(fs, OP_FH, add_ptr(fs, gv_fetch(fs->pkg, k->s, strlen(k->s), true)));
            else if ((i == 0 || ((id == BI_READ || id == BI_SYSREAD) && i == 1)) && lvalue_able(k))
                compile_lv(fs, k);
            else if (i >= 2 && id == BI_OPEN)
                compile_list(fs, k);
            else
                compile_scalar(fs, k);
        }
        emit2(fs, OP_FUNC, id, CTX_SCALAR);
        finish_scalar(fs, ctx);
        return;
    case BI_REQUIRE:
        if (a0 && a0->t == N_CALL && (a0->flags & NF_CLASS)) {
            emit(fs, OP_PUSHMARK);
            emit1(fs, OP_CONST, const_str(fs, a0->s, strlen(a0->s)));
            emit1(fs, OP_CONST, add_const(fs, sv_iv(1))); // a module name
            emit2(fs, OP_FUNC, id, CTX_SCALAR);
            finish_scalar(fs, ctx);
            return;
        }
        if (a0 && a0->t == N_NUM) { // require 5.010
            emit1(fs, OP_CONST, add_const(fs, sv_iv(1)));
            finish_scalar(fs, ctx);
            return;
        }
        break;
    case BI_UNDEF: break;
    case BI_LOCALTIME: case BI_GMTIME: case BI_REVERSE: case BI_CALLER: case BI_STAT: case BI_LSTAT:
    case BI_UNPACK: case BI_TIMES: case BI_SPLICE + 1000:
        emit(fs, OP_PUSHMARK);
        for (int i = 0; i < n->nk; i++) {
            if (id == BI_REVERSE) compile_list(fs, n->k[i]);
            else compile_scalar(fs, n->k[i]);
        }
        emit2(fs, OP_FUNC, id, ctx == CTX_VOID ? CTX_SCALAR : ctx);
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    case BI_WANTARRAY:
        emit(fs, OP_WANTARRAY);
        finish_scalar(fs, ctx);
        return;
    }
    // the rest: named unary operators take a scalar, list operators a list
    const struct Builtin *bi = NULL;
    for (int i = 0; builtins[i].name; i++)
        if (builtins[i].id == id) bi = &builtins[i];
    emit(fs, OP_PUSHMARK);
    for (int i = 0; i < n->nk; i++) {
        Node *k = n->k[i];
        if (k->t == N_FH)
            emit1(fs, OP_FH, add_ptr(fs, gv_fetch(fs->pkg, k->s, strlen(k->s), true)));
        else if (bi && (bi->kind == BK_UNARY || bi->kind == BK_UNARY_DEF))
            compile_scalar(fs, k);
        else
            compile_list(fs, k);
    }
    bool listy = id == BI_GLOB || id == BI_READDIR || id == BI_READLINE || id == BI_LOCALTIME;
    emit2(fs, OP_FUNC, id, listy ? (ctx == CTX_VOID ? CTX_SCALAR : ctx) : CTX_SCALAR);
    if (listy) {
        if (ctx == CTX_VOID) emit(fs, OP_POP);
    } else
        finish_scalar(fs, ctx);
}

// --- expressions -------------------------------------------------------------

static void compile_assign(FuncState *fs, Node *n, int ctx) {
    Node *l = n->a, *r = n->b;
    if (n->op == 0) {
        if (is_list_lhs(l)) {
            emit(fs, OP_PUSHMARK);
            compile_list(fs, r);
            emit(fs, OP_PUSHMARK);
            if (l->t == N_LIST || l->t == N_MY || l->t == N_LOCAL)
                compile_lv(fs, l);
            else if (l->t == N_SLICE || l->t == N_HSLICE) {
                slice_lv = 1;
                compile_expr(fs, l, CTX_LIST);
            }
            else
                compile_agg(fs, l, true);
            emit1(fs, OP_AASSIGN, ctx);
            return;
        }
        if (l->t == N_ARYLEN) {
            compile_scalar(fs, r);
            compile_agg(fs, l->a, true);
            emit(fs, OP_SET_AV_LAST);
            finish_scalar(fs, ctx);
            return;
        }
        if (l->t == N_FUNC && l->op == BI_SUBSTR) {
            // substr($s, 1, 2) = "x" is substr($s, 1, 2, "x")
            Node *f = mk_func(BI_SUBSTR, n->line);
            for (int i = 0; i < l->nk && i < 3; i++) add_kid(f, l->k[i]);
            if (f->nk == 2) add_kid(f, mk_num(1e18, n->line));
            add_kid(f, r);
            compile_func(fs, f, ctx);
            return;
        }
        if (l->t == N_FH || l->t == N_GLOBREF) {
            compile_scalar(fs, r);
            if (l->t == N_FH)
                emit1(fs, OP_CONST, const_str(fs, l->s, strlen(l->s)));
            else
                compile_scalar(fs, l->a);
            emit1(fs, OP_GLOB_ASSIGN, add_ptr(fs, (void *)fs->pkg));
            finish_scalar(fs, ctx);
            return;
        }
        if (l->t == N_MY && l->nk == 1 && (l->flags & MY_STATE)) {
            // state $x = EXPR runs once
            Node *v = l->k[0];
            LocalVar *lv = declare(fs, '$', v->s, MY_STATE);
            int at = emit3(fs, OP_STATIC_ONCE, add_ptr(fs, fs->p), lv->static_idx, -1);
            compile_scalar(fs, r);
            emit2(fs, OP_STATIC, add_ptr(fs, fs->p), lv->static_idx);
            emit1(fs, OP_SASSIGN, 0);
            patch(fs, at + 3, here(fs));
            if (ctx != CTX_VOID) emit2(fs, OP_STATIC, add_ptr(fs, fs->p), lv->static_idx);
            return;
        }
        compile_scalar(fs, r);
        compile_lv(fs, l);
        emit1(fs, OP_SASSIGN, ctx != CTX_VOID);
        return;
    }
    if (n->op == OPB_ORASSIGN || n->op == OPB_ANDASSIGN || n->op == OPB_DORASSIGN) {
        if (is_array_node(l) || is_hash_node(l)) {
            // @a ||= (...) - rare
            compile_agg(fs, l, true);
            emit(fs, is_array_node(l) ? OP_AV_COUNT : OP_HV_COUNT);
            int j = emit_jump(fs, n->op == OPB_ANDASSIGN ? OP_JMPF : OP_JMPT);
            Node *as = mk(N_ASSIGN, n->line);
            as->a = l;
            as->b = r;
            compile_expr(fs, as, CTX_VOID);
            patch(fs, j, here(fs));
            if (ctx != CTX_VOID) {
                compile_agg(fs, l, true);
                emit(fs, OP_AV_FLATTEN);
            }
            return;
        }
        compile_lv(fs, l);
        emit(fs, OP_DUP);
        int j;
        if (n->op == OPB_DORASSIGN) {
            j = emit_jump(fs, OP_DOR); // pops the copy unless it jumps
        } else if (n->op == OPB_ORASSIGN)
            j = emit_jump(fs, OP_JMPT);
        else
            j = emit_jump(fs, OP_JMPF);
        if (n->op == OPB_DORASSIGN) {
            compile_scalar(fs, r);
            emit1(fs, OP_SASSIGN2, 1);
            int j2 = emit_jump(fs, OP_JMP);
            patch(fs, j, here(fs));
            emit(fs, OP_POP); // the copy DOR kept
            patch(fs, j2, here(fs));
        } else {
            compile_scalar(fs, r);
            emit1(fs, OP_SASSIGN2, 1);
            patch(fs, j, here(fs));
        }
        finish_scalar(fs, ctx);
        return;
    }
    if (is_array_node(l) && (n->op == OPB_REPEAT || n->op == OPB_CONCAT)) {
        cdie(n->line, "Can't modify array in that assignment");
    }
    if (is_array_node(l) || is_hash_node(l)) {
        // @a += ... uses the count; push-like forms are rare
        cdie(n->line, "Can't modify array or hash in that assignment");
    }
    compile_lv(fs, l);
    compile_scalar(fs, r);
    emit1(fs, OP_ASSIGNOP, n->op);
    finish_scalar(fs, ctx);
}

static bool is_sort_var(Node *n, const char *name) { return n->t == N_SVAR && !strcmp(n->s, name); }

// sort { $a <=> $b } and friends run without calling a sub
static int sort_fast(Node *blk) {
    if (!blk || blk->t != N_BLOCK || blk->nk != 1 || blk->k[0]->t != N_EXPR) return 0;
    Node *e = blk->k[0]->a;
    if (e->t != N_BINOP || (e->op != OPB_NCMP && e->op != OPB_SCMP)) return 0;
    bool num = e->op == OPB_NCMP;
    if (is_sort_var(e->a, "a") && is_sort_var(e->b, "b")) return num ? 1 : 3;
    if (is_sort_var(e->a, "b") && is_sort_var(e->b, "a")) return num ? 2 : 4;
    return 0;
}

static void compile_mapgrep(FuncState *fs, Node *n, int ctx) {
    bool map = n->t == N_MAP;
    emit(fs, OP_PUSHMARK);
    compile_list(fs, n->b);
    int it = new_slot(fs, 0);
    emit2(fs, OP_ITER_INIT, it, 1);
    int st = new_slot(fs, 0);
    emit1(fs, OP_MARKSTATE, st);
    GV *us = gv_fetchs("main::_");
    emit1(fs, OP_SAVE_GVSV, add_ptr(fs, us));
    int top = here(fs);
    int done = emit3(fs, OP_ITER_NEXT_GV, it, add_ptr(fs, us), -1) + 3;
    int nv = fs->nv;
    if (map) {
        emit(fs, OP_PUSHMARK);
        if (n->flags & NF_BLOCK) {
            Node *b = n->a;
            for (int i = 0; i < b->nk; i++) {
                if (i < b->nk - 1) compile_stmt(fs, b->k[i]);
                else if (b->k[i]->t == N_EXPR) compile_list(fs, b->k[i]->a);
                else compile_stmt(fs, b->k[i]);
            }
        } else
            compile_list(fs, n->a);
        emit1(fs, OP_ITER_PUSH, it);
    } else {
        if (n->flags & NF_BLOCK) {
            Node *b = n->a;
            for (int i = 0; i < b->nk - 1; i++) compile_stmt(fs, b->k[i]);
            if (b->nk && b->k[b->nk - 1]->t == N_EXPR)
                compile_scalar(fs, b->k[b->nk - 1]->a);
            else {
                if (b->nk) compile_stmt(fs, b->k[b->nk - 1]);
                emit(fs, OP_UNDEF);
            }
        } else
            compile_scalar(fs, n->a);
        int j = emit_jump(fs, OP_JMPF);
        emit1(fs, OP_ITER_KEEP, it);
        patch(fs, j, here(fs));
    }
    fs->nv = nv;
    emit1(fs, OP_JMP, top);
    patch(fs, done, here(fs));
    emit1(fs, OP_UNWIND, st);
    emit2(fs, OP_ITER_RESULT, it, ctx);
}

static void compile_expr(FuncState *fs, Node *n, int ctx) {
    cur_line = n->line;
    switch (n->t) {
    case N_NUM:
        if (ctx == CTX_VOID) return;
        emit1(fs, OP_CONST, add_const(fs, (n->flags & 1) ? sv_iv(n->i) : sv_nv(n->n)));
        return;
    case N_STR:
        if (ctx == CTX_VOID) return;
        emit1(fs, OP_CONST, const_str(fs, n->s, n->slen));
        return;
    case N_INTERP:
        for (int i = 0; i < n->nk; i++) compile_scalar(fs, n->k[i]);
        emit1(fs, OP_CONCAT_N, n->nk);
        finish_scalar(fs, ctx);
        return;
    case N_STRINGIFY:
        emit(fs, OP_PUSHMARK);
        compile_list(fs, n->a);
        emit(fs, OP_JOIN_LIST);
        finish_scalar(fs, ctx);
        return;
    case N_SVAR:
        if (ctx == CTX_VOID) return;
        if (is_match_var(n->s)) {
            emit1(fs, OP_MATCHVAR, match_var_code(n->s));
            return;
        }
        push_var(fs, '$', n->s);
        return;
    case N_AVAR: case N_ARGS: case N_DEREF_AV:
        if (ctx == CTX_VOID) {
            if (n->t == N_DEREF_AV) compile_expr(fs, n->a, CTX_VOID);
            return;
        }
        if (n->t == N_AVAR && !strcmp(n->s, "-") ) {
            emit1(fs, OP_MATCHVAR, -10);
            return;
        }
        if (n->t == N_AVAR && !strcmp(n->s, "+")) {
            emit1(fs, OP_MATCHVAR, -11);
            return;
        }
        compile_agg(fs, n, false);
        emit(fs, ctx == CTX_LIST ? OP_AV_FLATTEN : OP_AV_COUNT);
        return;
    case N_HVAR: case N_DEREF_HV:
        if (ctx == CTX_VOID) return;
        compile_agg(fs, n, false);
        emit(fs, ctx == CTX_LIST ? OP_HV_FLATTEN : OP_HV_COUNT);
        return;
    case N_ARYLEN:
        compile_agg(fs, n->a, false);
        emit(fs, OP_AV_LAST);
        finish_scalar(fs, ctx);
        return;
    case N_ELEM:
        compile_agg(fs, n->a, false);
        compile_scalar(fs, n->b);
        emit1(fs, OP_AELEM, 0);
        finish_scalar(fs, ctx);
        return;
    case N_HELEM:
        compile_agg(fs, n->a, false);
        if (n->b->t == N_LIST && !(n->b->flags & NF_PAREN) && n->b->nk > 1) {
            // $h{1,2}: the keys joined with $;
            Node *j = mk_func(BI_JOIN, n->line);
            add_kid(j, mk_var(N_SVAR, ";", n->line));
            for (int i = 0; i < n->b->nk; i++) add_kid(j, n->b->k[i]);
            compile_scalar(fs, j);
        } else
            compile_scalar(fs, n->b);
        emit1(fs, OP_HELEM, 0);
        finish_scalar(fs, ctx);
        return;
    case N_SLICE:
        if (n->flags & NF_PAREN) { // (LIST)[...]
            emit(fs, OP_PUSHMARK);
            compile_list(fs, n->a);
            emit(fs, OP_PUSHMARK);
            compile_list(fs, n->b);
            emit1(fs, OP_LSLICE, ctx == CTX_VOID ? CTX_SCALAR : ctx);
            if (ctx == CTX_VOID) emit(fs, OP_POP);
            return;
        }
        int lv = slice_lv;
        slice_lv = 0;
        emit(fs, OP_PUSHMARK);
        compile_list(fs, n->b);
        compile_agg(fs, n->a, lv);
        emit1(fs, OP_ASLICE, (ctx == CTX_VOID ? CTX_SCALAR : ctx) | (lv << 4));
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    case N_HSLICE: case N_KVSLICE: {
        int lv = slice_lv;
        slice_lv = 0;
        emit(fs, OP_PUSHMARK);
        compile_list(fs, n->b);
        compile_agg(fs, n->a, lv);
        emit1(fs, n->t == N_HSLICE ? OP_HSLICE : OP_KVSLICE, (ctx == CTX_VOID ? CTX_SCALAR : ctx) | (lv << 4));
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    }
    case N_DEREF_SV:
        compile_scalar(fs, n->a);
        emit1(fs, OP_RV2SV, 0);
        finish_scalar(fs, ctx);
        return;
    case N_DEREF_CALL:
        emit(fs, OP_PUSHMARK);
        compile_args(fs, n);
        compile_scalar(fs, n->a);
        emit2(fs, OP_CALL_SV, ctx, (n->flags & NF_NOARGS) ? 1 : 0);
        return;
    case N_ANONARRAY:
        emit(fs, OP_PUSHMARK);
        if (n->a) compile_list(fs, n->a);
        emit(fs, OP_ANONLIST);
        finish_scalar(fs, ctx);
        return;
    case N_ANONHASH:
        emit(fs, OP_PUSHMARK);
        if (n->a) compile_list(fs, n->a);
        emit(fs, OP_ANONHASH);
        finish_scalar(fs, ctx);
        return;
    case N_ANONSUB: {
        Proto *p = compile_sub(fs, n->a, "__ANON__", fs->pkg, false, n->line);
        emit1(fs, OP_ANONSUB, add_ptr(fs, p));
        finish_scalar(fs, ctx);
        return;
    }
    case N_REFGEN: {
        Node *a = n->a;
        if (a->t == N_FUNCVAR) {
            emit1(fs, OP_FUNCREF, add_ptr(fs, sub_gv_for(fs, a->s)));
        } else if (a->t == N_CALL && (a->flags & NF_AMP) && 0) {
        } else if (is_array_node(a) || is_hash_node(a)) {
            compile_agg(fs, a, true);
            emit(fs, OP_REFGEN);
        } else if (a->t == N_LIST && (a->flags & NF_PAREN)) {
            emit(fs, OP_PUSHMARK);
            for (int i = 0; i < a->nk; i++) {
                Node *k = a->k[i];
                if (is_array_node(k) || is_hash_node(k)) {
                    compile_agg(fs, k, true);
                    emit(fs, is_array_node(k) ? OP_AV_FLATTEN : OP_HV_FLATTEN);
                } else if (lvalue_able(k))
                    compile_lv(fs, k);
                else
                    compile_list(fs, k);
            }
            emit(fs, OP_REFGEN_LIST);
            if (ctx != CTX_LIST) emit(fs, OP_SCALAR_LAST);
            if (ctx == CTX_VOID) emit(fs, OP_POP);
            return;
        } else if (a->t == N_MY && a->nk > 1) {
            emit(fs, OP_PUSHMARK);
            compile_lv(fs, a);
            emit(fs, OP_REFGEN_LIST);
            if (ctx != CTX_LIST) emit(fs, OP_SCALAR_LAST);
            if (ctx == CTX_VOID) emit(fs, OP_POP);
            return;
        } else if (a->t == N_FH) {
            emit1(fs, OP_FH, add_ptr(fs, gv_fetch(fs->pkg, a->s, strlen(a->s), true)));
        } else if (a->t == N_ANONSUB) {
            compile_scalar(fs, a);
            emit(fs, OP_REFGEN);
        } else if (lvalue_able(a)) {
            compile_lv(fs, a);
            emit(fs, OP_REFGEN);
        } else if (a->t == N_DEREF_CALL || a->t == N_CALL) {
            compile_scalar(fs, a);
            emit(fs, OP_REFGEN);
        } else {
            compile_scalar(fs, a);
            emit(fs, OP_REFGEN);
        }
        finish_scalar(fs, ctx);
        return;
    }
    case N_BINOP:
        if (n->op == OPB_LIST_REPEAT) {
            emit(fs, OP_PUSHMARK);
            compile_list(fs, n->a);
            compile_scalar(fs, n->b);
            emit1(fs, OP_LIST_REPEAT, ctx == CTX_VOID ? CTX_SCALAR : ctx);
            if (ctx == CTX_VOID) emit(fs, OP_POP);
            return;
        }
        compile_scalar(fs, n->a);
        compile_scalar(fs, n->b);
        emit1(fs, OP_BIN, n->op);
        finish_scalar(fs, ctx);
        return;
    case N_LOGAND: case N_LOGOR: case N_DOR: {
        if (ctx == CTX_VOID) {
            compile_scalar(fs, n->a);
            int j;
            if (n->t == N_DOR) {
                j = emit_jump(fs, OP_DOR);
                compile_expr(fs, n->b, CTX_VOID);
                int j2 = emit_jump(fs, OP_JMP);
                patch(fs, j, here(fs));
                emit(fs, OP_POP);
                patch(fs, j2, here(fs));
                return;
            }
            j = emit_jump(fs, n->t == N_LOGAND ? OP_JMPF : OP_JMPT);
            compile_expr(fs, n->b, CTX_VOID);
            patch(fs, j, here(fs));
            return;
        }
        compile_scalar(fs, n->a);
        int j = emit_jump(fs, n->t == N_LOGAND ? OP_AND : n->t == N_LOGOR ? OP_OR : OP_DOR);
        compile_expr(fs, n->b, ctx);
        patch(fs, j, here(fs));
        return;
    }
    case N_NOT:
        if (n->a->t == N_LIST && n->a->nk == 0) {
            emit1(fs, OP_CONST, add_const(fs, sv_iv(1)));
        } else {
            compile_scalar(fs, n->a);
            emit(fs, OP_NOT);
        }
        finish_scalar(fs, ctx);
        return;
    case N_NEG:
        compile_scalar(fs, n->a);
        emit(fs, OP_NEG);
        finish_scalar(fs, ctx);
        return;
    case N_BITNOT:
        compile_scalar(fs, n->a);
        emit(fs, OP_BITNOT);
        finish_scalar(fs, ctx);
        return;
    case N_TERNARY: {
        compile_scalar(fs, n->a);
        int jf = emit_jump(fs, OP_JMPF);
        compile_expr(fs, n->b, ctx);
        int je = emit_jump(fs, OP_JMP);
        patch(fs, jf, here(fs));
        compile_expr(fs, n->c, ctx);
        patch(fs, je, here(fs));
        return;
    }
    case N_ASSIGN:
        compile_assign(fs, n, ctx);
        return;
    case N_PREINC: case N_PREDEC: case N_POSTINC: case N_POSTDEC:
        compile_lv(fs, n->a);
        emit(fs, n->t == N_PREINC ? OP_PREINC : n->t == N_PREDEC ? OP_PREDEC : n->t == N_POSTINC ? OP_POSTINC : OP_POSTDEC);
        finish_scalar(fs, ctx);
        return;
    case N_RANGE:
        if (ctx == CTX_LIST) {
            compile_scalar(fs, n->a);
            compile_scalar(fs, n->b);
            emit1(fs, OP_RANGE, 0);
            return;
        }
        // a flip-flop in scalar context is not supported: false
        compile_expr(fs, n->a, CTX_VOID);
        compile_expr(fs, n->b, CTX_VOID);
        if (ctx != CTX_VOID) emit1(fs, OP_CONST, const_str(fs, "", 0));
        return;
    case N_LIST:
        if (ctx == CTX_LIST) {
            for (int i = 0; i < n->nk; i++) compile_list(fs, n->k[i]);
            return;
        }
        if (n->nk == 0) {
            if (ctx == CTX_SCALAR) emit(fs, OP_UNDEF);
            return;
        }
        for (int i = 0; i < n->nk - 1; i++) compile_expr(fs, n->k[i], CTX_VOID);
        compile_expr(fs, n->k[n->nk - 1], ctx);
        return;
    case N_MY:
        if (ctx == CTX_VOID) {
            compile_my_intro(fs, n);
            return;
        }
        if (ctx == CTX_SCALAR && n->nk == 1 && n->k[0]->t == N_SVAR) {
            compile_lv(fs, n);
            return;
        }
        compile_my_intro(fs, n);
        if (ctx == CTX_SCALAR) {
            emit(fs, OP_UNDEF);
            return;
        }
        for (int i = 0; i < n->nk; i++) {
            Node *v = n->k[i];
            if (v->t == N_SVAR) push_var(fs, '$', v->s);
            else if (v->t == N_AVAR) {
                push_var(fs, '@', v->s);
                emit(fs, OP_AV_FLATTEN);
            } else if (v->t == N_HVAR) {
                push_var(fs, '%', v->s);
                emit(fs, OP_HV_FLATTEN);
            }
        }
        return;
    case N_LOCAL:
        compile_lv(fs, n);
        if (ctx == CTX_VOID) {
            int cnt = n->a->t == N_LIST ? n->a->nk : 1;
            for (int i = 0; i < cnt; i++) emit(fs, OP_POP);
        } else if (is_array_node(n->a) || is_hash_node(n->a)) {
            if (ctx == CTX_LIST) emit(fs, is_array_node(n->a) ? OP_AV_FLATTEN : OP_HV_FLATTEN);
            else emit(fs, is_array_node(n->a) ? OP_AV_COUNT : OP_HV_COUNT);
        }
        return;
    case N_MATCH:
        compile_match(fs, n, ctx);
        return;
    case N_SUBST:
        compile_subst(fs, n, ctx);
        return;
    case N_TRANS:
        compile_trans(fs, n, ctx);
        return;
    case N_CALL: {
        if ((n->flags & NF_CLASS) && !(n->flags & NF_PAREN) && n->nk == 0) {
            // a bareword: a sub call if such a sub exists when it runs, else a string
            GV *g = sub_gv_for(fs, n->s);
            emit3(fs, OP_BAREWORD, add_ptr(fs, g), const_str(fs, n->s, strlen(n->s)), ctx);
            return;
        }
        GV *g = sub_gv_for(fs, n->s);
        if ((n->flags & NF_AMP) && !(n->flags & NF_PAREN)) {
            emit2(fs, OP_CALL_AMP, add_ptr(fs, g), ctx);
            return;
        }
        emit(fs, OP_PUSHMARK);
        compile_args(fs, n);
        emit2(fs, OP_CALL, add_ptr(fs, g), ctx);
        return;
    }
    case N_FUNCVAR: {
        // &foo; - call with the current @_
        GV *g = sub_gv_for(fs, n->s);
        emit2(fs, OP_CALL_AMP, add_ptr(fs, g), ctx);
        return;
    }
    case N_METHOD: {
        emit(fs, OP_PUSHMARK);
        compile_scalar(fs, n->a);
        compile_args(fs, n);
        if (n->b) {
            compile_scalar(fs, n->b);
            emit1(fs, OP_METHOD_DYN, ctx);
        } else {
            const char *name = n->s;
            int super = 0;
            if (!strncmp(name, "SUPER::", 7)) {
                name += 7;
                super = 1;
            }
            emit3(fs, OP_METHOD, const_str(fs, name, strlen(name)), ctx, super ? add_ptr(fs, (void *)fs->pkg) : -1);
        }
        return;
    }
    case N_FUNC:
        compile_func(fs, n, ctx);
        return;
    case N_UNDEF:
        if (!n->a) {
            if (ctx != CTX_VOID) emit(fs, OP_UNDEF);
            return;
        }
        if (n->a->t == N_FUNCVAR) {
            emit1(fs, OP_FUNCREF, add_ptr(fs, sub_gv_for(fs, n->a->s)));
            emit1(fs, OP_UNDEF_X, 'c');
        } else if (is_array_node(n->a) || is_hash_node(n->a)) {
            compile_agg(fs, n->a, true);
            emit1(fs, OP_UNDEF_X, is_array_node(n->a) ? 'a' : 'h');
        } else {
            compile_lv(fs, n->a);
            emit1(fs, OP_UNDEF_X, 's');
        }
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    case N_FILETEST:
        if (n->a->t == N_FH)
            emit1(fs, OP_CONST, const_str(fs, n->a->s, strlen(n->a->s)));
        else
            compile_scalar(fs, n->a);
        emit1(fs, OP_FILETEST, n->op | ((n->a->t == N_FH) << 8));
        finish_scalar(fs, ctx);
        return;
    case N_BACKTICK:
        compile_scalar(fs, n->a);
        emit1(fs, OP_BACKTICK, ctx == CTX_VOID ? CTX_SCALAR : ctx);
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    case N_READLINE:
        if (n->a)
            compile_scalar(fs, n->a);
        else
            emit1(fs, OP_FH, add_ptr(fs, gv_fetch(fs->pkg, n->s, strlen(n->s), true)));
        emit1(fs, OP_READLINE, ctx == CTX_VOID ? CTX_SCALAR : ctx);
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    case N_GLOBPAT: {
        Node *f = mk_func(BI_GLOB, n->line);
        add_kid(f, n->a);
        compile_func(fs, f, ctx);
        return;
    }
    case N_WANTARRAY:
        emit(fs, OP_WANTARRAY);
        finish_scalar(fs, ctx);
        return;
    case N_DO_BLOCK: {
        Node *b = n->a;
        int nv = fs->nv;
        push_block(fs);
        int ph = emit1(fs, OP_NOP, 0);
        int st = -1;
        for (int i = 0; i < b->nk; i++) {
            Node *s = b->k[i];
            if (i < b->nk - 1) {
                compile_stmt(fs, s);
                continue;
            }
            if (s->t == N_EXPR)
                compile_expr(fs, s->a, ctx);
            else if (s->t == N_IF && !(s->flags & NF_POSTFIX)) {
                // the value of an if/else is that of the branch taken
                Node *cur = s;
                int *ends = NULL, nends = 0;
                while (cur && cur->t == N_IF) {
                    compile_scalar(fs, cur->a);
                    int jf = emit_jump(fs, OP_JMPF);
                    Node *dob = mk(N_DO_BLOCK, cur->line);
                    dob->a = cur->b;
                    compile_expr(fs, dob, ctx);
                    ends = xrealloc(ends, (nends + 1) * sizeof(int));
                    ends[nends++] = emit_jump(fs, OP_JMP);
                    patch(fs, jf, here(fs));
                    cur = cur->c;
                }
                if (cur) {
                    Node *dob = mk(N_DO_BLOCK, cur->line);
                    dob->a = cur;
                    compile_expr(fs, dob, ctx);
                } else if (ctx == CTX_SCALAR)
                    emit(fs, OP_UNDEF);
                for (int k = 0; k < nends; k++) patch(fs, ends[k], here(fs));
                free(ends);
            } else {
                compile_stmt(fs, s);
                if (ctx == CTX_SCALAR) emit(fs, OP_UNDEF);
            }
        }
        if (b->nk == 0 && ctx == CTX_SCALAR) emit(fs, OP_UNDEF);
        if (fs->block_local[fs->nblocks - 1]) {
            st = new_slot(fs, 0);
            fs->p->code[ph] = OP_MARKSTATE;
            fs->p->code[ph + 1] = st;
            emit1(fs, OP_UNWIND, st | (1 << 30)); // keep the value on the stack
        }
        fs->nblocks--;
        fs->nv = nv;
        return;
    }
    case N_EVAL_BLOCK: {
        Proto *p = compile_sub(fs, n->a, "(eval)", fs->pkg, true, n->line);
        emit1(fs, OP_ANONSUB, add_ptr(fs, p));
        emit1(fs, OP_EVAL_CALL, ctx);
        return;
    }
    case N_EVAL_STR: {
        compile_scalar(fs, n->a);
        // what the code may refer to: every lexical in sight
        EvalScope *sc = xcalloc(1, sizeof *sc);
        sc->pkg = fs->pkg;
        for (FuncState *o = fs; o; o = o->outer)
            for (int i = o->nv - 1; i >= 0; i--) {
                const char *key = o->v[i].key;
                bool dup = false;
                for (int k = 0; k < sc->nv; k++)
                    if (!strcmp(sc->v[k].key, key)) dup = true;
                if (dup) continue;
                VarRef r;
                if (!resolve_lex(fs, key, &r)) continue;
                sc->v = xrealloc(sc->v, (sc->nv + 1) * sizeof(LocalVar));
                LocalVar *e = &sc->v[sc->nv++];
                memset(e, 0, sizeof *e);
                e->key = xstrdup(key);
                e->slot = r.idx;
                if (r.kind == VAR_CAP) e->is_cap = true;
                else if (r.kind == VAR_GV) {
                    e->our = true;
                    e->pkg = r.gv->pkg;
                    e->slot = -1;
                } else if (r.kind == VAR_STATIC) {
                    e->state = true;
                    e->static_idx = r.idx;
                    e->sp = r.sp;
                    e->slot = -1;
                }
            }
        emit2(fs, OP_EVAL_STR, ctx, add_ptr(fs, sc));
        return;
    }
    case N_DO_FILE: {
        Node *f = mk_func(BI_REQUIRE, n->line);
        add_kid(f, n->a ? n->a : mk_dollar_underscore(n->line));
        emit(fs, OP_PUSHMARK);
        compile_scalar(fs, f->k[0]);
        emit1(fs, OP_CONST, add_const(fs, sv_iv(2))); // do FILE
        emit2(fs, OP_FUNC, BI_REQUIRE, CTX_SCALAR);
        finish_scalar(fs, ctx);
        return;
    }
    case N_SORT: {
        emit(fs, OP_PUSHMARK);
        compile_list(fs, n->b);
        int fast = 0;
        int has_cmp = 0;
        if (n->a) {
            if (n->flags & NF_BLOCK) {
                fast = sort_fast(n->a);
                if (!fast) {
                    Proto *p = compile_sub(fs, n->a, "__ANON__", fs->pkg, false, n->line);
                    emit1(fs, OP_ANONSUB, add_ptr(fs, p));
                    has_cmp = 1;
                }
            } else if (n->a->t == N_FUNCVAR) {
                emit1(fs, OP_FUNCREF, add_ptr(fs, sub_gv_for(fs, n->a->s)));
                has_cmp = 1;
            } else {
                compile_scalar(fs, n->a);
                has_cmp = 1;
            }
        }
        emit2(fs, OP_SORT, fast | (has_cmp << 4) | (add_ptr(fs, (void *)fs->pkg) << 8), ctx == CTX_VOID ? CTX_SCALAR : ctx);
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    }
    case N_MAP: case N_GREP:
        compile_mapgrep(fs, n, ctx == CTX_VOID ? CTX_SCALAR : ctx);
        if (ctx == CTX_VOID) emit(fs, OP_POP);
        return;
    case N_PRINT:
        emit(fs, OP_PUSHMARK);
        if (n->a) {
            if (n->a->t == N_FH)
                emit1(fs, OP_FH, add_ptr(fs, gv_fetch(fs->pkg, n->a->s, strlen(n->a->s), true)));
            else
                compile_scalar(fs, n->a);
        } else
            emit(fs, OP_UNDEF);
        compile_list(fs, n->b);
        emit1(fs, OP_PRINT, n->op);
        finish_scalar(fs, ctx);
        return;
    case N_FH:
        emit1(fs, OP_FH, add_ptr(fs, gv_fetch(fs->pkg, n->s, strlen(n->s), true)));
        finish_scalar(fs, ctx);
        return;
    case N_GLOBREF:
        compile_scalar(fs, n->a);
        finish_scalar(fs, ctx);
        return;
    case N_RETURN:
        if (!fs->in_sub && fs->p->is_main && 0) {
        }
        compile_return_value(fs, n->a);
        return;
    case N_LAST: case N_NEXT: case N_REDO: {
        Loop *lp = NULL;
        for (int i = fs->nloops - 1; i >= 0; i--)
            if (!n->s || (fs->loops[i].label && !strcmp(fs->loops[i].label, n->s))) {
                lp = &fs->loops[i];
                break;
            }
        if (!lp) {
            // out of a sub into the caller's loop is not supported
            emit1(fs, OP_DIE_NOLOOP, n->t == N_LAST ? 'l' : n->t == N_NEXT ? 'n' : 'r');
            if (ctx == CTX_SCALAR) emit(fs, OP_UNDEF);
            return;
        }
        if (n->t == N_LAST) {
            emit1(fs, OP_UNWIND, lp->break_state);
            int j = emit_jump(fs, OP_JMP);
            lp->breaks = xrealloc(lp->breaks, (lp->nbreaks + 1) * sizeof(int));
            lp->breaks[lp->nbreaks++] = j;
        } else if (n->t == N_NEXT) {
            emit1(fs, OP_UNWIND, lp->next_state);
            int j = emit_jump(fs, OP_JMP);
            lp->nexts = xrealloc(lp->nexts, (lp->nnexts + 1) * sizeof(int));
            lp->nexts[lp->nnexts++] = j;
        } else {
            emit1(fs, OP_UNWIND, lp->next_state);
            emit1(fs, OP_JMP, lp->redo_target);
        }
        if (ctx == CTX_SCALAR) emit(fs, OP_UNDEF); // never reached
        return;
    }
    case N_GOTO_SUB:
        // goto &sub: call it with @_ and return what it returns
        emit(fs, OP_PUSHMARK);
        emit(fs, OP_PUSHMARK);
        emit(fs, OP_ARGS);
        emit(fs, OP_AV_FLATTEN);
        if (n->a->t == N_FUNCVAR)
            emit1(fs, OP_FUNCREF, add_ptr(fs, sub_gv_for(fs, n->a->s)));
        else
            compile_scalar(fs, n->a);
        emit2(fs, OP_CALL_SV, CTX_LIST, 0);
        emit(fs, OP_RETURN);
        return;
    case N_FLIPFLOP: case N_STUB:
        if (ctx != CTX_VOID) emit(fs, OP_UNDEF);
        return;
    }
    cdie(n->line, "internal error: can't compile node %d", n->t);
}

// --- statements --------------------------------------------------------------

static Loop *push_loop(FuncState *fs, const char *label) {
    if (fs->nloops == fs->caploops) {
        fs->caploops = fs->caploops ? fs->caploops * 2 : 8;
        fs->loops = xrealloc(fs->loops, fs->caploops * sizeof(Loop));
    }
    Loop *l = &fs->loops[fs->nloops++];
    memset(l, 0, sizeof *l);
    l->label = label;
    return l;
}

static void pop_loop(FuncState *fs, int break_target, int next_target) {
    Loop *l = &fs->loops[fs->nloops - 1];
    for (int i = 0; i < l->nbreaks; i++) patch(fs, l->breaks[i], break_target);
    for (int i = 0; i < l->nnexts; i++) patch(fs, l->nexts[i], next_target);
    free(l->breaks);
    free(l->nexts);
    fs->nloops--;
}

static void compile_cond_jump(FuncState *fs, Node *c, bool jump_if_true, int *at) {
    if (c->t == N_NOT && !(c->a->t == N_LIST && c->a->nk == 0)) {
        compile_scalar(fs, c->a);
        *at = emit_jump(fs, jump_if_true ? OP_JMPF : OP_JMPT);
        return;
    }
    compile_scalar(fs, c);
    *at = emit_jump(fs, jump_if_true ? OP_JMPT : OP_JMPF);
}

static void compile_block(FuncState *fs, Node *b) {
    int nv = fs->nv;
    push_block(fs);
    int ph = emit1(fs, OP_NOP, 0);
    for (int i = 0; i < b->nk; i++) compile_stmt(fs, b->k[i]);
    if (fs->block_local[fs->nblocks - 1]) {
        int st = new_slot(fs, 0);
        fs->p->code[ph] = OP_MARKSTATE;
        fs->p->code[ph + 1] = st;
        emit1(fs, OP_UNWIND, st);
    }
    // the block's lexicals go away: objects in them are destroyed now
    for (int i = nv; i < fs->nv; i++)
        if (!fs->v[i].our && !fs->v[i].state && fs->v[i].slot >= 0) emit1(fs, OP_PADFREE, fs->v[i].slot);
    fs->nblocks--;
    fs->nv = nv;
}

static void compile_body_stmt(FuncState *fs, Node *n) {
    if (n->t == N_BLOCK) compile_block(fs, n);
    else compile_stmt(fs, n);
}

static void compile_foreach(FuncState *fs, Node *n) {
    int nv = fs->nv;
    Node *list = n->b;
    int it = new_slot(fs, 0);
    // a single range runs without making the list
    Node *only = list;
    if (only->t == N_LIST && only->nk == 1) only = only->k[0];
    if (only->t == N_RANGE) {
        compile_scalar(fs, only->a);
        compile_scalar(fs, only->b);
        emit1(fs, OP_ITER_RANGE, it);
    } else {
        emit(fs, OP_PUSHMARK);
        compile_list(fs, list);
        emit2(fs, OP_ITER_INIT, it, 0);
    }
    Loop *lp = push_loop(fs, n->s);
    lp->break_state = new_slot(fs, 0);
    emit1(fs, OP_MARKSTATE, lp->break_state);
    // the loop variable
    int var_slot = -1;
    GV *var_gv = NULL;
    if (n->a && n->a->t == N_MY) {
        Node *v = n->a->k[0];
        if (n->a->flags & MY_OUR) {
            declare(fs, '$', v->s, MY_OUR);
            var_gv = gv_fetch(fs->pkg, v->s, strlen(v->s), true);
        } else {
            LocalVar *lv = declare(fs, '$', v->s, MY_MY);
            var_slot = lv->slot;
        }
    } else if (n->a) {
        VarRef r;
        resolve(fs, '$', n->a->s, &r);
        if (r.kind == VAR_PAD)
            var_slot = r.idx;
        else if (r.kind == VAR_GV)
            var_gv = r.gv;
        else
            cdie(n->line, "Can't use a captured variable as the loop variable");
    } else
        var_gv = gv_fetchs("main::_");
    if (var_gv) emit1(fs, OP_SAVE_GVSV, add_ptr(fs, var_gv));
    fs->loops[fs->nloops - 1].next_state = new_slot(fs, 0);
    lp = &fs->loops[fs->nloops - 1];
    emit1(fs, OP_MARKSTATE, lp->next_state);
    int top = here(fs);
    int done;
    if (var_gv)
        done = emit3(fs, OP_ITER_NEXT_GV, it, add_ptr(fs, var_gv), -1) + 3;
    else
        done = emit3(fs, OP_ITER_NEXT_PAD, it, var_slot, -1) + 3;
    lp->redo_target = here(fs);
    compile_body_stmt(fs, n->c);
    int next_target = here(fs);
    emit1(fs, OP_UNWIND, fs->loops[fs->nloops - 1].next_state);
    if (n->d) compile_block(fs, n->d);
    emit1(fs, OP_JMP, top);
    patch(fs, done, here(fs));
    int brk = here(fs);
    pop_loop(fs, brk, next_target);
    emit1(fs, OP_UNWIND, lp->break_state);
    fs->nv = nv;
}

static void compile_stmt(FuncState *fs, Node *n) {
    if (!n) return;
    cur_line = n->line;
    switch (n->t) {
    case N_EXPR:
        compile_expr(fs, n->a, CTX_VOID);
        return;
    case N_NOP: case N_USE:
        return;
    case N_BLOCK:
        if (n->flags & NF_LOOPBLOCK) {
            Loop *lp = push_loop(fs, n->s);
            lp->break_state = lp->next_state = new_slot(fs, 0);
            emit1(fs, OP_MARKSTATE, lp->break_state);
            lp->redo_target = here(fs);
            compile_block(fs, n);
            int end = here(fs);
            int st = lp->break_state;
            pop_loop(fs, end, end);
            emit1(fs, OP_UNWIND, st);
            return;
        }
        compile_block(fs, n);
        return;
    case N_IF: {
        int jf;
        int nv = fs->nv;
        compile_cond_jump(fs, n->a, false, &jf);
        compile_body_stmt(fs, n->b);
        if (n->c) {
            int je = emit_jump(fs, OP_JMP);
            patch(fs, jf, here(fs));
            compile_body_stmt(fs, n->c);
            patch(fs, je, here(fs));
        } else
            patch(fs, jf, here(fs));
        if (!(n->flags & NF_POSTFIX)) fs->nv = nv;
        return;
    }
    case N_WHILE: {
        int nv = fs->nv;
        Loop *lp = push_loop(fs, n->s);
        lp->break_state = lp->next_state = new_slot(fs, 0);
        emit1(fs, OP_MARKSTATE, lp->break_state);
        int top = here(fs);
        int jf;
        bool until = n->flags & NF_UNTIL;
        compile_cond_jump(fs, n->a, until, &jf);
        fs->loops[fs->nloops - 1].redo_target = here(fs);
        compile_body_stmt(fs, n->b);
        int next_target = here(fs);
        if (n->c) compile_block(fs, n->c);
        emit1(fs, OP_JMP, top);
        patch(fs, jf, here(fs));
        int st = fs->loops[fs->nloops - 1].break_state;
        pop_loop(fs, here(fs), next_target);
        emit1(fs, OP_UNWIND, st);
        fs->nv = nv;
        return;
    }
    case N_DO_WHILE: {
        int top = here(fs);
        Node *d = mk(N_DO_BLOCK, n->line);
        d->a = n->a;
        compile_expr(fs, d, CTX_VOID);
        int j;
        compile_cond_jump(fs, n->b, !(n->flags & NF_UNTIL), &j);
        patch(fs, j, top);
        return;
    }
    case N_FOR_C: {
        int nv = fs->nv;
        if (n->a) compile_expr(fs, n->a, CTX_VOID);
        Loop *lp = push_loop(fs, n->s);
        lp->break_state = lp->next_state = new_slot(fs, 0);
        emit1(fs, OP_MARKSTATE, lp->break_state);
        int top = here(fs);
        int jf = -1;
        if (n->b) compile_cond_jump(fs, n->b, false, &jf);
        fs->loops[fs->nloops - 1].redo_target = here(fs);
        compile_body_stmt(fs, n->d);
        int next_target = here(fs);
        if (n->c) compile_expr(fs, n->c, CTX_VOID);
        emit1(fs, OP_JMP, top);
        if (jf >= 0) patch(fs, jf, here(fs));
        int st = fs->loops[fs->nloops - 1].break_state;
        pop_loop(fs, here(fs), next_target);
        emit1(fs, OP_UNWIND, st);
        fs->nv = nv;
        return;
    }
    case N_FOREACH:
        compile_foreach(fs, n);
        return;
    case N_SUBDEF: {
        const char *pkg = n->x ? (const char *)n->x : fs->pkg;
        if (!strcmp(n->s, "END")) {
            Proto *p = compile_sub(fs, n->a, "END", pkg, false, n->line);
            register_end_block(p);
            return;
        }
        GV *g = gv_fetch(pkg, n->s, strlen(n->s), true);
        Proto *p = compile_sub(fs, n->a, g->name, pkg, false, n->line);
        CV *cv = g->cv && !g->cv->p && !g->cv->fn && !g->cv->constval ? g->cv : NULL; // a stub from \&name
        if (cv) INC(cv);
        else cv = cv_new();
        cv->p = p;
        cv->name = g->name;
        cv->pkg = pkg;
        cv->ncaps = p->ncaps;
        cv->caps = xcalloc(p->ncaps ? p->ncaps : 1, sizeof(Obj *));
        CV *old = g->cv;
        g->cv = cv;
        DEC(old);
        if (p->ncaps) {
            if (fs->p->is_main && !fs->in_sub) {
                Proto *mp = fs->p;
                mp->binds = xrealloc(mp->binds, (mp->nbinds + 1) * sizeof(CV *));
                mp->binds[mp->nbinds++] = cv;
                INC(cv);
            } else
                emit1(fs, OP_BINDSUB, add_ptr(fs, cv));
        }
        return;
    }
    case N_PACKAGE:
        if (n->a) {
            const char *old = fs->pkg;
            fs->pkg = intern(n->s);
            emit1(fs, OP_SETPKG, add_ptr(fs, (void *)fs->pkg));
            compile_block(fs, n->a);
            fs->pkg = old;
            emit1(fs, OP_SETPKG, add_ptr(fs, (void *)fs->pkg));
        } else {
            fs->pkg = intern(n->s);
            emit1(fs, OP_SETPKG, add_ptr(fs, (void *)fs->pkg));
        }
        return;
    default:
        compile_expr(fs, n, CTX_VOID);
    }
}

// a sub's body: the value of the last statement is what it returns
static void compile_body_return(FuncState *fs, Node *b) {
    for (int i = 0; i < b->nk; i++) {
        Node *s = b->k[i];
        if (i < b->nk - 1) {
            compile_stmt(fs, s);
            continue;
        }
        if (s->t == N_EXPR) {
            if (s->a->t == N_RETURN) compile_expr(fs, s->a, CTX_VOID);
            else compile_return_value(fs, s->a);
        } else if (s->t == N_IF && !(s->flags & NF_POSTFIX)) {
            Node *cur = s;
            while (cur && cur->t == N_IF) {
                int jf;
                compile_cond_jump(fs, cur->a, false, &jf);
                int nv = fs->nv;
                push_block(fs);
                int ph = emit1(fs, OP_NOP, 0);
                compile_body_return(fs, cur->b);
                if (fs->block_local[fs->nblocks - 1]) {
                    int st = new_slot(fs, 0);
                    fs->p->code[ph] = OP_MARKSTATE;
                    fs->p->code[ph + 1] = st;
                }
                fs->nblocks--;
                fs->nv = nv;
                patch(fs, jf, here(fs));
                cur = cur->c;
            }
            if (cur) {
                int nv = fs->nv;
                compile_body_return(fs, cur);
                fs->nv = nv;
            }
        } else if (s->t == N_BLOCK && !(s->flags & NF_LOOPBLOCK)) {
            int nv = fs->nv;
            compile_body_return(fs, s);
            fs->nv = nv;
        } else
            compile_stmt(fs, s);
    }
    emit(fs, OP_PUSHMARK);
    emit(fs, OP_RETURN);
}

static Proto *compile_sub(FuncState *outer, Node *body, const char *name, const char *pkg, bool is_eval, int line) {
    FuncState fs = {0};
    fs.p = proto_new(name, pkg);
    fs.p->outer = outer ? outer->p : NULL;
    fs.outer = outer;
    fs.pkg = pkg;
    fs.in_sub = true;
    int saved_line = cur_line;
    cur_line = line;
    push_block(&fs);
    compile_body_return(&fs, body);
    fs.nblocks--;
    cur_line = saved_line;
    for (int i = 0; i < fs.nv; i++) free(fs.v[i].key);
    free(fs.v);
    free(fs.loops);
    free(fs.block_local);
    (void)is_eval;
    return fs.p;
}

// the whole file: a main sub
static Proto *compile_program(Node *prog, const char *pkg, bool want_value) {
    FuncState fs = {0};
    fs.p = proto_new("main", pkg);
    fs.p->is_main = true;
    fs.pkg = pkg;
    push_block(&fs);
    if (want_value)
        compile_body_return(&fs, prog);
    else {
        for (int i = 0; i < prog->nk; i++) compile_stmt(&fs, prog->k[i]);
        emit(&fs, OP_PUSHMARK);
        emit(&fs, OP_RETURN);
    }
    for (int i = 0; i < fs.nv; i++) free(fs.v[i].key);
    free(fs.v);
    free(fs.loops);
    free(fs.block_local);
    return fs.p;
}

// prints the bytecode (perl -D)
static void disassemble(Proto *p, int depth) {
    fprintf(stderr, "%*s== %s (%d pad slots, %d captures)\n", depth * 2, "", p->name, p->npad, p->ncaps);
    for (int pc = 0; pc < p->ncode;) {
        int op = p->code[pc];
        fprintf(stderr, "%*s%5d  line %-4d %-14s", depth * 2, "", pc, p->lines[pc], op < OP_NUM_OPS ? op_names[op] : "?");
        int na = op < OP_NUM_OPS ? op_nargs[op] : 0;
        for (int i = 1; i <= na; i++) fprintf(stderr, " %d", p->code[pc + i]);
        if (op == OP_CONST) {
            size_t l;
            const char *s = sv_str(p->consts[p->code[pc + 1]], &l);
            fprintf(stderr, "    ; ");
            for (size_t i = 0; i < l && i < 40; i++) fputc(s[i] == '\n' ? ' ' : s[i], stderr);
        } else if (op == OP_GVSV || op == OP_GVAV || op == OP_GVHV || op == OP_CALL || op == OP_FH) {
            GV *g = p->ptrs[p->code[pc + 1]];
            fprintf(stderr, "    ; %s", g->name);
        } else if (op == OP_FUNC)
            fprintf(stderr, "    ; %s", builtin_name(p->code[pc + 1]));
        else if (op == OP_METHOD)
            fprintf(stderr, "    ; ->%s", p->consts[p->code[pc + 1]]->pv);
        fputc('\n', stderr);
        pc += 1 + na;
    }
    for (int i = 0; i < p->nptrs; i++) {
        // nested subs
        for (int pc = 0; pc < p->ncode;) {
            int op = p->code[pc];
            if ((op == OP_ANONSUB) && p->code[pc + 1] == i) {
                disassemble((Proto *)p->ptrs[i], depth + 1);
                break;
            }
            pc += 1 + (op < OP_NUM_OPS ? op_nargs[op] : 0);
        }
    }
}
