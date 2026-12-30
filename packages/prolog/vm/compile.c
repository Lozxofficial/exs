// The clause compiler: a clause becomes bytecode for the abstract machine
// that engine.c runs.
//
// Head arguments are matched with WAM-style get/unify instructions working on
// registers (the call's arguments are registers 0..arity-1). Then a "guard":
// the longest run of body goals that need no new frame (cut, arithmetic,
// comparisons, type tests and other deterministic builtins) runs right away,
// arithmetic compiled to stack code. The remaining body goals are built on
// the heap and pushed as continuation frames, last goal first.
#include "pl.h"
#include <stdlib.h>
#include <string.h>

enum {
    I_H_VAR, I_H_VAL, I_H_CONST, I_H_BOX, I_H_STRUCT,
    I_U_VAR, I_U_VAL, I_U_CONST, I_U_BOX, I_U_VOID,
    I_P_VAR, I_P_VAL, I_P_CONST, I_P_BOX, I_P_STRUCT, I_P_VOID,
    I_BI, I_CUT, I_FAIL,
    I_E_TERM, I_E_REG, I_E_CONST, I_E_OP, I_E_IS, I_E_ISNEW, I_E_CMP,
    I_FRAME, I_EXEC, I_PROCEED, I_NOPS
};

// operand layout per instruction, for the disassembler and the image writer:
// 'a' register in a, 'b' register in b, 'F' functor in b, 'n' number in a,
// 'k' pool index in b, 'c' constant term in the next word, 'o' arith op in a / arity in b, 'm' compare kind in a
static const struct {
    const char *name, *ops;
} idef[I_NOPS] = {
    [I_H_VAR] = {"get_var", "ab"},     [I_H_VAL] = {"get_val", "ab"},     [I_H_CONST] = {"get_const", "ac"},
    [I_H_BOX] = {"get_box", "ak"},     [I_H_STRUCT] = {"get_struct", "aF"}, [I_U_VAR] = {"unify_var", "a"},
    [I_U_VAL] = {"unify_val", "a"},    [I_U_CONST] = {"unify_const", "c"}, [I_U_BOX] = {"unify_box", "k"},
    [I_U_VOID] = {"unify_void", "n"},  [I_P_VAR] = {"put_var", "a"},       [I_P_VAL] = {"put_val", "a"},
    [I_P_CONST] = {"put_const", "c"},  [I_P_BOX] = {"put_box", "k"},       [I_P_STRUCT] = {"put_struct", "F"},
    [I_P_VOID] = {"put_void", ""},     [I_BI] = {"builtin", "nF"},         [I_CUT] = {"cut", ""},
    [I_FAIL] = {"fail", ""},           [I_E_TERM] = {"eval_term", ""},     [I_E_REG] = {"eval_reg", "a"},
    [I_E_CONST] = {"eval_const", "c"}, [I_E_OP] = {"eval_op", "o"},        [I_E_IS] = {"is", ""},
    [I_E_ISNEW] = {"is_new", "a"},     [I_E_CMP] = {"compare", "m"},       [I_FRAME] = {"frame", ""},
    [I_EXEC] = {"exec", ""},           [I_PROCEED] = {"proceed", ""},
};

#define W(op, a, b) ((uint64_t)(op) | ((uint64_t)(a) << 8) | ((uint64_t)(b) << 32))

typedef struct {
    size_t heapvar;
    int reg, count;
    bool seen;
} CVar;

typedef struct {
    CVar *vars;
    size_t nvars, vcap;
    int nregs;
    uint64_t *code;
    size_t n, cap;
    Block **pool;
    size_t npool;
} Comp;

static void emit(Comp *c, uint64_t w) {
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 64;
        c->code = realloc(c->code, c->cap * sizeof(uint64_t));
    }
    c->code[c->n++] = w;
}

static CVar *cvar(Comp *c, term v) {
    for (size_t i = 0; i < c->nvars; i++)
        if (c->vars[i].heapvar == VAL(v)) return &c->vars[i];
    return NULL;
}

static void count_vars(Comp *c, term t) {
    for (;;) {
        t = deref(t);
        if (TAG(t) == TAG_REF) {
            CVar *v = cvar(c, t);
            if (!v) {
                if (c->nvars == c->vcap) {
                    c->vcap = c->vcap ? c->vcap * 2 : 16;
                    c->vars = realloc(c->vars, c->vcap * sizeof(CVar));
                }
                v = &c->vars[c->nvars++];
                v->heapvar = VAL(t);
                v->count = 0;
                v->seen = false;
                v->reg = -1;
            }
            v->count++;
            return;
        }
        if (TAG(t) != TAG_STR) return;
        size_t i = VAL(t), n = functors[VAL(H[i])].arity;
        for (size_t k = 1; k < n; k++) count_vars(c, H[i + k]);
        t = H[i + n];
    }
}

