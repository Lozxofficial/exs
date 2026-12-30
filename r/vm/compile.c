// The compiler: language objects to bytecode.
//
// Calls to base builtins that evaluate all their arguments (arithmetic,
// indexing, c, length, ...) get their arguments compiled inline (OP_CALLB);
// the VM checks at run time that the name still means that builtin and
// otherwise passes the values on as already-forced promises. Every other call
// compiles each argument to its own code object, run later as a promise.
#include <stdlib.h>
#include <string.h>
#include "r.h"
#include "bc.h"

typedef struct {
    int brk_depth, start_label_depth;
    int *brk_fix, nbrk, capbrk;   // JMPSP operands to patch to the exit
    int next_target, next_depth;
} Loop;

typedef struct {
    int32_t *ins;
    int n, cap;
    Obj *consts;
    int depth;
    Loop loops[64];
    int nloops;
    int vtmp_depth;   // stack slot of the value in a complex assignment, or -1
} Comp;

static void cexpr(Comp *c, Obj *e);

static void emit(Comp *c, int32_t v) {
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 64;
        c->ins = xrealloc(c->ins, sizeof(int32_t) * (size_t)c->cap);
    }
    c->ins[c->n++] = v;
}

static int konst(Comp *c, Obj *o) {
    Obj *k = c->consts;
    if (o->type == T_SYM || o->type == T_CHAR)
        for (int64_t i = 0; i < LEN(k); i++) if (OBJS(k)[i] == o) return (int)i;
    int64_t n = LEN(k);
    vec_reserve(k, n + 1);
    k->v.len = n + 1;
    OBJS(k)[n] = o;
    return (int)n;
}

static Obj *finish(Comp *c, Obj *src) {
    Obj *code = alloc_obj(T_CODE);
    code->code.ins = c->ins;
    code->code.n = c->n;
    code->code.consts = c->consts;
    code->code.src = src;
    return code;
}

static int is_sym(Obj *e, Obj *s) { return e == s; }

static int is_eager_builtin_name(Obj *sym) {
    if (sym->type != T_SYM) return 0;
    Obj *v = sym->sym.value;
    return v && v->type == T_BUILTIN && (v->bi.kind & 15) == BI_EAGER;
}

static void cassign(Comp *c, Obj *target, Obj *value, int super, Obj *call);

// one argument thunk: a constant, a symbol, or code
static Obj *thunk(Obj *a) {
    if (a == R_Missing || a->type == T_SYM) return a;
    if (a->type != T_LANG) return a; // constants
    return compile_expr(a, NULL);
}

static void ccall(Comp *c, Obj *e) {
    Obj *fn = OBJS(e)[0];
    int n = (int)LEN(e) - 1;
    if (fn->type == T_SYM && is_eager_builtin_name(fn)) {
        int base = c->depth;
        (void)base;
        int isdollar = fn == S_dollar || fn == S_at;
        for (int i = 1; i <= n; i++) {
            Obj *a = OBJS(e)[i];
            if (a == S_dots) { emit(c, OP_DOTS); c->depth++; continue; }
            if (a == R_Missing) { emit(c, OP_CONST); emit(c, konst(c, R_Missing)); c->depth++; continue; }
            if (isdollar && i == 2 && (a->type == T_SYM || a->type == T_STR)) {
                Obj *s = a->type == T_SYM ? mk_str(a->sym.name) : a;
                s->named = 2;
                emit(c, OP_CONST); emit(c, konst(c, s)); c->depth++;
                continue;
            }
            cexpr(c, a);
        }
        Obj *site = mk_list(2);
        OBJS(site)[0] = e;
        OBJS(site)[1] = fn;
        emit(c, OP_CALLB); emit(c, konst(c, site)); emit(c, n); emit(c, 0);
        c->depth -= n;
        c->depth++;
        return;
    }
    if (fn->type == T_SYM) { emit(c, OP_GETFUN); emit(c, konst(c, fn)); c->depth++; }
    else cexpr(c, fn);
    // c->depth now includes the function
    Obj *site = mk_list(n + 1);
    protect(site);
    OBJS(site)[0] = e;
    for (int i = 1; i <= n; i++) OBJS(site)[i] = thunk(OBJS(e)[i]);
    unprotect(1);
    emit(c, OP_CALL); emit(c, konst(c, site));
}

