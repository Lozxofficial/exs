// The compiler: syntax tree to bytecode for the stack VM (vm.c).
#include "node.h"
#include "ops.h"

#define OP_NAME(n, a) #n,
const char *op_names[] = {OPS(OP_NAME)};
#undef OP_NAME
#define OP_LEN(n, a) a + 1,
const int op_len[] = {OPS(OP_LEN)};
#undef OP_LEN

typedef struct Loop {
    int start, brk, nxt, redo; // labels
    int depth;                 // stack depth at the loop
    struct Loop *prev;
} Loop;

typedef struct C {
    Iseq *is;
    Scope *sc;
    struct C *parent;
    Loop *loop;
    int depth, maxdepth;
    int *lpos, *ldepth;
    int nlabels, clabels;
    int *patch;
    int npatch, cpatch;
    int line;
    int retry_label, retry_depth; // in a rescue clause
    int ensure_depth;             // > 0 inside begin/ensure
    Node *def_params;             // the method's parameters (for zsuper)
    int def_depth;                // block nesting below the method
    jmp_buf *jb;
    char *err;
    int errlen;
    const char *file;
} C;

static __attribute__((noreturn)) void cerr(C *c, const char *fmt, ...) {
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    snprintf(c->err, c->errlen, "%s:%d: %s", c->file, c->line, msg);
    longjmp(*c->jb, 1);
}

static void emit_int(C *c, int32_t v) {
    Iseq *is = c->is;
    if (is->len == is->cap) {
        is->cap = is->cap ? is->cap * 2 : 64;
        is->code = xrealloc(is->code, is->cap * sizeof(int32_t));
        is->lines = xrealloc(is->lines, is->cap * sizeof(int32_t));
    }
    is->lines[is->len] = c->line;
    is->code[is->len++] = v;
}

static void adjust(C *c, int d) {
    if (c->depth < 0) c->depth = 0;
    c->depth += d;
    if (c->depth > c->maxdepth) c->maxdepth = c->depth;
}

static int effect(int op, const int *a) {
    switch (op) {
    case OP_PUTNIL: case OP_PUTTRUE: case OP_PUTFALSE: case OP_PUTSELF: case OP_PUTOBJ: case OP_PUTSTR:
    case OP_DUP: case OP_TOPN: case OP_GETLOCAL: case OP_GETIVAR: case OP_GETCVAR: case OP_GETGVAR:
    case OP_GETCONST: case OP_GETCONST_TOP: case OP_LAMBDA: case OP_GETSPECIAL: case OP_DEFMETHOD: case OP_ALIAS:
    case OP_UNDEF:
        return 1;
    case OP_POP: case OP_SETLOCAL: case OP_SETIVAR: case OP_SETCVAR: case OP_SETGVAR: case OP_SETCONST:
    case OP_HASHMERGE: case OP_NEWRANGE: case OP_CONCATARRAY: case OP_ARYPUSH: case OP_BRANCHIF:
    case OP_BRANCHUNLESS: case OP_LEAVE: case OP_RETURN: case OP_BREAK: case OP_NEXT: case OP_RERAISE:
    case OP_OPT_BIN:
        return -1;
    case OP_ADJUST: return -a[0];
    case OP_SETCONST_FROM: case OP_HASHSET: return -2;
    case OP_NEWARRAY: case OP_NEWHASH: case OP_CONCATSTR: return 1 - a[0];
    case OP_EXPANDARRAY: return -1 + a[0] + a[1] + a[2];
    case OP_SEND: return -((a[2] & CF_SPLAT ? 1 : a[1]) + 1 + (a[2] & CF_BLOCKARG ? 1 : 0)) + 1;
    case OP_SUPER: return -((a[1] & CF_SPLAT ? 1 : a[0]) + (a[1] & CF_BLOCKARG ? 1 : 0)) + 1;
    case OP_YIELD: return -(a[1] & CF_SPLAT ? 1 : a[0]) + 1;
    case OP_DEFCLASS: return -((a[2] & DC_SUPER) ? 1 : 0) - ((a[2] & DC_SCOPE) ? 1 : 0) + 1;
    case OP_DEFINED: return a[0] == D_CALL ? 0 : 1;
    }
    return 0;
}

static void emit(C *c, int op, int n, ...) {
    int a[4] = {0};
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) a[i] = va_arg(ap, int);
    va_end(ap);
    emit_int(c, op);
    for (int i = 0; i < n; i++) emit_int(c, a[i]);
    adjust(c, effect(op, a));
    if (op == OP_JUMP || op == OP_LEAVE || op == OP_RETURN || op == OP_BREAK || op == OP_NEXT || op == OP_RERAISE)
        c->depth = -1;
}

static int new_label(C *c) {
    if (c->nlabels == c->clabels) {
        c->clabels = c->clabels ? c->clabels * 2 : 16;
        c->lpos = xrealloc(c->lpos, c->clabels * sizeof(int));
        c->ldepth = xrealloc(c->ldepth, c->clabels * sizeof(int));
    }
    c->lpos[c->nlabels] = -1;
    c->ldepth[c->nlabels] = -1;
    return c->nlabels++;
}

static void place(C *c, int l) {
    c->lpos[l] = c->is->len;
    if (c->depth < 0) c->depth = c->ldepth[l] < 0 ? 0 : c->ldepth[l];
    else if (c->ldepth[l] < 0) c->ldepth[l] = c->depth;
}

static void emit_jump(C *c, int op, int l) {
    emit_int(c, op);
    if (c->npatch == c->cpatch) {
        c->cpatch = c->cpatch ? c->cpatch * 2 : 16;
        c->patch = xrealloc(c->patch, c->cpatch * sizeof(int));
    }
    c->patch[c->npatch++] = c->is->len;
    emit_int(c, l);
    if (op == OP_BRANCHIF || op == OP_BRANCHUNLESS) adjust(c, -1);
    if (c->ldepth[l] < 0) c->ldepth[l] = c->depth;
    if (op == OP_JUMP) c->depth = -1;
}

static int lit(C *c, VALUE v) {
    Iseq *is = c->is;
    for (int i = 0; i < is->nlits; i++)
        if (is->lits[i] == v) return i;
    if (is->nlits == is->clits) {
        is->clits = is->clits ? is->clits * 2 : 8;
        is->lits = xrealloc(is->lits, is->clits * sizeof(VALUE));
    }
    is->lits[is->nlits] = v;
    return is->nlits++;
}

static int temp(C *c) {
    Iseq *is = c->is;
    is->lnames = xrealloc(is->lnames, (is->nlocals + 1) * sizeof(ID));
    is->lnames[is->nlocals] = 0;
    return is->nlocals++;
}

static void add_handler(C *c, int start, int end, int pc, int sp, int kind, int slot) {
    Iseq *is = c->is;
    if (is->nh == is->ch) {
        is->ch = is->ch ? is->ch * 2 : 4;
        is->h = xrealloc(is->h, is->ch * sizeof(Handler));
    }
    // start/end/pc are labels until the iseq is finished
    is->h[is->nh++] = (Handler){start, end, pc, sp, kind, slot};
}

static Iseq *iseq_new(int type, ID name, const char *file) {
    Iseq *is = xcalloc(1, sizeof *is);
    is->type = type;
    is->name = name;
    is->file = file;
    is->rest = is->kwrest = is->block = -1;
    gc_add_iseq(is);
    return is;
}

