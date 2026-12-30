// The abstract machine: runs compiled clauses, control constructs,
// choicepoints, cut, and catch/throw.
#include "pl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    I_H_VAR, I_H_VAL, I_H_CONST, I_H_BOX, I_H_STRUCT,
    I_U_VAR, I_U_VAL, I_U_CONST, I_U_BOX, I_U_VOID,
    I_P_VAR, I_P_VAL, I_P_CONST, I_P_BOX, I_P_STRUCT, I_P_VOID,
    I_BI, I_CUT, I_FAIL,
    I_E_TERM, I_E_REG, I_E_CONST, I_E_OP, I_E_IS, I_E_ISNEW, I_E_CMP,
    I_FRAME, I_EXEC, I_PROCEED
};

typedef struct {
    size_t idx;
    term old;
} TrailEnt;
extern TrailEnt *TR;
extern size_t TRtop;

enum { CP_BARRIER, CP_CLAUSES, CP_ALT, CP_CATCH, CP_NOOP };
typedef struct {
    int kind;
    bool live; // catch: active when the ball was thrown
    size_t h, tr;
    term goal;
    size_t cont, cutb;
    Clause *alt;
    uint64_t gen;
    term key;
    term catcher, recovery;
    size_t catchvar;
} Chp;

static Chp *CP;
static size_t CPtop, CPcap;

// machine registers
static term G;      // the goal to run next (0: take the next frame)
static size_t CONT; // the continuation frame (0: none)
static size_t CUTB; // where a cut in G cuts back to

static term *REGS;
static size_t REGtop, REGcap;
static term *BS;
static size_t BStop, BScap;

uint64_t inferences;
Block *pl_ball;

typedef struct Run {
    struct Run *prev;
    jmp_buf jb;
    size_t base; // the barrier choicepoint
    bool done;
    term sG;
    size_t sCONT, sCUTB, regtop, bstop;
    uint32_t bi;
} Run;
static Run *RUN;

int arith_op_of(uint32_t f);
void es_push_term(term t);
void es_op(int op, int arity);
term es_pop_term(void);
int es_compare(void);
void es_clear(void);
void trail_push(size_t idx, term old);

static void set_HB(void) { HB = CPtop ? CP[CPtop - 1].h : 0; }

static Chp *cp_push(int kind) {
    if (CPtop == CPcap) {
        CPcap = CPcap ? CPcap * 2 : 1024;
        CP = realloc(CP, CPcap * sizeof(Chp));
        if (!CP) fatal("out of memory (choicepoints)");
    }
    Chp *c = &CP[CPtop++];
    c->kind = kind;
    c->h = Htop;
    c->tr = TRtop;
    HB = Htop;
    return c;
}

// pops choicepoints down to n left
static void cp_pop_to(size_t n) {
    while (CPtop > n) {
        Chp *c = &CP[--CPtop];
        if (c->kind == CP_CLAUSES) {
            Pred *p = c->alt->pred;
            if (!--p->refs && p->ndead) pred_sweep(p);
        }
    }
    set_HB();
}

static void undo_to(const Chp *c) {
    while (TRtop > c->tr) {
        TRtop--;
        H[TR[TRtop].idx] = TR[TRtop].old;
    }
    Htop = c->h;
}

static void cut_to(size_t n) {
    if (n < CPtop) cp_pop_to(n);
}

static void reg_need(size_t n) {
    if (REGtop + n > REGcap) {
        while (REGtop + n > REGcap) REGcap = REGcap ? REGcap * 2 : 4096;
        REGS = realloc(REGS, REGcap * sizeof(term));
        if (!REGS) fatal("out of memory");
    }
}
static void bs_push(term t) {
    if (BStop == BScap) {
        BScap = BScap ? BScap * 2 : 4096;
        BS = realloc(BS, BScap * sizeof(term));
        if (!BS) fatal("out of memory");
    }
    BS[BStop++] = t;
}

void throw_term(term ball) {
    Block *b = block_of(ball);
    free(pl_ball);
    pl_ball = b;
    if (!RUN) {
        Buf m = {0};
        write_term(&m, ball, W_QUOTED, 1200);
        fprintf(stderr, "prolog: uncaught exception outside the engine: %s\n", m.s);
        exit(2);
    }
    longjmp(RUN->jb, 1);
}

static size_t make_frame(term goal, size_t next, size_t cutb) {
    size_t f = heap_alloc(3);
    H[f] = goal;
    H[f + 1] = MKINT(next);
    H[f + 2] = MKINT(cutb);
    return f;
}