static void cloop_body(Comp *c, Obj *body) {
    cexpr(c, body);
    emit(c, OP_POP); c->depth--;
}

static int label(Comp *c) { return c->n; }
static int jump_slot(Comp *c, int op) { emit(c, op); emit(c, -1); return c->n - 1; }

static void push_loop(Comp *c, int next_target, int depth) {
    if (c->nloops >= 64) rerror(R_Nil, "loops nested too deeply");
    Loop *l = &c->loops[c->nloops++];
    memset(l, 0, sizeof *l);
    l->next_target = next_target;
    l->next_depth = depth;
    l->brk_depth = depth;
}
static void pop_loop(Comp *c, int exit) {
    Loop *l = &c->loops[--c->nloops];
    for (int i = 0; i < l->nbrk; i++) c->ins[l->brk_fix[i]] = exit;
    free(l->brk_fix);
}

static void cexpr(Comp *c, Obj *e) {
    switch (e->type) {
    case T_SYM:
        if (e == R_Missing) { emit(c, OP_CONST); emit(c, konst(c, R_Missing)); c->depth++; return; }
        if (e == S_tmp && c->vtmp_depth >= 0) { emit(c, OP_PICK); emit(c, c->vtmp_depth); c->depth++; return; }
        emit(c, OP_GETVAR); emit(c, konst(c, e)); c->depth++;
        return;
    case T_LANG: break;
    default:
        if (e == R_Nil) emit(c, OP_NULL);
        else { emit(c, OP_CONST); emit(c, konst(c, e)); }
        c->depth++;
        return;
    }
    Obj *fn = OBJS(e)[0];
    int n = (int)LEN(e) - 1;
    if (fn->type == T_SYM) {
        if (fn == S_brace) {
            if (n == 0) { emit(c, OP_NULL); c->depth++; return; }
            for (int i = 1; i <= n; i++) {
                cexpr(c, OBJS(e)[i]);
                if (i < n) { emit(c, OP_POP); c->depth--; }
            }
            return;
        }
        if (fn == S_paren && n == 1) { cexpr(c, OBJS(e)[1]); emit(c, OP_VISIBLE); return; }
        if ((fn == S_assign || fn == S_eqassign || fn == S_assign2) && n == 2) {
            cassign(c, OBJS(e)[1], OBJS(e)[2], fn == S_assign2, e);
            return;
        }
        if (fn == S_function) { emit(c, OP_MKCLOS); emit(c, konst(c, e)); c->depth++; return; }
        if (fn == S_if && (n == 2 || n == 3)) {
            cexpr(c, OBJS(e)[1]);
            int to_else = jump_slot(c, OP_BRIFNOT); emit(c, konst(c, e));
            c->depth--;
            int d = c->depth;
            cexpr(c, OBJS(e)[2]);
            int to_end = jump_slot(c, OP_JMP);
            c->ins[to_else] = label(c);
            c->depth = d;
            if (n == 3) cexpr(c, OBJS(e)[3]);
            else { emit(c, OP_NULL); emit(c, OP_INVISIBLE); c->depth++; }
            c->ins[to_end] = label(c);
            return;
        }
        if (fn == S_for && n == 3) {
            Obj *var = OBJS(e)[1];
            cexpr(c, OBJS(e)[2]);
            emit(c, OP_FORPREP); c->depth++;
            int step = label(c);
            int to_end = jump_slot(c, OP_FORSTEP); emit(c, konst(c, var));
            push_loop(c, step, c->depth);
            cloop_body(c, OBJS(e)[3]);
            emit(c, OP_JMP); emit(c, step);
            int end = label(c);
            c->ins[to_end] = end;
            pop_loop(c, end);
            emit(c, OP_POPN); emit(c, 2); c->depth -= 2;
            emit(c, OP_NULL); emit(c, OP_INVISIBLE); c->depth++;
            return;
        }
        if (fn == S_while && n == 2) {
            int top = label(c);
            cexpr(c, OBJS(e)[1]);
            int to_end = jump_slot(c, OP_BRIFNOT); emit(c, konst(c, e));
            c->depth--;
            push_loop(c, top, c->depth);
            cloop_body(c, OBJS(e)[2]);
            emit(c, OP_JMP); emit(c, top);
            int end = label(c);
            c->ins[to_end] = end;
            pop_loop(c, end);
            emit(c, OP_NULL); emit(c, OP_INVISIBLE); c->depth++;
            return;
        }
        if (fn == S_repeat && n == 1) {
            int top = label(c);
            push_loop(c, top, c->depth);
            cloop_body(c, OBJS(e)[1]);
            emit(c, OP_JMP); emit(c, top);
            pop_loop(c, label(c));
            emit(c, OP_NULL); emit(c, OP_INVISIBLE); c->depth++;
            return;
        }
        if (fn == S_break || fn == S_next) {
            if (c->nloops == 0) { emit(c, OP_BREAKERR); emit(c, OP_NULL); c->depth++; return; }
            Loop *l = &c->loops[c->nloops - 1];
            if (fn == S_next) { emit(c, OP_JMPSP); emit(c, l->next_target); emit(c, l->next_depth); }
            else {
                emit(c, OP_JMPSP);
                if (l->nbrk == l->capbrk) {
                    l->capbrk = l->capbrk ? l->capbrk * 2 : 4;
                    l->brk_fix = xrealloc(l->brk_fix, sizeof(int) * (size_t)l->capbrk);
                }
                l->brk_fix[l->nbrk++] = c->n;
                emit(c, -1);
                emit(c, l->brk_depth);
            }
            emit(c, OP_NULL); c->depth++; // unreachable, keeps the depth count right
            return;
        }
        if (fn == S_quote && n == 1 && !e->v.tags[1]) {
            emit(c, OP_CONST); emit(c, konst(c, OBJS(e)[1])); c->depth++;
            return;
        }
        if (fn == S_return && n <= 1) {
            if (n == 1) cexpr(c, OBJS(e)[1]); else { emit(c, OP_NULL); c->depth++; }
            emit(c, OP_RETURN);
            return;
        }
        if ((fn->sym.name[0] == '&' && fn->sym.name[1] == '&' && !fn->sym.name[2] && n == 2) ||
            (fn->sym.name[0] == '|' && fn->sym.name[1] == '|' && !fn->sym.name[2] && n == 2)) {
            int and = fn->sym.name[0] == '&';
            int k = konst(c, e);
            cexpr(c, OBJS(e)[1]);
            int to_end = jump_slot(c, and ? OP_LAND1 : OP_LOR1); emit(c, k);
            cexpr(c, OBJS(e)[2]);
            emit(c, and ? OP_LAND2 : OP_LOR2); emit(c, k);
            c->depth--;
            c->ins[to_end] = label(c);
            return;
        }
    }
    ccall(c, e);
}