static int add_kid(C *c, Iseq *kid) {
    Iseq *is = c->is;
    if (is->nkids == is->ckids) {
        is->ckids = is->ckids ? is->ckids * 2 : 4;
        is->kids = xrealloc(is->kids, is->ckids * sizeof(Iseq *));
    }
    is->kids[is->nkids] = kid;
    return is->nkids++;
}

static void compile(C *c, Node *n);
static void assign(C *c, Node *target);
Node *node_nil_placeholder(C *c);
static Node *for_target(Node *t);
static Iseq *compile_body(C *parent, Node *body, Scope *sc, Node *params, int type, ID name, int line);

static void set_line(C *c, Node *n) {
    if (n && n->line) c->line = n->line;
}

static bool has_splat(Node *n) {
    for (int i = 0; i < n->n; i++)
        if (n->list[i] && n->list[i]->type == N_SPLAT) return true;
    return false;
}

// pushes the arguments of a call; returns argc and sets *flags
static int compile_args(C *c, Node *n, int *flags) {
    if (has_splat(n)) {
        emit(c, OP_NEWARRAY, 1, 0);
        for (int i = 0; i < n->n; i++) {
            Node *a = n->list[i];
            if (a->type == N_SPLAT) {
                compile(c, a->a);
                emit(c, OP_SPLATARRAY, 0);
                emit(c, OP_CONCATARRAY, 0);
            } else {
                compile(c, a);
                emit(c, OP_ARYPUSH, 0);
            }
        }
        *flags |= CF_SPLAT;
        return 1;
    }
    for (int i = 0; i < n->n; i++) compile(c, n->list[i]);
    return n->n;
}

static int block_arg(C *c, Node *b, int *flags) {
    // returns the child iseq index of a literal block, or -1; pushes a &block argument
    if (!b) return -1;
    if (b->type == N_ITER) {
        Iseq *kid = compile_body(c, b->b, b->scope, b->c, IS_BLOCK, 0, b->line);
        return add_kid(c, kid);
    }
    if (b->type == N_BLOCKPASS) {
        if (b->a) compile(c, b->a);
        else {
            // anonymous & (forwarded): the method's block parameter
            int idx = -1, depth = 0;
            C *d = c;
            for (; d; d = d->parent, depth++) {
                for (int i = 0; d->sc && i < d->sc->n; i++)
                    if (d->sc->names[i] == intern("&")) idx = i;
                if (idx >= 0 || !d->sc || d->sc->kind != S_BLOCK) break;
            }
            if (idx < 0) cerr(c, "no anonymous block parameter");
            emit(c, OP_GETLOCAL, 2, idx, depth);
        }
        *flags |= CF_BLOCKARG;
    }
    return -1;
}

static int binop_of(ID id) {
    static const char *ops[] = {"+", "-", "*", "/", "%", "<", "<=", ">", ">=", "==", "!=", "<<", "[]", "&", "|", 0};
    const char *s = id_name(id);
    for (int i = 0; ops[i]; i++)
        if (!strcmp(s, ops[i])) return i;
    return -1;
}

static void compile_call(C *c, Node *n) {
    int flags = 0, endl = -1;
    if (n->a) {
        compile(c, n->a);
        if (n->flags & NF_SAFE) {
            endl = new_label(c);
            emit_jump(c, OP_BRANCHNIL, endl);
        }
    } else {
        emit(c, OP_PUTSELF, 0);
        flags |= CF_FCALL;
    }
    if (n->flags & NF_VCALL) flags |= CF_VCALL;
    if (n->a && n->a->type == N_SELF) flags |= CF_FCALL;
    int argc = compile_args(c, n, &flags);
    int blk = block_arg(c, n->b, &flags);
    int bop;
    set_line(c, n);
    if (n->a && argc == 1 && !flags && blk < 0 && (bop = binop_of(n->id)) >= 0) emit(c, OP_OPT_BIN, 2, bop, n->id);
    else emit(c, OP_SEND, 4, n->id, argc, flags, blk);
    if (endl >= 0) place(c, endl);
}

static void compile_hash(C *c, Node *n) {
    bool dsplat = false;
    for (int i = 0; i < n->n; i += 2)
        if (n->list[i]->type == N_DSPLAT) dsplat = true;
    if (!dsplat) {
        for (int i = 0; i < n->n; i++) compile(c, n->list[i]);
        emit(c, OP_NEWHASH, 1, n->n);
        return;
    }
    emit(c, OP_NEWHASH, 1, 0);
    for (int i = 0; i < n->n; i += 2) {
        if (n->list[i]->type == N_DSPLAT) {
            compile(c, n->list[i]->a);
            emit(c, OP_HASHMERGE, 0);
        } else {
            compile(c, n->list[i]);
            compile(c, n->list[i + 1]);
            emit(c, OP_HASHSET, 0);
        }
    }
}

// targets of a multiple assignment, from an array on the stack (popped)
static void assign_mlhs(C *c, Node *m) {
    int pre = 0, post = 0, splat = 0;
    for (int i = 0; i < m->n; i++) {
        if (m->list[i]->type == N_SPLAT) splat = 1;
        else if (splat) post++;
        else pre++;
    }
    emit(c, OP_EXPANDARRAY, 3, pre, splat, post);
    for (int i = 0; i < m->n; i++) {
        Node *t = m->list[i];
        if (t->type == N_SPLAT) {
            if (t->a) assign(c, t->a);
            else emit(c, OP_POP, 0);
        } else assign(c, t);
    }
}

// stores the value on top of the stack into target, popping it
static void assign(C *c, Node *t) {
    switch (t->type) {
    case N_LVAR: emit(c, OP_SETLOCAL, 2, t->idx, t->depth); break;
    case N_IVAR: emit(c, OP_SETIVAR, 1, t->id); break;
    case N_CVAR: emit(c, OP_SETCVAR, 1, t->id); break;
    case N_GVAR: emit(c, OP_SETGVAR, 1, t->id); break;
    case N_CONST:
        if (t->a) {
            compile(c, t->a);
            emit(c, OP_SETCONST_FROM, 1, t->id);
        } else if (t->flags & NF_TOP) {
            emit(c, OP_PUTOBJ, 1, lit(c, cObject));
            emit(c, OP_SETCONST_FROM, 1, t->id);
        } else emit(c, OP_SETCONST, 1, t->id);
        break;
    case N_MLHS: assign_mlhs(c, t); break;
    case N_CALL: {
        // value on the stack: recv[args] = value or recv.name = value
        if (t->a) compile(c, t->a);
        else emit(c, OP_PUTSELF, 0);
        int flags = t->a && t->a->type != N_SELF ? 0 : CF_FCALL;
        int argc = 0;
        if (has_splat(t)) {
            argc = compile_args(c, t, &flags);
            emit(c, OP_TOPN, 1, 2);
            emit(c, OP_ARYPUSH, 0);
        } else {
            argc = compile_args(c, t, &flags);
            emit(c, OP_TOPN, 1, argc + 1);
            argc++;
        }
        const char *nm = id_name(t->id);
        char buf[256];
        snprintf(buf, sizeof buf, "%s=", nm);
        emit(c, OP_SEND, 4, intern(buf), argc, flags, -1);
        emit(c, OP_POP, 0);
        emit(c, OP_POP, 0);
        break;
    }
    case N_SPLAT:
        // *a = value
        emit(c, OP_SPLATARRAY, 0);
        if (t->a) assign(c, t->a);
        else emit(c, OP_POP, 0);
        break;
    default: cerr(c, "can't assign");
    }
}