// --- control constructs ---
enum {
    CTL_TRUE = 1, CTL_FAIL, CTL_CONJ, CTL_DISJ, CTL_ITE, CTL_SOFT, CTL_NOT, CTL_CALL, CTL_CUT, CTL_CATCH,
    CTL_ITE_THEN, CTL_SOFT_THEN, CTL_NOT_DONE, CTL_CATCH_EXIT, CTL_ONCE, CTL_IGNORE, CTL_CUT_TO
};
static uint32_t f_ite_then, f_soft_then, f_not_done, f_catch_exit, f_cut_to;

static void reg_ctl(const char *name, int arity, int ctl) {
    Pred *p = pred_of(functor_of(intern_z(name), (uint32_t)arity));
    p->kind = P_CONTROL;
    p->ctl = ctl;
}

static term add_args(term g, const term *extra, size_t n) {
    g = deref(g);
    if (TAG(g) == TAG_REF) inst_error();
    if (!n) return g;
    uint32_t name;
    size_t ar;
    if (TAG(g) == TAG_ATM) {
        name = (uint32_t)VAL(g);
        ar = 0;
    } else if (TAG(g) == TAG_STR) {
        Functor *fn = &functors[VAL(H[VAL(g)])];
        name = fn->atom;
        ar = fn->arity;
    } else
        type_error("callable", g);
    term args[64];
    if (ar + n > 64) repr_error("max_arity");
    for (size_t k = 0; k < ar; k++) args[k] = H[VAL(g) + 1 + k];
    for (size_t k = 0; k < n; k++) args[ar + k] = extra[k];
    return make_struct(functor_of(name, (uint32_t)(ar + n)), args);
}

// --- running a clause ---

static bool exec_clause(Clause *cl, term g, size_t cont, size_t cutb) {
    size_t rb = REGtop, bsb = BStop;
    reg_need(cl->nregs);
    REGtop += cl->nregs;
#define R(i) REGS[rb + (i)]
    if (TAG(g) == TAG_STR) {
        size_t gi = VAL(g), ar = functors[VAL(H[gi])].arity;
        for (size_t k = 0; k < ar; k++) R(k) = H[gi + 1 + k];
    }
    const uint64_t *pc = cl->code;
    size_t S = 0;
    bool wr = false;
    for (;;) {
        uint64_t w = *pc++;
        unsigned op = w & 0xff;
        uint32_t a = (w >> 8) & 0xffffff, b = (uint32_t)(w >> 32);
        switch (op) {
        case I_H_VAR: R(a) = R(b); break;
        case I_H_VAL:
            if (!unify(R(a), R(b))) goto fail;
            break;
        case I_H_CONST: {
            term c = *pc++, t = deref(R(a));
            if (TAG(t) == TAG_REF) bind(VAL(t), c);
            else if (t != c) goto fail;
            break;
        }
        case I_H_BOX: {
            term v = block_to_heap(cl->pool[b]);
            if (!unify(R(a), v)) goto fail;
            break;
        }
        case I_H_STRUCT: {
            term t = deref(R(a));
            if (TAG(t) == TAG_REF) {
                size_t n = functors[b].arity;
                size_t i = heap_alloc(n + 1);
                H[i] = MK(TAG_FUN, b);
                bind(VAL(t), MK(TAG_STR, i));
                S = i + 1;
                wr = true;
            } else if (TAG(t) == TAG_STR && H[VAL(t)] == MK(TAG_FUN, b)) {
                S = VAL(t) + 1;
                wr = false;
            } else
                goto fail;
            break;
        }
        case I_U_VAR:
            if (wr) H[S] = MK(TAG_REF, S);
            R(a) = H[S];
            S++;
            break;
        case I_U_VAL:
            if (wr) H[S] = R(a);
            else if (!unify(R(a), H[S])) goto fail;
            S++;
            break;
        case I_U_CONST: {
            term c = *pc++;
            if (wr) H[S] = c;
            else {
                term t = deref(H[S]);
                if (TAG(t) == TAG_REF) bind(VAL(t), c);
                else if (t != c) goto fail;
            }
            S++;
            break;
        }
        case I_U_BOX: {
            term v = block_to_heap(cl->pool[b]);
            if (wr) H[S] = v;
            else if (!unify(H[S], v)) goto fail;
            S++;
            break;
        }
        case I_U_VOID:
            if (wr)
                for (uint32_t k = 0; k < a; k++, S++) H[S] = MK(TAG_REF, S);
            else
                S += a;
            break;
        case I_P_VAR: {
            term v = new_var();
            R(a) = v;
            bs_push(v);
            break;
        }
        case I_P_VAL: bs_push(R(a)); break;
        case I_P_CONST: bs_push(*pc++); break;
        case I_P_BOX: bs_push(block_to_heap(cl->pool[b])); break;
        case I_P_VOID: bs_push(new_var()); break;
        case I_P_STRUCT: {
            size_t n = functors[b].arity;
            size_t i = heap_alloc(n + 1);
            H[i] = MK(TAG_FUN, b);
            memcpy(&H[i + 1], &BS[BStop - n], n * sizeof(term));
            BStop -= n;
            bs_push(MK(TAG_STR, i));
            break;
        }
        case I_BI: {
            term args[16];
            memcpy(args, &BS[BStop - a], a * sizeof(term));
            BStop -= a;
            uint32_t saved = cur_bi_fun;
            cur_bi_fun = b;
            bool ok = functors[b].pred->fn(args);
            cur_bi_fun = saved;
            inferences++;
            if (!ok) goto fail;
            break;
        }
        case I_CUT: cut_to(cutb); break;
        case I_FAIL: goto fail;
        case I_E_TERM: es_push_term(BS[--BStop]); break;
        case I_E_REG: es_push_term(R(a)); break;
        case I_E_CONST: es_push_term(*pc++); break;
        case I_E_OP: es_op((int)a, (int)b); break;
        case I_E_ISNEW: R(a) = es_pop_term(); break;
        case I_E_IS: {
            term v = es_pop_term();
            if (!unify(BS[--BStop], v)) goto fail;
            break;
        }
        case I_E_CMP: {
            int c = es_compare();
            bool ok;
            switch (a) {
            case 0: ok = c == 0; break;
            case 1: ok = c != 0; break;
            case 2: ok = c < 0; break;
            case 3: ok = c > 0; break;
            case 4: ok = c <= 0; break;
            default: ok = c >= 0;
            }
            if (!ok) goto fail;
            break;
        }
        case I_FRAME: cont = make_frame(BS[--BStop], cont, cutb); break;
        case I_EXEC:
            G = BS[--BStop];
            CONT = cont;
            CUTB = cutb;
            REGtop = rb;
            return true;
        case I_PROCEED:
            G = 0;
            CONT = cont;
            REGtop = rb;
            return true;
        default: fatal("bad instruction");
        }
    }
fail:
    REGtop = rb;
    BStop = bsb;
    es_clear();
    return false;
#undef R
}