static int reg_of(Comp *c, CVar *v) {
    if (v->reg < 0) v->reg = c->nregs++;
    return v->reg;
}

static uint32_t add_pool(Comp *c, term t) {
    c->pool = realloc(c->pool, (c->npool + 1) * sizeof(Block *));
    c->pool[c->npool] = block_of(t);
    return (uint32_t)c->npool++;
}

static bool is_const(term t) { return TAG(t) == TAG_ATM || TAG(t) == TAG_INT; }

static void head_arg(Comp *c, int src, term t);

static void head_struct(Comp *c, int src, term t) {
    size_t i = VAL(t), n = functors[VAL(H[i])].arity;
    emit(c, W(I_H_STRUCT, src, VAL(H[i])));
    struct {
        int reg;
        term t;
    } pend[64], *pp = pend;
    size_t npend = 0;
    if (n > 64) pp = malloc(n * sizeof(*pp));
    int voids = 0;
    for (size_t k = 1; k <= n; k++) {
        term a = deref(H[i + k]);
        if (TAG(a) == TAG_REF && cvar(c, a)->count == 1) {
            voids++;
            continue;
        }
        if (voids) {
            emit(c, W(I_U_VOID, voids, 0));
            voids = 0;
        }
        if (TAG(a) == TAG_REF) {
            CVar *v = cvar(c, a);
            emit(c, W(v->seen ? I_U_VAL : I_U_VAR, reg_of(c, v), 0));
            v->seen = true;
        } else if (is_const(a)) {
            emit(c, W(I_U_CONST, 0, 0));
            emit(c, a);
        } else if (TAG(a) == TAG_BOX)
            emit(c, W(I_U_BOX, 0, add_pool(c, a)));
        else {
            int r = c->nregs++;
            emit(c, W(I_U_VAR, r, 0));
            pp[npend].reg = r;
            pp[npend].t = a;
            npend++;
        }
    }
    if (voids) emit(c, W(I_U_VOID, voids, 0));
    for (size_t k = 0; k < npend; k++) head_arg(c, pp[k].reg, pp[k].t);
    if (pp != pend) free(pp);
}

static void head_arg(Comp *c, int src, term t) {
    t = deref(t);
    switch (TAG(t)) {
    case TAG_REF: {
        CVar *v = cvar(c, t);
        if (v->count == 1) return;
        emit(c, W(v->seen ? I_H_VAL : I_H_VAR, reg_of(c, v), src));
        v->seen = true;
        return;
    }
    case TAG_ATM:
    case TAG_INT:
        emit(c, W(I_H_CONST, src, 0));
        emit(c, t);
        return;
    case TAG_BOX: emit(c, W(I_H_BOX, src, add_pool(c, t))); return;
    case TAG_STR: head_struct(c, src, t); return;
    }
}

// builds t on the build stack
static void build(Comp *c, term t) {
    t = deref(t);
    switch (TAG(t)) {
    case TAG_REF: {
        CVar *v = cvar(c, t);
        if (v->count == 1) {
            emit(c, W(I_P_VOID, 0, 0));
            return;
        }
        emit(c, W(v->seen ? I_P_VAL : I_P_VAR, reg_of(c, v), 0));
        v->seen = true;
        return;
    }
    case TAG_ATM:
    case TAG_INT:
        emit(c, W(I_P_CONST, 0, 0));
        emit(c, t);
        return;
    case TAG_BOX: emit(c, W(I_P_BOX, 0, add_pool(c, t))); return;
    case TAG_STR: {
        size_t i = VAL(t), n = functors[VAL(H[i])].arity;
        // long lists: build the tail first? no: arguments in order, recursion on the last
        for (size_t k = 1; k <= n; k++) build(c, H[i + k]);
        emit(c, W(I_P_STRUCT, 0, VAL(H[i])));
        return;
    }
    }
}

int arith_op_of(uint32_t f);