// x <- v, f(x) <- v, `x$a[i] <- v`, ...
static Obj *repl_name(Obj *f) {
    char buf[300];
    snprintf(buf, sizeof buf, "%s<-", f->sym.name);
    return mk_sym(buf);
}

static Obj *build_assign(Obj *target, Obj *v, Obj *asg, Obj *call) {
    if (target->type == T_SYM) return lang3(asg, target, v);
    if (target->type == T_STR && LEN(target) == 1) return lang3(asg, mk_sym(CS(OBJS(target)[0])), v);
    if (target->type != T_LANG) rerror(call, "invalid assignment target");
    Obj *f = OBJS(target)[0];
    int n = (int)LEN(target) - 1;
    if (n < 1) rerror(call, "invalid assignment target");
    if (f->type == T_STR) f = mk_sym(CS(OBJS(f)[0]));
    if (f->type != T_SYM) rerror(call, "invalid function in complex assignment");
    Obj *rc = mk_lang(repl_name(f), n + 1);
    protect(rc);
    for (int i = 1; i <= n; i++) { OBJS(rc)[i] = OBJS(target)[i]; rc->v.tags[i] = target->v.tags[i]; }
    if ((f == S_dollar || f == S_at) && n == 2 && OBJS(rc)[2]->type == T_SYM) {
        Obj *s = mk_str(OBJS(rc)[2]->sym.name);
        s->named = 2;
        OBJS(rc)[2] = s;
    }
    OBJS(rc)[n + 1] = v;
    rc->v.tags[n + 1] = S_value;
    Obj *r = build_assign(OBJS(target)[1], rc, asg, call);
    unprotect(1);
    return r;
}