static inline bool visible(const Clause *c, uint64_t gen) { return c->born <= gen && (!c->died || c->died > gen); }

static Clause *next_clause(Clause *c, term key, uint64_t gen) {
    for (; c; c = c->next) {
        if (!visible(c, gen)) continue;
        if (key && c->key && c->key != key) continue;
        return c;
    }
    return NULL;
}

static term goal_key(term g) {
    if (TAG(g) != TAG_STR) return 0;
    return clause_key(H[VAL(g) + 1]);
}

static bool call_user(Pred *p, term g) {
    uint64_t gen = db_gen;
    term key = goal_key(g);
    Clause *cl = next_clause(p->first, key, gen);
    if (!cl) return false;
    Clause *nx = next_clause(cl->next, key, gen);
    size_t cutb = CPtop;
    if (nx) {
        Chp *c = cp_push(CP_CLAUSES);
        c->goal = g;
        c->cont = CONT;
        c->alt = nx;
        c->gen = gen;
        c->key = key;
        p->refs++;
    }
    return exec_clause(cl, g, CONT, cutb);
}

static void unknown_pred(uint32_t f) {
    Pred *p = functors[f].pred;
    if (p && p->dynamic) return;
    if (!flag_unknown_error) return;
    term pi[2] = {MK(TAG_ATM, functors[f].atom), MKINT(functors[f].arity)};
    uint32_t saved = cur_bi_fun;
    cur_bi_fun = UINT32_MAX;
    (void)saved;
    exist_error("procedure", make_struct(f_slash, pi));
}