static void compile_get(C *c, Node *t) {
    switch (t->type) {
    case N_LVAR: emit(c, OP_GETLOCAL, 2, t->idx, t->depth); break;
    case N_IVAR: emit(c, OP_GETIVAR, 1, t->id); break;
    case N_CVAR:
        emit(c, OP_DEFINED, 2, D_CVAR, t->id);
        {
            int l = new_label(c), e = new_label(c);
            emit_jump(c, OP_BRANCHUNLESS, l);
            emit(c, OP_GETCVAR, 1, t->id);
            emit_jump(c, OP_JUMP, e);
            place(c, l);
            emit(c, OP_PUTNIL, 0);
            place(c, e);
        }
        break;
    case N_GVAR: emit(c, OP_GETGVAR, 1, t->id); break;
    case N_CONST:
        if (!t->a && !(t->flags & NF_TOP)) {
            int l = new_label(c), e = new_label(c);
            emit(c, OP_DEFINED, 2, D_CONST, t->id);
            emit_jump(c, OP_BRANCHUNLESS, l);
            emit(c, OP_GETCONST, 1, t->id);
            emit_jump(c, OP_JUMP, e);
            place(c, l);
            emit(c, OP_PUTNIL, 0);
            place(c, e);
        } else compile(c, t);
        break;
    default: compile(c, t);
    }
}

static void compile_opasgn(C *c, Node *n) {
    Node *t = n->a;
    const char *op = id_name(n->id);
    bool oror = !strcmp(op, "||"), andand = !strcmp(op, "&&");
    if (t->type == N_CALL) {
        // recv.attr op= v, recv[args] op= v: through temporaries
        int rt = temp(c);
        if (t->a) compile(c, t->a);
        else emit(c, OP_PUTSELF, 0);
        emit(c, OP_SETLOCAL, 2, rt, 0);
        int na = t->n, at[16];
        if (na > 16) cerr(c, "too many index arguments");
        for (int i = 0; i < na; i++) {
            at[i] = temp(c);
            compile(c, t->list[i]);
            emit(c, OP_SETLOCAL, 2, at[i], 0);
        }
        int flags = t->a && t->a->type != N_SELF ? 0 : CF_FCALL;
        // current value
        emit(c, OP_GETLOCAL, 2, rt, 0);
        for (int i = 0; i < na; i++) emit(c, OP_GETLOCAL, 2, at[i], 0);
        emit(c, OP_SEND, 4, t->id, na, flags, -1);
        int done = new_label(c);
        if (oror || andand) {
            emit(c, OP_DUP, 0);
            emit_jump(c, oror ? OP_BRANCHIF : OP_BRANCHUNLESS, done);
            emit(c, OP_POP, 0);
            compile(c, n->b);
        } else {
            compile(c, n->b);
            int bop = binop_of(n->id);
            if (bop >= 0) emit(c, OP_OPT_BIN, 2, bop, n->id);
            else emit(c, OP_SEND, 4, n->id, 1, 0, -1);
        }
        int vt = temp(c);
        emit(c, OP_SETLOCAL, 2, vt, 0);
        emit(c, OP_GETLOCAL, 2, rt, 0);
        for (int i = 0; i < na; i++) emit(c, OP_GETLOCAL, 2, at[i], 0);
        emit(c, OP_GETLOCAL, 2, vt, 0);
        char buf[256];
        snprintf(buf, sizeof buf, "%s=", id_name(t->id));
        emit(c, OP_SEND, 4, intern(buf), na + 1, flags, -1);
        emit(c, OP_POP, 0);
        emit(c, OP_GETLOCAL, 2, vt, 0);
        place(c, done);
        return;
    }
    if (oror || andand) {
        int done = new_label(c);
        compile_get(c, t);
        emit(c, OP_DUP, 0);
        emit_jump(c, oror ? OP_BRANCHIF : OP_BRANCHUNLESS, done);
        emit(c, OP_POP, 0);
        compile(c, n->b);
        emit(c, OP_DUP, 0);
        assign(c, t);
        place(c, done);
        return;
    }
    compile_get(c, t);
    compile(c, n->b);
    int bop = binop_of(n->id);
    if (bop >= 0) emit(c, OP_OPT_BIN, 2, bop, n->id);
    else emit(c, OP_SEND, 4, n->id, 1, 0, -1);
    emit(c, OP_DUP, 0);
    assign(c, t);
}

static void compile_value_list(C *c, Node *a) {
    // return/break/next value: nil, one value or an array
    if (!a) emit(c, OP_PUTNIL, 0);
    else compile(c, a);
}

static C *method_c(C *c, int *depth) {
    int d = 0;
    while (c && c->is->type == IS_BLOCK) c = c->parent, d++;
    if (depth) *depth = d;
    return c;
}

static void compile_zsuper_args(C *c, int *argc, int *flags) {
    int depth;
    C *m = method_c(c, &depth);
    if (!m || !m->def_params) cerr(c, "super called outside of method");
    Node *ps = m->def_params;
    bool splat = false;
    for (int i = 0; i < ps->n; i++)
        if (ps->list[i]->ival == P_REST) splat = true;
    Node *kws = 0;
    int n = 0;
    if (splat) emit(c, OP_NEWARRAY, 1, 0);
    for (int i = 0; i < ps->n; i++) {
        Node *pa = ps->list[i];
        switch (pa->ival) {
        case P_REQ: case P_OPT: case P_POST:
            emit(c, OP_GETLOCAL, 2, pa->idx, depth);
            if (splat) emit(c, OP_ARYPUSH, 0);
            else n++;
            break;
        case P_REST:
            emit(c, OP_GETLOCAL, 2, pa->idx, depth);
            emit(c, OP_SPLATARRAY, 0);
            emit(c, OP_CONCATARRAY, 0);
            break;
        case P_KW: case P_KWREST:
            if (!kws) kws = pa;
            break;
        }
    }
    if (kws) {
        int k = 0;
        for (int i = 0; i < ps->n; i++) {
            Node *pa = ps->list[i];
            if (pa->ival == P_KW) {
                emit(c, OP_PUTOBJ, 1, lit(c, ID2SYM(pa->id)));
                emit(c, OP_GETLOCAL, 2, pa->idx, depth);
                k += 2;
            }
        }
        emit(c, OP_NEWHASH, 1, k);
        for (int i = 0; i < ps->n; i++)
            if (ps->list[i]->ival == P_KWREST) {
                emit(c, OP_GETLOCAL, 2, ps->list[i]->idx, depth);
                emit(c, OP_HASHMERGE, 0);
            }
        if (splat) emit(c, OP_ARYPUSH, 0);
        else n++;
    }
    if (splat) {
        *flags |= CF_SPLAT;
        *argc = 1;
    } else *argc = n;
}

// --- pattern matching ---
static void compile_pattern(C *c, Node *pat, int val, int fail);