static void expr(Comp *c, term t) {
    t = deref(t);
    switch (TAG(t)) {
    case TAG_REF: {
        CVar *v = cvar(c, t);
        if (v->seen) emit(c, W(I_E_REG, reg_of(c, v), 0));
        else {
            build(c, t);
            emit(c, W(I_E_TERM, 0, 0));
        }
        return;
    }
    case TAG_INT:
    case TAG_ATM:
        emit(c, W(I_E_CONST, 0, 0));
        emit(c, t);
        return;
    case TAG_STR: {
        uint32_t f = (uint32_t)VAL(H[VAL(t)]);
        int op = arith_op_of(f);
        if (op >= 0 && functors[f].arity <= 2) {
            for (size_t k = 1; k <= functors[f].arity; k++) expr(c, H[VAL(t) + k]);
            emit(c, W(I_E_OP, op, functors[f].arity));
            return;
        }
    }
    // fall through
    default:
        build(c, t);
        emit(c, W(I_E_TERM, 0, 0));
    }
}

static const char *cmp_names[] = {"=:=", "=\\=", "<", ">", "=<", ">="};

// compiles g into the guard if it can run there; false otherwise
static bool guard_goal(Comp *c, term g) {
    g = deref(g);
    if (g == ATOM("!")) {
        emit(c, W(I_CUT, 0, 0));
        return true;
    }
    if (g == a_true) return true;
    if (g == a_fail || g == ATOM("false")) {
        emit(c, W(I_FAIL, 0, 0));
        return true;
    }
    if (!is_callable(g)) return false;
    uint32_t f = term_functor(g);
    Functor *fn = &functors[f];
    if (fn->arity == 2) {
        const char *name = atoms[fn->atom].name;
        if (!strcmp(name, "is")) {
            expr(c, H[VAL(g) + 2]);
            term x = deref(H[VAL(g) + 1]);
            CVar *v = TAG(x) == TAG_REF ? cvar(c, x) : NULL;
            if (v && !v->seen) {
                emit(c, W(I_E_ISNEW, v->count == 1 ? c->nregs++ : reg_of(c, v), 0));
                v->seen = true;
            } else {
                build(c, x);
                emit(c, W(I_E_IS, 0, 0));
            }
            return true;
        }
        for (int k = 0; k < 6; k++)
            if (!strcmp(name, cmp_names[k])) {
                expr(c, H[VAL(g) + 1]);
                expr(c, H[VAL(g) + 2]);
                emit(c, W(I_E_CMP, k, 0));
                return true;
            }
    }
    Pred *p = fn->pred;
    if (!p || p->kind != P_BUILTIN || !p->inline_ok) return false;
    for (size_t k = 1; k <= fn->arity; k++) build(c, H[VAL(g) + k]);
    emit(c, W(I_BI, fn->arity, f));
    return true;
}

static void flatten(term b, term **goals, size_t *n, size_t *cap) {
    for (;;) {
        b = deref(b);
        if (TAG(b) == TAG_STR && VAL(H[VAL(b)]) == f_comma) {
            flatten(H[VAL(b) + 1], goals, n, cap);
            b = H[VAL(b) + 2];
            continue;
        }
        if (*n == *cap) {
            *cap = *cap ? *cap * 2 : 16;
            *goals = realloc(*goals, *cap * sizeof(term));
        }
        (*goals)[(*n)++] = b;
        return;
    }
}

term clause_key(term t) {
    t = deref(t);
    switch (TAG(t)) {
    case TAG_ATM:
    case TAG_INT: return t;
    case TAG_STR: return H[VAL(t)];
    case TAG_BOX: return MK(TAG_BOX, 0);
    }
    return 0;
}

Clause *compile_clause(term cl) {
    cl = deref(cl);
    term head = cl, body = a_true;
    if (TAG(cl) == TAG_STR && VAL(H[VAL(cl)]) == f_neck2) {
        head = deref(H[VAL(cl) + 1]);
        body = deref(H[VAL(cl) + 2]);
    }
    if (TAG(head) == TAG_REF) inst_error();
    if (!is_callable(head)) type_error("callable", head);
    Comp c = {0};
    size_t arity = arity_of(head);
    c.nregs = (int)arity;
    count_vars(&c, head);
    count_vars(&c, body);
    // head
    for (size_t k = 0; k < arity; k++) head_arg(&c, (int)k, H[VAL(head) + 1 + k]);
    // body goals
    term *goals = NULL;
    size_t ng = 0, gcap = 0;
    flatten(body, &goals, &ng, &gcap);
    for (size_t k = 0; k < ng; k++) {
        term g = deref(goals[k]);
        if (TAG(g) == TAG_REF) goals[k] = make_struct(f_call1, &g);
        else if (!is_callable(g)) {
            free(goals);
            free(c.code);
            free(c.vars);
            type_error("callable", body);
        }
    }
    size_t first = 0;
    while (first < ng && guard_goal(&c, goals[first])) first++;
    if (first == ng) emit(&c, W(I_PROCEED, 0, 0));
    else {
        for (size_t k = ng - 1; k > first; k--) {
            build(&c, goals[k]);
            emit(&c, W(I_FRAME, 0, 0));
        }
        build(&c, goals[first]);
        emit(&c, W(I_EXEC, 0, 0));
    }
    free(goals);
    Clause *k = calloc(1, sizeof(Clause));
    k->code = c.code;
    k->ncode = c.n;
    k->nregs = (uint32_t)c.nregs;
    k->pool = c.pool;
    k->npool = c.npool;
    k->key = arity ? clause_key(H[VAL(head) + 1]) : 0;
    k->src = block_of(cl);
    k->pred = pred_of(term_functor(head));
    free(c.vars);
    return k;
}