static bool backtrack(Run *r) {
    for (;;) {
        if (CPtop <= r->base + 1) {
            undo_to(&CP[r->base]);
            cp_pop_to(r->base);
            r->done = true;
            return false;
        }
        Chp *c = &CP[CPtop - 1];
        undo_to(c);
        switch (c->kind) {
        case CP_CLAUSES: {
            Clause *cl = c->alt;
            Clause *nx = next_clause(cl->next, c->key, c->gen);
            term g = c->goal;
            size_t cont = c->cont, cutb = CPtop - 1;
            if (nx) c->alt = nx;
            else cp_pop_to(CPtop - 1);
            HB = Htop;
            set_HB();
            if (exec_clause(cl, g, cont, cutb)) return true;
            continue;
        }
        case CP_ALT:
            G = c->goal;
            CONT = c->cont;
            CUTB = c->cutb;
            cp_pop_to(CPtop - 1);
            return true;
        default: cp_pop_to(CPtop - 1); continue;
        }
    }
}

// looks for a catch/3 whose catcher unifies with the ball
static bool catch_ball(Run *r) {
    REGtop = r->regtop;
    BStop = r->bstop;
    es_clear();
    cur_bi_fun = r->bi;
    // which catch/3 calls were running when the ball was thrown
    for (size_t i = CPtop; i-- > r->base + 1;)
        if (CP[i].kind == CP_CATCH) {
            term v = H[CP[i].catchvar];
            CP[i].live = TAG(v) == TAG_REF && VAL(v) == CP[i].catchvar;
        }
    while (CPtop > r->base + 1) {
        Chp *c = &CP[CPtop - 1];
        undo_to(c);
        if (c->kind == CP_CATCH && c->live) {
            term catcher = c->catcher, recovery = c->recovery;
            size_t cont = c->cont;
            cp_pop_to(CPtop - 1);
            size_t h0 = Htop, tr0 = TRtop, hb0 = HB;
            HB = Htop + 1 > Hcap ? Htop : Htop; // trail every binding
            HB = (size_t)-1;
            term ball = block_to_heap(pl_ball);
            bool ok = unify(catcher, ball);
            HB = hb0;
            if (ok) {
                // keep only the trail entries older bindings need
                size_t keep = tr0;
                for (size_t k = tr0; k < TRtop; k++)
                    if (TR[k].idx < HB) TR[keep++] = TR[k];
                TRtop = keep;
                G = recovery;
                CONT = cont;
                CUTB = CPtop;
                return true;
            }
            while (TRtop > tr0) {
                TRtop--;
                H[TR[TRtop].idx] = TR[TRtop].old;
            }
            Htop = h0;
            continue;
        }
        cp_pop_to(CPtop - 1);
    }
    undo_to(&CP[r->base]);
    cp_pop_to(r->base);
    r->done = true;
    return false;
}

static uint32_t *atom_fun0; // atom -> functor name/0, cached
static size_t atom_fun0_n;
static uint32_t fun0(uint32_t a) {
    if (a >= atom_fun0_n) {
        size_t n = natoms + 1024;
        atom_fun0 = realloc(atom_fun0, n * sizeof(uint32_t));
        for (size_t i = atom_fun0_n; i < n; i++) atom_fun0[i] = UINT32_MAX;
        atom_fun0_n = n;
    }
    if (atom_fun0[a] == UINT32_MAX) atom_fun0[a] = functor_of(a, 0);
    return atom_fun0[a];
}