static void pat_send_check(C *c, int val, VALUE klass, int fail) {
    emit(c, OP_PUTOBJ, 1, lit(c, klass));
    emit(c, OP_GETLOCAL, 2, val, 0);
    emit(c, OP_SEND, 4, intern("==="), 1, 0, -1);
    emit_jump(c, OP_BRANCHUNLESS, fail);
}

static void compile_pattern(C *c, Node *pat, int val, int fail) {
    switch (pat->type) {
    case N_PAT_VAL:
    case N_PAT_PIN:
        compile(c, pat->a);
        emit(c, OP_GETLOCAL, 2, val, 0);
        emit(c, OP_SEND, 4, intern("==="), 1, 0, -1);
        emit_jump(c, OP_BRANCHUNLESS, fail);
        if (pat->b) compile_pattern(c, pat->b, val, fail);
        break;
    case N_PAT_BIND:
        if (pat->b) compile_pattern(c, pat->b, val, fail);
        if (pat->a && !(pat->ival == 1)) {
            emit(c, OP_GETLOCAL, 2, val, 0);
            assign(c, pat->a);
        }
        break;
    case N_PAT_ALT: {
        int alt = new_label(c), ok = new_label(c);
        compile_pattern(c, pat->a, val, alt);
        emit_jump(c, OP_JUMP, ok);
        place(c, alt);
        compile_pattern(c, pat->b, val, fail);
        place(c, ok);
        break;
    }
    case N_PAT_ARRAY: {
        pat_send_check(c, val, cArray, fail);
        int pre = 0, post = 0, splat = -1;
        for (int i = 0; i < pat->n; i++) {
            if (pat->list[i]->type == N_SPLAT) splat = i;
            else if (splat >= 0) post++;
            else pre++;
        }
        // length check
        emit(c, OP_GETLOCAL, 2, val, 0);
        emit(c, OP_SEND, 4, intern("length"), 0, 0, -1);
        emit(c, OP_PUTOBJ, 1, lit(c, INT2FIX(pre + post)));
        emit(c, OP_SEND, 4, intern(splat >= 0 ? ">=" : "=="), 1, 0, -1);
        emit_jump(c, OP_BRANCHUNLESS, fail);
        for (int i = 0; i < pat->n; i++) {
            Node *e = pat->list[i];
            int t = temp(c);
            emit(c, OP_GETLOCAL, 2, val, 0);
            if (e->type == N_SPLAT) {
                emit(c, OP_PUTOBJ, 1, lit(c, INT2FIX(pre)));
                emit(c, OP_GETLOCAL, 2, val, 0);
                emit(c, OP_SEND, 4, intern("length"), 0, 0, -1);
                emit(c, OP_PUTOBJ, 1, lit(c, INT2FIX(pre + post)));
                emit(c, OP_SEND, 4, intern("-"), 1, 0, -1);
                emit(c, OP_SEND, 4, intern("slice"), 2, 0, -1);
                if (e->a) assign(c, e->a);
                else emit(c, OP_POP, 0);
                continue;
            }
            int idx = splat >= 0 && i > splat ? -(pat->n - i) : i;
            emit(c, OP_PUTOBJ, 1, lit(c, INT2FIX(idx)));
            emit(c, OP_SEND, 4, intern("[]"), 1, 0, -1);
            emit(c, OP_SETLOCAL, 2, t, 0);
            compile_pattern(c, e, t, fail);
        }
        break;
    }
    case N_PAT_HASH: {
        pat_send_check(c, val, cHash, fail);
        int nkeys = 0;
        Node *rest = 0;
        for (int i = 0; i < pat->n; i += 2) {
            Node *k = pat->list[i];
            if (k->type == N_DSPLAT) {
                rest = k;
                continue;
            }
            nkeys++;
            emit(c, OP_GETLOCAL, 2, val, 0);
            emit(c, OP_PUTOBJ, 1, lit(c, ID2SYM(k->id)));
            emit(c, OP_SEND, 4, intern("key?"), 1, 0, -1);
            emit_jump(c, OP_BRANCHUNLESS, fail);
            int t = temp(c);
            emit(c, OP_GETLOCAL, 2, val, 0);
            emit(c, OP_PUTOBJ, 1, lit(c, ID2SYM(k->id)));
            emit(c, OP_SEND, 4, intern("[]"), 1, 0, -1);
            emit(c, OP_SETLOCAL, 2, t, 0);
            compile_pattern(c, pat->list[i + 1], t, fail);
        }
        if (rest) {
            if (rest->ival == 1) {
                emit(c, OP_GETLOCAL, 2, val, 0);
                emit(c, OP_SEND, 4, intern("size"), 0, 0, -1);
                emit(c, OP_PUTOBJ, 1, lit(c, INT2FIX(nkeys)));
                emit(c, OP_SEND, 4, intern("=="), 1, 0, -1);
                emit_jump(c, OP_BRANCHUNLESS, fail);
            } else if (rest->a) {
                emit(c, OP_GETLOCAL, 2, val, 0);
                int argc = 0;
                for (int i = 0; i < pat->n; i += 2)
                    if (pat->list[i]->type != N_DSPLAT) {
                        emit(c, OP_PUTOBJ, 1, lit(c, ID2SYM(pat->list[i]->id)));
                        argc++;
                    }
                emit(c, OP_SEND, 4, intern("except"), argc, 0, -1);
                assign(c, rest->a);
            }
        }
        break;
    }
    default: cerr(c, "unsupported pattern");
    }
}

static void compile_case_in(C *c, Node *n) {
    int val = temp(c);
    compile(c, n->a);
    emit(c, OP_SETLOCAL, 2, val, 0);
    int end = new_label(c);
    for (int i = 0; i < n->n; i++) {
        Node *w = n->list[i];
        int fail = new_label(c);
        compile_pattern(c, w->a, val, fail);
        if (w->c) {
            compile(c, w->c);
            emit_jump(c, OP_BRANCHUNLESS, fail);
        }
        compile(c, w->b);
        emit_jump(c, OP_JUMP, end);
        place(c, fail);
    }
    if (n->c) compile(c, n->c);
    else {
        emit(c, OP_PUTSELF, 0);
        emit(c, OP_PUTOBJ, 1, lit(c, cNoMatchingPatternError));
        emit(c, OP_GETLOCAL, 2, val, 0);
        emit(c, OP_SEND, 4, intern("inspect"), 0, 0, -1);
        emit(c, OP_SEND, 4, intern("raise"), 2, CF_FCALL, -1);
    }
    place(c, end);
}