// --- the disassembler (vm_listing/1) ---
void disassemble(Clause *cl, Stream *s) {
    Buf b = {0};
    for (size_t pc = 0; pc < cl->ncode;) {
        uint64_t w = cl->code[pc++];
        unsigned op = w & 0xff;
        uint32_t a = (w >> 8) & 0xffffff, bb = (uint32_t)(w >> 32);
        b.len = 0;
        buf_printf(&b, "    %-12s", op < I_NOPS ? idef[op].name : "?");
        const char *o = op < I_NOPS ? idef[op].ops : "";
        for (; *o; o++) {
            switch (*o) {
            case 'a': buf_printf(&b, " R%u", a); break;
            case 'b': buf_printf(&b, " R%u", bb); break;
            case 'n': buf_printf(&b, " %u", a); break;
            case 'k': buf_printf(&b, " #%u", bb); break;
            case 'F': buf_printf(&b, " %s/%u", atoms[functors[bb].atom].name, functors[bb].arity); break;
            case 'c':
                buf_addc(&b, ' ');
                write_term(&b, cl->code[pc++], W_QUOTED, 999);
                break;
            case 'o': buf_printf(&b, " op%u/%u", a, bb); break;
            case 'm': buf_printf(&b, " %s", cmp_names[a]); break;
            }
        }
        buf_addc(&b, '\n');
        s_write(s, b.s, b.len);
    }
    free(b.s);
}

// --- predicates and the database ---
uint64_t db_gen = 1;

Pred *pred_of(uint32_t f) {
    Functor *fn = &functors[f];
    if (!fn->pred) {
        fn->pred = calloc(1, sizeof(Pred));
        fn->pred->fun = f;
        fn->pred->kind = P_UNDEF;
    }
    return fn->pred;
}

void add_clause(Clause *c, bool front) {
    Pred *p = c->pred;
    if (p->kind == P_UNDEF) p->kind = P_USER;
    c->born = ++db_gen;
    if (front) {
        c->next = p->first;
        p->first = c;
        if (!p->last) p->last = c;
    } else {
        if (p->last) p->last->next = c;
        else p->first = c;
        p->last = c;
    }
    p->nclauses++;
}

// clauses retracted while a choicepoint might still point at them are
// unlinked later (pred_sweep, when no choicepoint uses the predicate)
static Clause *graveyard;

void pred_sweep(Pred *p);

void erase_clause(Clause *c) {
    if (c->died) return;
    c->died = ++db_gen;
    c->pred->nclauses--;
    c->pred->ndead++;
    if (!c->pred->refs) pred_sweep(c->pred);
}

void pred_sweep(Pred *p) {
    Clause **pp = &p->first, *prev = NULL;
    while (*pp) {
        Clause *c = *pp;
        if (c->died) {
            *pp = c->next;
            c->next = graveyard;
            graveyard = c;
        } else {
            prev = c;
            pp = &c->next;
        }
    }
    p->last = prev;
    p->ndead = 0;
}

// frees retracted clauses: only between top-level goals, when no clause code is running
void free_graveyard(void) {
    while (graveyard) {
        Clause *c = graveyard;
        graveyard = c->next;
        free(c->code);
        for (size_t i = 0; i < c->npool; i++) free(c->pool[i]);
        free(c->pool);
        free(c->src);
        free(c);
    }
}

void pred_wipe(Pred *p) {
    for (Clause *c = p->first; c; c = c->next)
        if (!c->died) erase_clause(c);
}