static int run(Run *r, bool redo) {
    if (setjmp(r->jb)) {
        if (!catch_ball(r)) return -1;
    } else if (redo) {
        if (!backtrack(r)) return 0;
    }
    for (;;) {
        if (!G) {
            if (!CONT) return 1;
            size_t f = CONT;
            G = H[f];
            CONT = (size_t)INTVAL(H[f + 1]);
            CUTB = (size_t)INTVAL(H[f + 2]);
        }
        term g = deref(G);
        G = 0;
        uint32_t fi;
        if (TAG(g) == TAG_STR) fi = (uint32_t)VAL(H[VAL(g)]);
        else if (TAG(g) == TAG_ATM) fi = fun0((uint32_t)VAL(g));
        else if (TAG(g) == TAG_REF) {
            cur_bi_fun = UINT32_MAX;
            inst_error();
        } else {
            cur_bi_fun = UINT32_MAX;
            type_error("callable", g);
        }
        inferences++;
        Pred *p = functors[fi].pred;
        bool ok;
        if (!p) {
            unknown_pred(fi);
            ok = false;
        } else
            switch (p->kind) {
            case P_USER: ok = call_user(p, g); break;
            case P_BUILTIN: {
                term args[16];
                size_t n = functors[fi].arity;
                if (n) memcpy(args, &H[VAL(g) + 1], n * sizeof(term));
                cur_bi_fun = fi;
                ok = p->fn(args);
                cur_bi_fun = UINT32_MAX;
                break;
            }
            case P_CONTROL: {
                size_t gi = VAL(g);
                ok = true;
                switch (p->ctl) {
                case CTL_TRUE: break;
                case CTL_FAIL: ok = false; break;
                case CTL_CONJ:
                    CONT = make_frame(H[gi + 2], CONT, CUTB);
                    G = H[gi + 1];
                    break;
                case CTL_DISJ: {
                    term l = deref(H[gi + 1]);
                    if (TAG(l) == TAG_STR && (VAL(H[VAL(l)]) == f_arrow || VAL(H[VAL(l)]) == f_softarrow)) {
                        bool soft = VAL(H[VAL(l)]) == f_softarrow;
                        size_t b = CPtop;
                        Chp *c = cp_push(CP_ALT);
                        c->goal = H[gi + 2];
                        c->cont = CONT;
                        c->cutb = CUTB;
                        term t[2] = {MKINT(b), H[VAL(l) + 2]};
                        CONT = make_frame(make_struct(soft ? f_soft_then : f_ite_then, t), CONT, CUTB);
                        G = H[VAL(l) + 1];
                        CUTB = CPtop;
                    } else {
                        Chp *c = cp_push(CP_ALT);
                        c->goal = H[gi + 2];
                        c->cont = CONT;
                        c->cutb = CUTB;
                        G = l;
                    }
                    break;
                }
                case CTL_ITE:
                case CTL_SOFT: {
                    size_t b = CPtop;
                    Chp *c = cp_push(CP_ALT);
                    c->goal = a_fail;
                    c->cont = CONT;
                    c->cutb = CUTB;
                    term t[2] = {MKINT(b), H[gi + 2]};
                    CONT = make_frame(make_struct(p->ctl == CTL_SOFT ? f_soft_then : f_ite_then, t), CONT, CUTB);
                    G = H[gi + 1];
                    CUTB = CPtop;
                    break;
                }
                case CTL_ITE_THEN:
                    cut_to((size_t)INTVAL(H[gi + 1]));
                    G = H[gi + 2];
                    break;
                case CTL_SOFT_THEN: {
                    size_t b = (size_t)INTVAL(H[gi + 1]);
                    if (b < CPtop) CP[b].kind = CP_NOOP;
                    G = H[gi + 2];
                    break;
                }
                case CTL_NOT: {
                    size_t b = CPtop;
                    Chp *c = cp_push(CP_ALT);
                    c->goal = a_true;
                    c->cont = CONT;
                    c->cutb = CUTB;
                    term t = MKINT(b);
                    CONT = make_frame(make_struct(f_not_done, &t), CONT, CUTB);
                    G = H[gi + 1];
                    CUTB = CPtop;
                    break;
                }
                case CTL_NOT_DONE:
                    cut_to((size_t)INTVAL(H[gi + 1]));
                    ok = false;
                    break;
                case CTL_ONCE:
                case CTL_IGNORE: {
                    size_t b = CPtop;
                    if (p->ctl == CTL_IGNORE) {
                        Chp *c = cp_push(CP_ALT);
                        c->goal = a_true;
                        c->cont = CONT;
                        c->cutb = CUTB;
                    }
                    term t = MKINT(b);
                    CONT = make_frame(make_struct(f_cut_to, &t), CONT, CUTB);
                    G = H[gi + 1];
                    CUTB = CPtop;
                    break;
                }
                case CTL_CUT_TO: cut_to((size_t)INTVAL(H[gi + 1])); break;
                case CTL_CALL: {
                    size_t n = functors[fi].arity - 1;
                    term extra[8];
                    for (size_t k = 0; k < n; k++) extra[k] = H[gi + 2 + k];
                    cur_bi_fun = fi;
                    term goal = add_args(H[gi + 1], extra, n);
                    cur_bi_fun = UINT32_MAX;
                    // strip a module qualification
                    goal = deref(goal);
                    while (TAG(goal) == TAG_STR && VAL(H[VAL(goal)]) == f_colon) goal = deref(H[VAL(goal) + 2]);
                    if (TAG(goal) != TAG_ATM && TAG(goal) != TAG_STR) {
                        cur_bi_fun = fi;
                        if (TAG(goal) == TAG_REF) inst_error();
                        type_error("callable", goal);
                    }
                    G = goal;
                    CUTB = CPtop;
                    break;
                }
                case CTL_CUT: cut_to(CUTB); break;
                case CTL_CATCH: {
                    term v = new_var();
                    Chp *c = cp_push(CP_CATCH);
                    c->catcher = H[gi + 2];
                    c->recovery = H[gi + 3];
                    c->cont = CONT;
                    c->cutb = CUTB;
                    c->catchvar = VAL(v);
                    CONT = make_frame(make_struct(f_catch_exit, &v), CONT, CUTB);
                    G = H[gi + 1];
                    CUTB = CPtop;
                    break;
                }
                case CTL_CATCH_EXIT: {
                    term v = deref(H[gi + 1]);
                    if (TAG(v) == TAG_REF) {
                        if (CPtop && CP[CPtop - 1].kind == CP_CATCH && CP[CPtop - 1].catchvar == VAL(v))
                            cp_pop_to(CPtop - 1);
                        bind(VAL(v), a_nil);
                    }
                    break;
                }
                }
                break;
            }
            default:
                unknown_pred(fi);
                ok = false;
            }
        if (!ok && !backtrack(r)) return 0;
    }
}