static void compile_begin(C *c, Node *n) {
    int depth0 = c->depth < 0 ? 0 : c->depth;
    int ens_slot = -1, ens_start = -1, ens_end = -1, ens_handler = -1;
    if (n->c) {
        ens_slot = temp(c);
        ens_start = new_label(c);
        ens_end = new_label(c);
        ens_handler = new_label(c);
        place(c, ens_start);
        c->ensure_depth++;
    }
    if (n->n) {
        int rstart = new_label(c), rend = new_label(c), handler = new_label(c), after = new_label(c);
        place(c, rstart);
        compile(c, n->a ? n->a : node_nil_placeholder(c));
        place(c, rend);
        if (n->b) {
            emit(c, OP_POP, 0);
            compile(c, n->b);
        }
        emit_jump(c, OP_JUMP, after);
        // the handler: the exception is on the stack
        c->depth = depth0 + 1;
        place(c, handler);
        c->ldepth[handler] = depth0;
        int err = temp(c);
        emit(c, OP_SETLOCAL, 2, err, 0);
        int save_rl = c->retry_label, save_rd = c->retry_depth;
        c->retry_label = rstart;
        c->retry_depth = depth0;
        for (int i = 0; i < n->n; i++) {
            Node *r = n->list[i];
            int match = new_label(c), nxt = new_label(c);
            if (!r->d || r->d->n == 0) {
                emit(c, OP_PUTOBJ, 1, lit(c, cStandardError));
                emit(c, OP_GETLOCAL, 2, err, 0);
                emit(c, OP_SEND, 4, intern("==="), 1, 0, -1);
                emit_jump(c, OP_BRANCHIF, match);
            } else {
                for (int j = 0; j < r->d->n; j++) {
                    Node *k = r->d->list[j];
                    if (k->type == N_SPLAT) {
                        emit(c, OP_GETLOCAL, 2, err, 0);
                        compile(c, k->a);
                        emit(c, OP_CHECKMATCH, 1, 1);
                        emit(c, OP_SWAP, 0);
                        emit(c, OP_POP, 0);
                        emit_jump(c, OP_BRANCHIF, match);
                        continue;
                    }
                    compile(c, k);
                    emit(c, OP_GETLOCAL, 2, err, 0);
                    emit(c, OP_SEND, 4, intern("==="), 1, 0, -1);
                    emit_jump(c, OP_BRANCHIF, match);
                }
            }
            emit_jump(c, OP_JUMP, nxt);
            if (c->ldepth[match] >= 0 && c->depth < 0) c->depth = c->ldepth[match];
            place(c, match);
            if (r->d && has_splat(r->d)) {
                // a splat check left the error under the result
            }
            if (r->a) {
                emit(c, OP_GETLOCAL, 2, err, 0);
                assign(c, r->a);
            }
            compile(c, r->b);
            emit_jump(c, OP_JUMP, after);
            place(c, nxt);
        }
        c->retry_label = save_rl;
        c->retry_depth = save_rd;
        emit(c, OP_GETLOCAL, 2, err, 0);
        emit(c, OP_RERAISE, 0);
        c->depth = depth0;
        place(c, after);
        add_handler(c, rstart, rend, handler, depth0, H_RESCUE, -1);
    } else {
        compile(c, n->a ? n->a : node_nil_placeholder(c));
        if (n->b) {
            emit(c, OP_POP, 0);
            compile(c, n->b);
        }
    }
    if (n->c) {
        c->ensure_depth--;
        place(c, ens_end);
        emit(c, OP_PUTNIL, 0);
        emit(c, OP_SETLOCAL, 2, ens_slot, 0);
        place(c, ens_handler);
        c->ldepth[ens_handler] = depth0;
        compile(c, n->c);
        emit(c, OP_POP, 0);
        emit(c, OP_ENSURE_END, 1, ens_slot);
        add_handler(c, ens_start, ens_end, ens_handler, depth0, H_ENSURE, ens_slot);
    }
}

Node *node_nil_placeholder(C *c);
static Node *for_target(Node *t);

static void compile_while(C *c, Node *n) {
    Loop lp = {new_label(c), new_label(c), new_label(c), new_label(c), c->depth < 0 ? 0 : c->depth, c->loop};
    c->loop = &lp;
    bool until = n->flags & NF_UNTIL;
    if (!(n->flags & NF_DOWHILE)) emit_jump(c, OP_JUMP, lp.nxt);
    place(c, lp.start);
    place(c, lp.redo);
    c->ldepth[lp.start] = lp.depth;
    compile(c, n->b);
    emit(c, OP_POP, 0);
    place(c, lp.nxt);
    compile(c, n->a);
    emit_jump(c, until ? OP_BRANCHUNLESS : OP_BRANCHIF, lp.start);
    emit(c, OP_PUTNIL, 0);
    place(c, lp.brk);
    c->loop = lp.prev;
}

static void compile_defined(C *c, Node *a) {
    const char *s = 0;
    switch (a->type) {
    case N_LVAR: s = "local-variable"; break;
    case N_SELF: s = "self"; break;
    case N_NIL: s = "expression"; break;
    case N_TRUE: s = "expression"; break;
    case N_FALSE: s = "expression"; break;
    case N_ASGN: case N_OPASGN: case N_MASGN: s = "assignment"; break;
    case N_IVAR: emit(c, OP_DEFINED, 2, D_IVAR, a->id); return;
    case N_GVAR: emit(c, OP_DEFINED, 2, D_GVAR, a->id); return;
    case N_CVAR: emit(c, OP_DEFINED, 2, D_CVAR, a->id); return;
    case N_CONST:
        if (!a->a) {
            emit(c, OP_DEFINED, 2, D_CONST, a->id);
            return;
        }
        s = "expression";
        break;
    case N_YIELD: emit(c, OP_DEFINED, 2, D_YIELD, 0); return;
    case N_SUPER: emit(c, OP_DEFINED, 2, D_SUPER, 0); return;
    case N_CALL:
        if (!a->a) {
            emit(c, OP_DEFINED, 2, D_FCALL, a->id);
            return;
        }
        {
            // defined?(recv.meth): recv must not raise
            int l = new_label(c), e = new_label(c);
            compile_defined(c, a->a);
            emit_jump(c, OP_BRANCHUNLESS, l);
            compile(c, a->a);
            emit(c, OP_DEFINED, 2, D_CALL, a->id);
            emit_jump(c, OP_JUMP, e);
            place(c, l);
            emit(c, OP_PUTNIL, 0);
            place(c, e);
            return;
        }
    default: s = "expression";
    }
    VALUE str = str_cstr(s);
    RBASIC(str)->flags |= FL_FROZEN;
    emit(c, OP_PUTSTR, 1, lit(c, str));
}

static Node nil_node = {.type = N_NIL};
Node *node_nil_placeholder(C *c) {
    (void)c;
    return &nil_node;
}