static void cassign(Comp *c, Obj *target, Obj *value, int super, Obj *call) {
    int op = super ? OP_SETVAR2 : OP_SETVAR;
    if (target->type == T_STR && LEN(target) == 1) target = mk_sym(CS(OBJS(target)[0]));
    if (target->type == T_SYM) {
        cexpr(c, value);
        emit(c, op); emit(c, konst(c, target));
        return;
    }
    if (target->type != T_LANG) rerror(call, "invalid (do_set) left-hand side to assignment");
    cexpr(c, value);
    int save = c->vtmp_depth;
    Obj *a = build_assign(target, S_tmp, super ? S_assign2 : S_assign, call);
    protect(a);
    // a replacement function that is not an eager builtin gets *tmp* as a
    // promise, so the value goes into the frame as R does it
    int env_tmp = 0;
    for (Obj *r = OBJS(a)[2]; r->type == T_LANG; r = OBJS(r)[LEN(r) - 1])
        if (!is_eager_builtin_name(OBJS(r)[0])) env_tmp = 1;
    if (env_tmp) {
        emit(c, OP_SETVAR); emit(c, konst(c, S_tmp));
        c->vtmp_depth = -1;
    } else c->vtmp_depth = c->depth - 1;
    Obj *rcall = OBJS(a)[2];
    Obj *fn = OBJS(rcall)[0];
    if (fn->type == T_SYM && is_eager_builtin_name(fn)) {
        // flag the outermost replacement builtin: it may change its first
        // argument in place when nothing else refers to it
        int n = (int)LEN(rcall) - 1;
        for (int i = 1; i <= n; i++) {
            Obj *x = OBJS(rcall)[i];
            if (x == S_dots) { emit(c, OP_DOTS); c->depth++; }
            else if (x == R_Missing) { emit(c, OP_CONST); emit(c, konst(c, R_Missing)); c->depth++; }
            else cexpr(c, x);
        }
        Obj *site = mk_list(2);
        OBJS(site)[0] = rcall;
        OBJS(site)[1] = fn;
        emit(c, OP_CALLB); emit(c, konst(c, site)); emit(c, n); emit(c, CALLB_ASSIGN);
        c->depth -= n;
        c->depth++;
    } else cexpr(c, rcall);
    emit(c, op); emit(c, konst(c, OBJS(a)[1]));
    emit(c, OP_POP); c->depth--;
    if (env_tmp) { emit(c, OP_RMVAR); emit(c, konst(c, S_tmp)); }
    emit(c, OP_INVISIBLE);
    unprotect(1);
    c->vtmp_depth = save;
}

Obj *compile_expr(Obj *expr, Obj *src) {
    Comp c = {0};
    c.vtmp_depth = -1;
    c.consts = mk_list(0);
    protect(c.consts);
    cexpr(&c, expr);
    emit(&c, OP_RETURN);
    Obj *code = finish(&c, src ? src : expr);
    unprotect(1);
    return code;
}

Obj *compile_fun(Obj *body) { return compile_expr(body, body); }