static int start(term goal) {
    Run *r = calloc(1, sizeof(Run));
    r->prev = RUN;
    r->sG = G;
    r->sCONT = CONT;
    r->sCUTB = CUTB;
    r->regtop = REGtop;
    r->bstop = BStop;
    r->bi = cur_bi_fun;
    cp_push(CP_BARRIER);
    r->base = CPtop - 1;
    RUN = r;
    G = goal;
    CONT = 0;
    CUTB = CPtop;
    return run(r, false);
}

int solve_start(term goal) { return start(goal); }
int solve_next(void) {
    if (RUN->done) return 0;
    return run(RUN, true);
}
bool solve_has_more(void) { return !RUN->done && CPtop > RUN->base + 1; }

void solve_end(void) {
    Run *r = RUN;
    if (!r->done) cp_pop_to(r->base);
    G = r->sG;
    CONT = r->sCONT;
    CUTB = r->sCUTB;
    REGtop = r->regtop;
    BStop = r->bstop;
    cur_bi_fun = r->bi;
    RUN = r->prev;
    free(r);
}

// runs goal once, keeping its bindings; exceptions pass through
bool solve_once(term goal) {
    int rc = solve_start(goal);
    solve_end();
    if (rc < 0) throw_term(block_to_heap(pl_ball));
    return rc == 1;
}

// does a run contain choicepoints left (for the top level's "more?")
size_t engine_depth(void) { return CPtop; }

void engine_reset(void) {
    // between top-level queries
    CPtop = 0;
    HB = 0;
    TRtop = 0;
    REGtop = 0;
    BStop = 0;
    G = 0;
    CONT = 0;
}

void engine_init(void) {
    heap_alloc(1); // heap cell 0 is never a frame
    H[0] = MKINT(0);
    reg_ctl("true", 0, CTL_TRUE);
    reg_ctl("otherwise", 0, CTL_TRUE);
    reg_ctl("fail", 0, CTL_FAIL);
    reg_ctl("false", 0, CTL_FAIL);
    reg_ctl(",", 2, CTL_CONJ);
    reg_ctl(";", 2, CTL_DISJ);
    reg_ctl("|", 2, CTL_DISJ);
    reg_ctl("->", 2, CTL_ITE);
    reg_ctl("*->", 2, CTL_SOFT);
    reg_ctl("\\+", 1, CTL_NOT);
    reg_ctl("not", 1, CTL_NOT);
    reg_ctl("!", 0, CTL_CUT);
    reg_ctl("once", 1, CTL_ONCE);
    reg_ctl("ignore", 1, CTL_IGNORE);
    reg_ctl("catch", 3, CTL_CATCH);
    for (int n = 1; n <= 8; n++) reg_ctl("call", n, CTL_CALL);
    reg_ctl("$ite_then", 2, CTL_ITE_THEN);
    reg_ctl("$soft_then", 2, CTL_SOFT_THEN);
    reg_ctl("$not_done", 1, CTL_NOT_DONE);
    reg_ctl("$catch_exit", 1, CTL_CATCH_EXIT);
    reg_ctl("$cut_to", 1, CTL_CUT_TO);
    f_ite_then = functor_of(intern_z("$ite_then"), 2);
    f_soft_then = functor_of(intern_z("$soft_then"), 2);
    f_not_done = functor_of(intern_z("$not_done"), 1);
    f_catch_exit = functor_of(intern_z("$catch_exit"), 1);
    f_cut_to = functor_of(intern_z("$cut_to"), 1);
}