static void compile(C *c, Node *n) {
    if (!n) {
        emit(c, OP_PUTNIL, 0);
        return;
    }
    set_line(c, n);
    switch (n->type) {
    case N_NIL: emit(c, OP_PUTNIL, 0); break;
    case N_TRUE: emit(c, OP_PUTTRUE, 0); break;
    case N_FALSE: emit(c, OP_PUTFALSE, 0); break;
    case N_SELF: emit(c, OP_PUTSELF, 0); break;
    case N_INT: case N_FLOAT: emit(c, OP_PUTOBJ, 1, lit(c, n->lit)); break;
    case N_SYM: emit(c, OP_PUTOBJ, 1, lit(c, ID2SYM(n->id))); break;
    case N_STR: emit(c, OP_PUTSTR, 1, lit(c, n->lit)); break;
    case N_DSTR:
    case N_DSYM:
    case N_XSTR: {
        Node *parts = n->type == N_XSTR ? n->a : n;
        if (parts->type == N_STR) {
            emit(c, OP_PUTSTR, 1, lit(c, parts->lit));
        } else {
            for (int i = 0; i < parts->n; i++) {
                Node *p = parts->list[i];
                if (p->type == N_STR) emit(c, OP_PUTOBJ, 1, lit(c, p->lit));
                else {
                    compile(c, p);
                    emit(c, OP_TOSTR, 0);
                }
            }
            emit(c, OP_CONCATSTR, 1, parts->n);
        }
        if (n->type == N_DSYM) emit(c, OP_SEND, 4, intern("to_sym"), 0, 0, -1);
        if (n->type == N_XSTR) emit(c, OP_XSTR, 0);
        break;
    }
    case N_REGEX: {
        VALUE re = regexp_new(n->lit, n->ival);
        if (re == Qundef) {
            VALUE msg = ivar_get(unw.val, intern("@message"));
            unw.kind = U_NONE;
            cerr(c, "%s", STRING_P(msg) ? str_cz(msg) : "invalid regexp");
        }
        RBASIC(re)->flags |= FL_FROZEN;
        emit(c, OP_PUTOBJ, 1, lit(c, re));
        break;
    }
    case N_DREGEX:
        emit(c, OP_PUTOBJ, 1, lit(c, cRegexp));
        for (int i = 0; i < n->n; i++) {
            Node *p = n->list[i];
            if (p->type == N_STR) emit(c, OP_PUTOBJ, 1, lit(c, p->lit));
            else {
                compile(c, p);
                emit(c, OP_TOSTR, 0);
            }
        }
        emit(c, OP_CONCATSTR, 1, n->n);
        emit(c, OP_PUTOBJ, 1, lit(c, INT2FIX(n->ival)));
        emit(c, OP_SEND, 4, intern("new"), 2, 0, -1);
        break;
    case N_ARRAY: {
        int flags = 0;
        int argc = compile_args(c, n, &flags);
        if (!(flags & CF_SPLAT)) emit(c, OP_NEWARRAY, 1, argc);
        break;
    }
    case N_HASH: compile_hash(c, n); break;
    case N_RANGE:
        compile(c, n->a);
        compile(c, n->b);
        emit(c, OP_NEWRANGE, 1, n->flags & NF_EXCL);
        break;
    case N_LVAR: emit(c, OP_GETLOCAL, 2, n->idx, n->depth); break;
    case N_IVAR: emit(c, OP_GETIVAR, 1, n->id); break;
    case N_CVAR: emit(c, OP_GETCVAR, 1, n->id); break;
    case N_GVAR: emit(c, OP_GETGVAR, 1, n->id); break;
    case N_NTHREF: emit(c, OP_GETSPECIAL, 1, (int)n->ival); break;
    case N_CONST:
        if (n->a) {
            compile(c, n->a);
            emit(c, OP_GETCONST_FROM, 1, n->id);
        } else if (n->flags & NF_TOP) emit(c, OP_GETCONST_TOP, 1, n->id);
        else emit(c, OP_GETCONST, 1, n->id);
        break;
    case N_ASGN:
        if (n->a->type == N_CALL) {
            // recv.attr = v / recv[i] = v evaluates to v
            Node *t = n->a;
            emit(c, OP_PUTNIL, 0);
            if (t->a) compile(c, t->a);
            else emit(c, OP_PUTSELF, 0);
            int flags = t->a && t->a->type != N_SELF ? 0 : CF_FCALL;
            if (t->flags & NF_SAFE) flags |= 0;
            int argc;
            char buf[256];
            snprintf(buf, sizeof buf, "%s=", id_name(t->id));
            if (has_splat(t)) {
                argc = compile_args(c, t, &flags);
                compile(c, n->b);
                emit(c, OP_SETN, 1, 3);
                emit(c, OP_ARYPUSH, 0);
            } else {
                argc = compile_args(c, t, &flags);
                compile(c, n->b);
                emit(c, OP_SETN, 1, argc + 2);
                argc++;
            }
            set_line(c, n);
            emit(c, OP_SEND, 4, intern(buf), argc, flags, -1);
            emit(c, OP_POP, 0);
            break;
        }
        compile(c, n->b);
        emit(c, OP_DUP, 0);
        assign(c, n->a);
        break;
    case N_OPASGN: compile_opasgn(c, n); break;
    case N_MASGN:
        compile(c, n->b);
        emit(c, OP_DUP, 0);
        assign_mlhs(c, n->a);
        break;
    case N_CALL: compile_call(c, n); break;
    case N_SUPER: {
        int flags = 0, argc;
        if (n->flags & NF_ZSUPER) compile_zsuper_args(c, &argc, &flags);
        else argc = compile_args(c, n, &flags);
        int blk = block_arg(c, n->b, &flags);
        set_line(c, n);
        emit(c, OP_SUPER, 3, argc, flags, blk);
        break;
    }
    case N_YIELD: {
        int flags = 0;
        int argc = compile_args(c, n, &flags);
        set_line(c, n);
        emit(c, OP_YIELD, 2, argc, flags);
        break;
    }
    case N_NOT:
        compile(c, n->a);
        emit(c, OP_OPT_NOT, 0);
        break;
    case N_AND:
    case N_OR: {
        int l = new_label(c);
        compile(c, n->a);
        emit(c, OP_DUP, 0);
        emit_jump(c, n->type == N_AND ? OP_BRANCHUNLESS : OP_BRANCHIF, l);
        emit(c, OP_POP, 0);
        compile(c, n->b);
        place(c, l);
        break;
    }
    case N_DEFINED: compile_defined(c, n->a); break;
    case N_IF: {
        int els = new_label(c), end = new_label(c);
        compile(c, n->a);
        emit_jump(c, OP_BRANCHUNLESS, els);
        compile(c, n->b);
        emit_jump(c, OP_JUMP, end);
        place(c, els);
        compile(c, n->c);
        place(c, end);
        break;
    }
    case N_WHILE: compile_while(c, n); break;
    case N_FOR: {
        compile(c, n->b);
        Node *it = n->c;
        // the block assigns its parameter to the loop variables, which live one scope out
        Node *param = xcalloc(1, sizeof(Node));
        param->type = N_LVAR;
        param->idx = it->c->list[0]->idx;
        Node *target = for_target(n->a);
        Node *as = xcalloc(1, sizeof(Node));
        as->line = n->line;
        if (target->type == N_MLHS) {
            as->type = N_MASGN;
            as->flags = 1;
        } else as->type = N_ASGN;
        as->a = target;
        as->b = param;
        Node *body = xcalloc(1, sizeof(Node));
        body->type = N_BLOCK;
        body->list = xcalloc(2, sizeof(Node *));
        body->list[0] = as;
        body->list[1] = it->b;
        body->n = body->cap = 2;
        Iseq *kid = compile_body(c, body, it->scope, it->c, IS_BLOCK, 0, n->line);
        int k = add_kid(c, kid);
        emit(c, OP_SEND, 4, intern("each"), 0, 0, k);
        break;
    }
    case N_CASE: {
        int end = new_label(c);
        if (n->a) {
            compile(c, n->a);
            for (int i = 0; i < n->n; i++) {
                Node *w = n->list[i];
                int body = new_label(c), nxt = new_label(c);
                for (int j = 0; j < w->a->n; j++) {
                    Node *v = w->a->list[j];
                    if (v->type == N_SPLAT) {
                        compile(c, v->a);
                        emit(c, OP_CHECKMATCH, 1, 1);
                    } else {
                        compile(c, v);
                        emit(c, OP_CHECKMATCH, 1, 0);
                    }
                    emit_jump(c, OP_BRANCHIF, body);
                }
                emit_jump(c, OP_JUMP, nxt);
                place(c, body);
                emit(c, OP_POP, 0);
                compile(c, w->b);
                emit_jump(c, OP_JUMP, end);
                place(c, nxt);
            }
            emit(c, OP_POP, 0);
            compile(c, n->c);
        } else {
            for (int i = 0; i < n->n; i++) {
                Node *w = n->list[i];
                int body = new_label(c), nxt = new_label(c);
                for (int j = 0; j < w->a->n; j++) {
                    compile(c, w->a->list[j]->type == N_SPLAT ? w->a->list[j]->a : w->a->list[j]);
                    emit_jump(c, OP_BRANCHIF, body);
                }
                emit_jump(c, OP_JUMP, nxt);
                place(c, body);
                compile(c, w->b);
                emit_jump(c, OP_JUMP, end);
                place(c, nxt);
            }
            compile(c, n->c);
        }
        place(c, end);
        break;
    }
    case N_CASE_IN: compile_case_in(c, n); break;
    case N_BEGIN: compile_begin(c, n); break;
    case N_BLOCK:
        if (!n->n) emit(c, OP_PUTNIL, 0);
        for (int i = 0; i < n->n; i++) {
            compile(c, n->list[i]);
            if (i < n->n - 1) emit(c, OP_POP, 0);
        }
        break;
    case N_RETURN:
        compile_value_list(c, n->a);
        set_line(c, n);
        emit(c, OP_RETURN, 0);
        break;
    case N_BREAK:
        if (c->loop) {
            compile_value_list(c, n->a);
            int extra = c->depth - 1 - c->loop->depth;
            if (extra > 0) emit(c, OP_ADJUST, 1, extra);
            emit_jump(c, OP_JUMP, c->loop->brk);
        } else if (c->is->type == IS_BLOCK) {
            compile_value_list(c, n->a);
            emit(c, OP_BREAK, 0);
        } else cerr(c, "Invalid break");
        break;
    case N_NEXT:
        if (c->loop) {
            int extra = c->depth - c->loop->depth;
            for (int i = 0; i < extra; i++) emit(c, OP_POP, 0);
            emit_jump(c, OP_JUMP, c->loop->nxt);
        } else if (c->is->type == IS_BLOCK) {
            compile_value_list(c, n->a);
            emit(c, OP_NEXT, 0);
        } else cerr(c, "Invalid next");
        break;
    case N_REDO:
        if (c->loop) emit_jump(c, OP_JUMP, c->loop->redo);
        else cerr(c, "Invalid redo");
        break;
    case N_RETRY:
        if (c->retry_label < 0) cerr(c, "Invalid retry");
        {
            int extra = c->depth - c->retry_depth;
            for (int i = 0; i < extra; i++) emit(c, OP_POP, 0);
            emit_jump(c, OP_JUMP, c->retry_label);
        }
        break;
    case N_DEF: {
        Iseq *kid = compile_body(c, n->b, n->scope, n->c, IS_METHOD, n->id, n->line);
        int k = add_kid(c, kid);
        if (n->a) {
            compile(c, n->a);
            emit(c, OP_DEFSMETHOD, 2, n->id, k);
        } else emit(c, OP_DEFMETHOD, 2, n->id, k);
        break;
    }
    case N_CLASS:
    case N_MODULE: {
        Node *cp = n->a;
        int flags = n->type == N_MODULE ? DC_MODULE : 0;
        if (cp->a) {
            compile(c, cp->a);
            flags |= DC_SCOPE;
        } else if (cp->flags & NF_TOP) {
            emit(c, OP_PUTOBJ, 1, lit(c, cObject));
            flags |= DC_SCOPE;
        }
        if (n->b) {
            compile(c, n->b);
            flags |= DC_SUPER;
        }
        Iseq *kid = compile_body(c, n->c, n->scope, 0, IS_CLASS, cp->id, n->line);
        int k = add_kid(c, kid);
        set_line(c, n);
        emit(c, OP_DEFCLASS, 3, cp->id, k, flags);
        break;
    }
    case N_SCLASS: {
        compile(c, n->a);
        Iseq *kid = compile_body(c, n->c, n->scope, 0, IS_CLASS, intern("singleton class"), n->line);
        emit(c, OP_SCLASS, 1, add_kid(c, kid));
        break;
    }
    case N_ITER: {
        Iseq *kid = compile_body(c, n->b, n->scope, n->c, IS_BLOCK, 0, n->line);
        emit(c, OP_LAMBDA, 1, add_kid(c, kid));
        break;
    }
    case N_SPLAT:
        compile(c, n->a);
        emit(c, OP_SPLATARRAY, 0);
        break;
    case N_ALIAS: emit(c, OP_ALIAS, 2, n->id, (int)n->ival); break;
    case N_UNDEF:
        for (int i = 0; i < n->n; i++) {
            emit(c, OP_UNDEF, 1, n->list[i]->id);
            if (i < n->n - 1) emit(c, OP_POP, 0);
        }
        break;
    case N_BLOCKPASS: cerr(c, "block argument should not be given");
    default: cerr(c, "can't compile node %d", n->type);
    }
}

static Node *for_target(Node *t) {
    Node *n = xcalloc(1, sizeof(Node));
    *n = *t;
    if (n->type == N_LVAR) n->depth++;
    if (n->n) {
        n->list = xcalloc(n->n, sizeof(Node *));
        for (int i = 0; i < n->n; i++) n->list[i] = t->list[i] ? for_target(t->list[i]) : 0;
    }
    if (n->a && (n->type == N_SPLAT)) n->a = for_target(n->a);
    return n;
}

static void resolve(C *c) {
    Iseq *is = c->is;
    for (int i = 0; i < c->npatch; i++) {
        int at = c->patch[i];
        is->code[at] = c->lpos[is->code[at]];
    }
    for (int i = 0; i < is->nh; i++) {
        Handler *h = &is->h[i];
        h->start = c->lpos[h->start];
        h->end = c->lpos[h->end];
        h->pc = c->lpos[h->pc];
    }
}

static void setup_params(C *c, Node *params) {
    Iseq *is = c->is;
    if (!params) return;
    int npos = 0;
    for (int i = 0; i < params->n; i++) {
        int k = params->list[i]->ival;
        if (k == P_REQ || k == P_OPT || k == P_POST) npos++;
        if (k == P_KW) is->nkw++;
    }
    is->pos = xcalloc(npos + 1, sizeof(int));
    is->kwn = xcalloc(is->nkw + 1, sizeof(ID));
    is->kwidx = xcalloc(is->nkw + 1, sizeof(int));
    is->kwreq = xcalloc(is->nkw + 1, sizeof(bool));
    // positional parameters in order: req, opt, post
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < params->n; i++) {
            Node *pa = params->list[i];
            int want = pass == 0 ? P_REQ : pass == 1 ? P_OPT : P_POST;
            if (pa->ival != want) continue;
            is->pos[is->npos++] = pa->idx;
            if (want == P_REQ) is->req++;
            else if (want == P_OPT) is->opt++;
            else is->post++;
        }
    int k = 0;
    for (int i = 0; i < params->n; i++) {
        Node *pa = params->list[i];
        switch (pa->ival) {
        case P_REST: is->rest = pa->idx; break;
        case P_KWREST: is->kwrest = pa->idx; is->has_kw = true; break;
        case P_NOKW: is->has_kw = true; break;
        case P_BLOCK: is->block = pa->idx; break;
        case P_KW:
            is->kwn[k] = pa->id;
            is->kwidx[k] = pa->idx;
            is->kwreq[k] = pa->a == 0;
            is->has_kw = true;
            k++;
            break;
        }
    }
    if (is->type == IS_BLOCK) {
        int n = is->req + is->opt + is->post;
        is->auto_splat = params->flags != 1 && (n > 1 || (n > 0 && is->rest >= 0) || params->flags == 2);
    }
    // defaults for optional and keyword parameters
    for (int i = 0; i < params->n; i++) {
        Node *pa = params->list[i];
        if ((pa->ival == P_OPT || pa->ival == P_KW) && pa->a) {
            int skip = new_label(c);
            emit_int(c, OP_JUMP_IF_SET);
            emit_int(c, pa->idx);
            if (c->npatch == c->cpatch) {
                c->cpatch = c->cpatch ? c->cpatch * 2 : 16;
                c->patch = xrealloc(c->patch, c->cpatch * sizeof(int));
            }
            c->patch[c->npatch++] = is->len;
            emit_int(c, skip);
            compile(c, pa->a);
            emit(c, OP_SETLOCAL, 2, pa->idx, 0);
            place(c, skip);
        }
    }
    // destructuring: |(a, b), c|
    for (int i = 0; i < params->n; i++) {
        Node *pa = params->list[i];
        if (pa->a && (pa->ival == P_REQ || pa->ival == P_POST) && pa->a->type == N_MLHS) {
            emit(c, OP_GETLOCAL, 2, pa->idx, 0);
            assign_mlhs(c, pa->a);
        }
    }
}

static Iseq *compile_body(C *parent, Node *body, Scope *sc, Node *params, int type, ID name, int line) {
    C c = {0};
    c.parent = parent;
    c.sc = sc;
    c.jb = parent->jb;
    c.err = parent->err;
    c.errlen = parent->errlen;
    c.file = parent->file;
    c.line = line;
    c.retry_label = -1;
    if (type == IS_BLOCK) name = parent->is->name;
    c.is = iseq_new(type, name, parent->file);
    c.is->first_line = line;
    c.is->nlocals = sc ? sc->n : 0;
    c.is->lnames = xcalloc(c.is->nlocals + 1, sizeof(ID));
    if (sc) memcpy(c.is->lnames, sc->names, sc->n * sizeof(ID));
    if (type == IS_METHOD) c.def_params = params;
    setup_params(&c, params);
    // for loops: assign the loop variables from the block parameter
    if (type == IS_BLOCK && sc && sc->kind == S_FOR) {
        // the N_FOR node's targets are reached through the parent; see compile N_FOR
    }
    compile(&c, body);
    emit(&c, OP_LEAVE, 0);
    resolve(&c);
    free(c.lpos);
    free(c.ldepth);
    free(c.patch);
    return c.is;
}

Iseq *compile_program(const char *src, long len, const char *file, int line, VALUE *err) {
    char msg[512];
    gc_disabled++;
    Scope *top = 0;
    Node *n = parse_program(src, len, file, line, &top, msg, sizeof msg);
    Iseq *is = 0;
    if (n) {
        jmp_buf jb;
        C c = {0};
        c.jb = &jb;
        c.err = msg;
        c.errlen = sizeof msg;
        c.file = file;
        c.line = line;
        c.retry_label = -1;
        c.sc = top;
        if (!setjmp(jb)) {
            c.is = iseq_new(IS_TOP, intern("<main>"), file);
            c.is->first_line = line;
            c.is->nlocals = top->n;
            c.is->lnames = xcalloc(top->n + 1, sizeof(ID));
            memcpy(c.is->lnames, top->names, top->n * sizeof(ID));
            compile(&c, n);
            emit(&c, OP_LEAVE, 0);
            resolve(&c);
            is = c.is;
        }
    }
    gc_disabled--;
    if (!is) *err = str_cstr(msg);
    return is;
}

// --- ruby --dump: the instructions ---
static void dump(Iseq *is, FILE *out, int indent) {
    const char *kind = is->type == IS_TOP ? "top" : is->type == IS_METHOD ? "method" : is->type == IS_BLOCK ? "block" : "class";
    fprintf(out, "%*s== %s %s (%s:%d) locals=%d", indent, "", kind, id_name(is->name), is->file, is->first_line,
            is->nlocals);
    if (is->npos || is->rest >= 0 || is->nkw)
        fprintf(out, " params(req=%d opt=%d post=%d rest=%d kw=%d block=%d)", is->req, is->opt, is->post, is->rest,
                is->nkw, is->block);
    fputc('\n', out);
    for (int i = 0; i < is->nlocals; i++)
        if (is->lnames[i]) fprintf(out, "%*s  local %d: %s\n", indent, "", i, id_name(is->lnames[i]));
    for (int i = 0; i < is->nh; i++)
        fprintf(out, "%*s  %s [%04d, %04d) -> %04d sp=%d\n", indent, "", is->h[i].kind == H_RESCUE ? "rescue" : "ensure",
                is->h[i].start, is->h[i].end, is->h[i].pc, is->h[i].sp);
    for (int pc = 0; pc < is->len;) {
        int op = is->code[pc];
        fprintf(out, "%*s  %04d %-14s", indent, "", pc, op_names[op]);
        for (int k = 1; k < op_len[op]; k++) {
            int a = is->code[pc + k];
            bool idarg = (k == 1 && (op == OP_GETIVAR || op == OP_SETIVAR || op == OP_GETGVAR || op == OP_SETGVAR ||
                                     op == OP_GETCONST || op == OP_SETCONST || op == OP_GETCONST_FROM ||
                                     op == OP_GETCONST_TOP || op == OP_SETCONST_FROM || op == OP_SEND ||
                                     op == OP_DEFMETHOD || op == OP_DEFSMETHOD || op == OP_DEFCLASS ||
                                     op == OP_GETCVAR || op == OP_SETCVAR || op == OP_UNDEF || op == OP_ALIAS)) ||
                         (k == 2 && (op == OP_OPT_BIN || op == OP_DEFINED || op == OP_ALIAS));
            if (idarg) fprintf(out, " :%s", id_name(a));
            else if ((op == OP_PUTOBJ || op == OP_PUTSTR) && k == 1) {
                VALUE v = obj_inspect(is->lits[a]);
                if (v != Qundef && STRING_P(v)) fprintf(out, " %s", str_cz(v));
                else fprintf(out, " ?");
            } else fprintf(out, " %d", a);
        }
        fputc('\n', out);
        pc += op_len[op];
    }
    for (int i = 0; i < is->nkids; i++) dump(is->kids[i], out, indent + 2);
}

void iseq_dump(Iseq *is, FILE *out) { dump(is, out, 0); }
