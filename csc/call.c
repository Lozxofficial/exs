// Calls: overload resolution, type inference, arguments (ref/out, params,
// defaults, named), extension methods, delegates, lambdas and local
// functions, object and array creation.
#include <stdlib.h>
#include <string.h>
#include "gen.h"

typedef struct {
    Node *node;   // the argument expression (inner, without ref/out/name)
    Type *type;   // its type (T_LAMBDA for lambdas, NULL for `out var`)
    int mod;      // 1 ref, 2 out
    char *name;   // named argument
    bool on_stack; // the receiver of an extension call
} Arg;

typedef struct {
    Method *m;
    Type **targs;
    int cost;
    bool expanded;
    int *map;     // argument -> parameter
    bool ok;
} Cand;

typedef struct LocalFn {
    Method *m;
    Node *node;
    VEC(Local *) caps; // the outer locals, by name
    bool has_this;
    bool compiled;
    bool capped;
    StrVec tparams;
} LocalFn;

static Type *placeholder(int k) {
    return tvar(fmt("?%d", k), NULL);
}

static bool has_placeholder(Type *t) {
    if (!t) return false;
    switch (t->kind) {
    case T_TVAR: return t->tvname[0] == '?';
    case T_ARRAY: return has_placeholder(t->elem);
    case T_CLASS:
        for (int i = 0; i < t->nargs; i++)
            if (has_placeholder(t->args[i])) return true;
    }
    return false;
}

// ---------------- names used in a body (for captures) ----------------

static void names_in(Node *n, StrVec *out, bool nested_only, bool inside);

static void names_vec(NodeVec *v, StrVec *out, bool nested_only, bool inside) {
    for (int i = 0; i < v->len; i++) names_in(v->data[i], out, nested_only, inside);
}

static void add_name(StrVec *out, char *n) {
    for (int i = 0; i < out->len; i++)
        if (!strcmp(out->data[i], n)) return;
    vpush(*out, n);
}

// All names (E_NAME) used in n; with nested_only, only those inside nested
// lambdas and local functions.
static void names_in(Node *n, StrVec *out, bool nested_only, bool inside) {
    if (!n) return;
    if (n->kind == E_NAME && (inside || !nested_only)) add_name(out, n->name);
    if (n->kind == E_INTERP) {
        for (int i = 0; i < n->args.len; i++)
            if (n->args.data[i]->kind == E_HOLE) names_in(n->args.data[i]->lhs, out, nested_only, inside);
        return;
    }
    bool in = inside || n->kind == E_LAMBDA || n->kind == S_LOCALFN;
    names_in(n->lhs, out, nested_only, in);
    names_in(n->rhs, out, nested_only, in);
    names_in(n->cond, out, nested_only, in);
    names_in(n->body, out, nested_only, in);
    names_in(n->els, out, nested_only, in);
    names_in(n->init, out, nested_only, in);
    names_in(n->inc, out, nested_only, in);
    names_vec(&n->args, out, nested_only, in);
    names_vec(&n->list2, out, nested_only, in);
    if (n->kind == S_LOCALFN && n->fn) {
        names_in(n->fn->body, out, nested_only, true);
        for (int i = 0; i < n->fn->params.len; i++)
            if (n->fn->params.data[i]->def) names_in(n->fn->params.data[i]->def, out, nested_only, true);
    }
}

void captured_names(Node *body, StrVec *out) {
    names_in(body, out, true, false);
}

// ---------------- argument analysis ----------------

static void analyze_args(NodeVec *args, Arg *out) {
    for (int i = 0; i < args->len; i++) {
        Node *a = args->data[i];
        Arg *g = &out[i];
        memset(g, 0, sizeof *g);
        if (a->kind == E_ARGMOD && a->ival == 0 && a->str) {
            g->name = a->str;
            a = a->lhs;
        }
        if (a->kind == E_ARGMOD) {
            g->mod = a->ival;
            g->node = a->lhs;
            if (a->lhs->kind == E_OUTVAR) {
                g->type = a->lhs->type->is_var ? NULL : resolve_type(a->lhs->type);
                g->mod = 2;
            } else if (a->lhs->kind == E_DISCARD) {
                g->type = a->lhs->type && !a->lhs->type->is_var ? resolve_type(a->lhs->type) : NULL;
            } else g->type = type_of(a->lhs, NULL);
            continue;
        }
        if (a->kind == E_OUTVAR) {
            g->mod = 2;
            g->node = a;
            g->type = a->type->is_var ? NULL : resolve_type(a->type);
            continue;
        }
        if (a->kind == E_DISCARD && a->type) {
            g->mod = 2;
            g->node = a;
            g->type = a->type->is_var ? NULL : resolve_type(a->type);
            continue;
        }
        g->node = a;
        g->type = type_of(a, NULL);
    }
}

// ---------------- inference ----------------

static int tp_index(Method *m, Type *t) {
    if (t->kind != T_TVAR) return -1;
    for (int i = 0; i < m->tparams.len; i++)
        if (!strcmp(m->tparams.data[i], t->tvname)) return i;
    return -1;
}

static void unify(Method *m, Type *p, Type *a, Type **targs) {
    if (!a || !p) return;
    int k = tp_index(m, p);
    if (k >= 0) {
        if (a->kind == T_NULL || a->kind == T_LAMBDA || a->kind == T_GROUP || a->kind == T_ERROR) return;
        if (!targs[k]) targs[k] = a;
        else if (!same_type(targs[k], a)) {
            if (implicit_ok(targs[k], a, NULL) && !implicit_ok(a, targs[k], NULL)) targs[k] = a;
        }
        return;
    }
    if (p->kind == T_ARRAY) {
        if (a->kind == T_ARRAY) unify(m, p->elem, a->elem, targs);
        return;
    }
    if (p->kind != T_CLASS || !p->nargs) return;
    if (is_class(p, "java/lang/Iterable") && a->kind == T_ARRAY) {
        unify(m, p->args[0], a->elem, targs);
        return;
    }
    if (is_class(p, "java/lang/Iterable") && is_string(a)) {
        unify(m, p->args[0], ty_char, targs);
        return;
    }
    if (a->kind != T_CLASS) return;
    Type *v = super_view(a, p->cls);
    if (!v || v->nargs != p->nargs) return;
    for (int i = 0; i < p->nargs; i++) unify(m, p->args[i], v->args[i], targs);
}

static Type *param_type(Method *m, Type *recv, int i, Type **targs) {
    Type *t = m->params[i];
    if (recv && !m->is_static) t = member_type(recv, m->owner, t);
    if (m->tparams.len && targs) t = subst(t, &m->tparams, targs);
    return t;
}

// for an unresolved inference: type parameters still free become placeholders
static Type **with_placeholders(Method *m, Type **targs) {
    Type **r = xcalloc(m->tparams.len + 1, sizeof(Type *));
    for (int i = 0; i < m->tparams.len; i++) r[i] = targs[i] ? targs[i] : placeholder(i);
    return r;
}

bool lambda_fits(Node *lam, Type *dtype, Type **ret_out);
static Node *group_lambda(Node *e, int nparams);

static bool is_functional(Type *t) {
    return t->kind == T_CLASS && (is_delegate(t) || sam_method(t->cls));
}

static Method *sam_of(Type *t) {
    return sam_method(t->cls);
}

// ---------------- binding a candidate ----------------

static char *param_name(Method *m, int i) {
    if (m->decl && i < m->decl->params.len) return m->decl->params.data[i]->name;
    return NULL;
}

static bool bind_candidate(Method *m, Type *recv, Arg *args, int n, Type **explicit_targs, int nt, bool expanded,
                           Cand *c) {
    memset(c, 0, sizeof *c);
    c->m = m;
    c->expanded = expanded;
    int np = m->nparams;
    if (expanded && !m->varargs) return false;
    c->map = xcalloc(n + 1, sizeof(int));
    bool *filled = xcalloc(np + 1, sizeof(bool));
    int pos = 0;
    for (int i = 0; i < n; i++) {
        if (args[i].name) {
            int k = -1;
            for (int j = 0; j < np; j++) {
                char *pn = param_name(m, j);
                if (pn && !strcmp(pn, args[i].name)) k = j;
            }
            if (k < 0 || filled[k]) return false;
            c->map[i] = k;
            filled[k] = true;
            continue;
        }
        if (expanded && pos >= np - 1) {
            c->map[i] = np - 1;
            filled[np - 1] = true;
            continue;
        }
        if (pos >= np) return false;
        c->map[i] = pos;
        filled[pos] = true;
        pos++;
    }
    for (int j = 0; j < np; j++) {
        if (filled[j]) continue;
        if (expanded && j == np - 1) continue;
        if (m->defaults && m->defaults[j]) continue;
        return false;
    }
    // type arguments
    Type **targs = NULL;
    if (m->tparams.len) {
        targs = xcalloc(m->tparams.len + 1, sizeof(Type *));
        if (nt) {
            if (nt != m->tparams.len) return false;
            for (int i = 0; i < nt; i++) targs[i] = explicit_targs[i];
        } else {
            for (int round = 0; round < 4; round++) {
                for (int i = 0; i < n; i++) {
                    if (args[i].type && args[i].type->kind == T_LAMBDA) continue;
                    if (!args[i].type) continue;
                    Type *p = m->params[c->map[i]];
                    if (recv && !m->is_static) p = member_type(recv, m->owner, p);
                    if (expanded && c->map[i] == np - 1 && p->kind == T_ARRAY) p = p->elem;
                    else if (args[i].mod && p->kind == T_ARRAY) p = p->elem;
                    unify(m, p, args[i].type, targs);
                }
                // lambdas whose parameter types are known give their return types
                bool progress = false;
                for (int i = 0; i < n; i++) {
                    if (!args[i].type || (args[i].type->kind != T_LAMBDA && args[i].type->kind != T_GROUP)) continue;
                    Type *p = m->params[c->map[i]];
                    if (recv && !m->is_static) p = member_type(recv, m->owner, p);
                    if (!is_functional(p)) continue;
                    Type *ps = subst(p, &m->tparams, with_placeholders(m, targs));
                    Method *sm = sam_of(ps);
                    if (!sm) continue;
                    bool ready = true;
                    for (int k = 0; k < sm->nparams; k++)
                        if (has_placeholder(member_type(ps, sm->owner, sm->params[k]))) ready = false;
                    if (!ready) continue;
                    Type *sret = member_type(ps, sm->owner, sm->ret);
                    if (!has_placeholder(sret)) continue;
                    Type *rt = NULL;
                    Node *lamnode = args[i].type->kind == T_GROUP ? group_lambda(args[i].node, sm->nparams) : args[i].node;
                    if (!lambda_fits(lamnode, ps, &rt) || !rt) continue;
                    // unify the SAM's declared return with rt
                    Type *declared = member_type(p, sm->owner, sm->ret);
                    Type **before = xcalloc(m->tparams.len + 1, sizeof(Type *));
                    memcpy(before, targs, m->tparams.len * sizeof(Type *));
                    if (rt->kind != T_VOID) unify(m, declared, rt, targs);
                    for (int k = 0; k < m->tparams.len; k++)
                        if (targs[k] != before[k]) progress = true;
                }
                if (!progress && round > 0) break;
            }
            for (int i = 0; i < m->tparams.len; i++)
                if (!targs[i]) {
                    if (getenv("CSC_DEBUG")) fprintf(stderr, "  %s: type argument %d not inferred\n", m->name, i);
                    return false;
                }
        }
    }
    c->targs = targs;
    // costs
    int cost = 0;
    for (int i = 0; i < n; i++) {
        int j = c->map[i];
        Type *p = param_type(m, recv, j, targs);
        int pm = m->pmods ? m->pmods[j] : (args[i].mod && p->kind == T_ARRAY ? args[i].mod : 0);
        if (args[i].mod) {
            // ref/out arguments: the parameter is an array cell of the same type
            if (p->kind != T_ARRAY) return false;
            if (m->pmods && !pm && m->decl) return false;
            if (args[i].type && !same_type(box_type(args[i].type), box_type(p->elem)) &&
                !(args[i].type->kind == T_ERROR))
                return false;
            continue;
        }
        if (pm) return false;
        if (expanded && j == np - 1) p = p->elem;
        Type *a = args[i].type;
        if (!a) return false;
        if (a->kind == T_LAMBDA) {
            if (!is_functional(p)) {
                if (getenv("CSC_DEBUG")) fprintf(stderr, "  %s: %s is not a delegate\n", m->name, type_name(p));
                return false;
            }
            if (!lambda_fits(a->lambda, p, NULL)) {
                if (getenv("CSC_DEBUG")) fprintf(stderr, "  %s: lambda does not fit %s\n", m->name, type_name(p));
                return false;
            }
            cost += 10;
            continue;
        }
        if (a->kind == T_GROUP) {
            if (!is_functional(p)) return false;
            Method *sm = sam_of(p);
            if (!sm) return false;
            cost += 10;
            continue;
        }
        int k = conversion_cost(a, p, args[i].node);
        if (k < 0) {
            if (getenv("CSC_DEBUG")) fprintf(stderr, "  %s: argument %d: %s to %s\n", m->name, i, type_name(a), type_name(p));
            return false;
        }
        cost += k;
    }
    if (expanded) cost += 1;
    if (m->tparams.len) cost += 1;
    c->cost = cost;
    c->ok = true;
    return true;
}

static Cand *pick(MethodVec *ms, Type *recv, Arg *args, int n, Type **targs, int nt, int line,
                  const char *what, bool report) {
    Cand best = {0};
    bool ambiguous = false;
    for (int i = 0; i < ms->len; i++) {
        for (int ex = 0; ex < 2; ex++) {
            Cand c;
            if (!bind_candidate(ms->data[i], recv, args, n, targs, nt, ex, &c)) continue;
            if (!best.ok || c.cost < best.cost) {
                best = c;
                ambiguous = false;
            } else if (c.cost == best.cost && c.m != best.m) {
                // more derived declarations come first: keep the first
                if (c.m->owner == best.m->owner && c.m->nparams == best.m->nparams && !c.m->tparams.len && !best.m->tparams.len)
                    ambiguous = true;
            }
            break; // the normal form wins over the expanded one
        }
    }
    if (!best.ok) {
        if (report) {
            int expected_n = -1;
            for (int i = 0; i < ms->len; i++) expected_n = ms->data[i]->nparams;
            if (ms->len == 1 && expected_n != n && !ms->data[0]->varargs)
                type_error(line, "no overload for method '%s' takes %d arguments", what, n);
            else {
                char *ts = "";
                for (int i = 0; i < n; i++)
                    ts = fmt("%s%s%s", ts, i ? ", " : "", args[i].type ? type_name(args[i].type) : "var");
                type_error(line, "no overload of '%s' matches the arguments (%s)", what, ts);
            }
        }
        return NULL;
    }
    (void)ambiguous;
    Cand *r = xmalloc(sizeof(Cand));
    *r = best;
    return r;
}

// ---------------- emitting arguments ----------------

typedef struct {
    Local *cell;
    Node *target;
    Type *cs;   // the C# element type, when the cell is an Object[] of generic code
} Writeback;
typedef VEC(Writeback) WbVec;

void gen_array_literal(Node *init, Type *arr);

static void gen_arg_value(Node *a, Type *p, Type *declared) {
    if (a->kind == E_LAMBDA) {
        gen_lambda(a, p);
        return;
    }
    if (a->kind == E_ARRAYLIT && p->kind == T_ARRAY) {
        gen_array_literal(a, p);
        return;
    }
    gen_expr_to(a, p);
    adapt_store_pub(p, declared);
}

static Node *name_node(const char *name, int line) {
    Node *nm = xcalloc(1, sizeof(Node));
    nm->kind = E_NAME;
    nm->name = (char *)name;
    nm->line = line;
    return nm;
}

// pushes the cell for a ref/out argument
static void gen_ref_arg(Arg *g, Type *p, Type *declared, WbVec *wb) {
    Type *et = p->kind == T_ARRAY ? p->elem : ty_object;
    Type *de = declared && erasure(declared)->kind == T_ARRAY ? erasure(declared)->elem : NULL;
    // out V with V = int: the method fills an Object[] cell
    bool generic = de && is_ref(de) && !same_type(de, erasure(et));
    Type *cellt = generic ? de : et;
    Node *a = g->node;
    if (a->kind == E_OUTVAR) {
        Type *t = g->type ? g->type : et;
        Local *l = new_var(a->name, t);
        if (l->boxed && !generic) {
            load_slot(array_of(t), l->slot);
            return;
        }
        Local *cell = temp_local(array_of(cellt));
        push_int(1);
        op_newarray(cellt);
        op(DUP);
        store_slot(array_of(cellt), cell->slot);
        Writeback w = {cell, name_node(a->name, a->line), generic ? et : NULL};
        vpush(*wb, w);
        return;
    }
    if (a->kind == E_DISCARD) {
        push_int(1);
        op_newarray(cellt);
        return;
    }
    if (a->kind == E_NAME && !generic) {
        Local *l = find_local(a->name, NULL);
        if (l && l->boxed) {
            load_slot(array_of(l->type), l->slot);
            return;
        }
    }
    Local *cell = temp_local(array_of(cellt));
    push_int(1);
    op_newarray(cellt);
    op(DUP);
    store_slot(array_of(cellt), cell->slot);
    if (g->mod == 1) {
        // copy the current value in
        op(DUP);
        op(ICONST_0);
        Type *t = gen_expr(a, NULL);
        coerce(t, et, NULL, a->line);
        if (generic) adapt_store_pub(et, de);
        op_astore(cellt);
    }
    Writeback w = {cell, a, generic ? et : NULL};
    vpush(*wb, w);
}

static void do_writebacks(WbVec *wb, Type **elem_types) {
    (void)elem_types;
    for (int i = 0; i < wb->len; i++) {
        Writeback *w = &wb->data[i];
        // target = cell[0]
        Node assign = {0};
        assign.kind = E_ASSIGN;
        assign.line = w->target->line;
        assign.lhs = w->target;
        if (w->cs) {
            // unbox the Object cell's value into a temporary of the C# type
            load_slot(w->cell->type, w->cell->slot);
            op(ICONST_0);
            op(AALOAD);
            if (is_prim(w->cs) || w->cs->kind == T_ENUM) {
                // null (out not set by a failed TryGetValue) is default(V)
                Label *some = new_label(), *end = new_label();
                op(DUP);
                jump(IFNONNULL, some);
                op(POP);
                default_value(w->cs);
                jump(GOTO, end);
                place(some);
                adapt_load_pub(ty_object, w->cs);
                place(end);
            } else adapt_load_pub(ty_object, w->cs);
            Local *v = temp_local(w->cs);
            store_slot(w->cs, v->slot);
            Local *alias = add_local("$wbv", w->cs);
            alias->slot = v->slot;
            assign.rhs = name_node("$wbv", w->target->line);
            gen_discard(&assign);
            continue;
        }
        // a node that loads the cell's element
        Local *alias = add_local("$cell", w->cell->type);
        alias->slot = w->cell->slot;
        Node idx = {0};
        idx.kind = E_INDEX;
        idx.line = w->target->line;
        Node nm = {0};
        nm.kind = E_NAME;
        nm.name = "$cell";
        idx.lhs = &nm;
        Node zero = {0};
        zero.kind = E_INT;
        vpush(idx.args, &zero);
        assign.rhs = &idx;
        gen_discard(&assign);
    }
}

// Emits the arguments (the receiver, if any, is on the stack), the call,
// and returns the result type.
static Type *emit_call(Cand *c, Type *recv, Arg *args, int n, int line, bool special, Type *recv_static) {
    Method *m = c->m;
    int np = m->nparams;
    WbVec wb = {0};
    // arguments in parameter order
    Arg **by_param = xcalloc(np + 1, sizeof(Arg *));
    VEC(Arg *) extra = {0};
    for (int i = 0; i < n; i++) {
        int j = c->map[i];
        if (c->expanded && j == np - 1) vpush(extra, &args[i]);
        else by_param[j] = &args[i];
    }
    for (int j = 0; j < np; j++) {
        Type *p = param_type(m, recv_static, j, c->targs);
        Type *declared = m->params[j];
        if (c->expanded && j == np - 1) {
            Type *et = p->elem;
            push_int(extra.len);
            op_newarray(et);
            for (int k = 0; k < extra.len; k++) {
                op(DUP);
                push_int(k);
                gen_arg_value(extra.data[k]->node, et, declared->kind == T_ARRAY ? declared->elem : ty_object);
                op_astore(declared->kind == T_ARRAY ? declared->elem : et);
            }
            continue;
        }
        Arg *g = by_param[j];
        if (!g) {
            Node *d = m->defaults ? m->defaults[j] : NULL;
            if (d) {
                if (d->kind == E_DEFAULT && !d->type) default_value(p);
                else gen_expr_to(d, p);
                adapt_store_pub(p, declared);
            } else op(ACONST_NULL);
            continue;
        }
        if (g->on_stack) {
            coerce(g->type, p, NULL, line);
            adapt_store_pub(p, declared);
            continue;
        }
        if (g->mod) {
            gen_ref_arg(g, p, declared, &wb);
            continue;
        }
        gen_arg_value(g->node, p, declared);
    }
    // Object.ToString on an unknown object: C# formatting
    if (!m->is_static && !strcmp(m->jname, "toString") && m->owner == ty_object->cls) {
        invoke_static("System/Rt", "Str", "(Ljava/lang/Object;)Ljava/lang/String;");
    } else invoke(m, special);
    Type *rt = m->is_ctor ? ty_void : m->ret;
    Type *rcs = rt;
    if (!m->is_static && recv_static) rcs = member_type(recv_static, m->owner, rcs);
    if (m->tparams.len && c->targs) rcs = subst(rcs, &m->tparams, c->targs);
    if (rcs->kind == T_TVAR && rcs->tvname[0] == '?') rcs = ty_object;
    adapt_load_pub(rt, rcs);
    if (wb.len) do_writebacks(&wb, NULL);
    (void)recv;
    return rcs;
}

// ---------------- extension methods ----------------

void extension_methods(const char *name, MethodVec *out) {
    for (int i = 0; i < all_decls.len; i++) {
        Decl *d = all_decls.data[i];
        if (!d->cls || !(d->cls->flags & C_EXTENSIONS)) continue;
        for (int k = 0; k < d->cls->methods.len; k++) {
            Method *m = d->cls->methods.data[k];
            if (m->ext && !strcmp(m->name, name)) vpush(*out, m);
        }
    }
    static const char *lib[] = {"System/Linq/Enumerable", "System/Collections/Generic/CollectionExtensions", 0};
    for (int i = 0; lib[i]; i++) {
        Class *c = jvm_class(lib[i]);
        if (!c) continue;
        load_members(c);
        for (int k = 0; k < c->methods.len; k++) {
            Method *m = c->methods.data[k];
            if (m->is_static && !strcmp(m->name, name) && m->nparams >= 1) {
                m->ext = true;
                vpush(*out, m);
            }
        }
    }
}

// ---------------- the delegate call ----------------

Type *gen_invoke_delegate(Type *dt, NodeVec *nargs, int line) {
    Method *sm = sam_of(dt);
    if (!sm) {
        type_error(line, "'%s' is not a delegate", type_name(dt));
        return ty_error;
    }
    int n = nargs->len;
    Arg *args = xcalloc(n + 1, sizeof(Arg));
    analyze_args(nargs, args);
    MethodVec v = {0};
    vpush(v, sm);
    Cand *c = pick(&v, dt, args, n, NULL, 0, line, "Invoke", true);
    if (!c) return ty_error;
    return emit_call(c, dt, args, n, line, false, dt);
}

// ---------------- local functions ----------------

static LocalFn *localfn_of(Node *n) {
    return n->sym;
}

// Looks a local function up in this body and the bodies around it.
static Node *find_localfn_node(const char *name, Ctx **where) {
    for (Ctx *c = ctx; c; c = c->outer)
        for (int i = c->localfns.len - 1; i >= 0; i--)
            if (!strcmp(c->localfns.data[i]->name, name)) {
                if (where) *where = c;
                return c->localfns.data[i];
            }
    return NULL;
}

static void ensure_localfn_method(Node *n, Ctx *def) {
    LocalFn *lf = n->sym;
    if (!lf) {
        lf = xcalloc(1, sizeof(LocalFn));
        lf->node = n;
        n->sym = lf;
    }
    if (lf->capped) return;
    lf->capped = true;
    Member *mem = n->fn;
    lf->has_this = def->has_this && !(mem->mods & M_STATIC);
    // captures: locals visible at the definition whose names the body uses
    StrVec used = {0};
    names_in(mem->body, &used, false, true);
    for (int i = 0; i < used.len; i++) {
        bool is_param = false;
        for (int k = 0; k < mem->params.len; k++)
            if (!strcmp(mem->params.data[k]->name, used.data[i])) is_param = true;
        if (is_param) continue;
        Local *found = NULL;
        for (int k = def->locals.len - 1; k >= 0; k--)
            if (def->locals.data[k]->name && !strcmp(def->locals.data[k]->name, used.data[i])) {
                found = def->locals.data[k];
                break;
            }
        if (found && found->name[0] != '$') vpush(lf->caps, found);
    }
    Method *m = xcalloc(1, sizeof(Method));
    m->owner = def->cls;
    m->name = mem->name;
    const char *outer = def->m ? def->m->jname : "init";
    if (outer[0] == '<') outer = !strcmp(outer, "<init>") ? "new" : "static";
    m->jname = fmt("%s$%s$%d", outer, mem->name, def->cls->lambdas++);
    m->is_static = true;
    m->is_private = true;
    for (int i = 0; i < mem->tparams.len; i++) vpush(m->tparams, mem->tparams.data[i]);
    // parameter types: [this] caps params
    Ctx *saved = ctx;
    ctx = def;
    int saved_tp = ctx->tparams.len;
    for (int i = 0; i < mem->tparams.len; i++) vpush(ctx->tparams, mem->tparams.data[i]);
    TypeVec ps = {0};
    if (lf->has_this) vpush(ps, class_type(def->cls, NULL, 0));
    for (int i = 0; i < lf->caps.len; i++) {
        Local *l = lf->caps.data[i];
        vpush(ps, l->boxed ? array_of(l->type) : l->type);
    }
    int first = ps.len;
    for (int i = 0; i < mem->params.len; i++) {
        Param *p = mem->params.data[i];
        Type *t = resolve_type(p->type);
        if (p->mod == 1 || p->mod == 2) t = array_of(t);
        vpush(ps, t);
    }
    m->ret = resolve_type(mem->type);
    ctx->tparams.len = saved_tp;
    ctx = saved;
    m->params = ps.data;
    m->nparams = ps.len;
    m->pmods = xcalloc(ps.len + 1, sizeof(int));
    m->defaults = xcalloc(ps.len + 1, sizeof(Node *));
    for (int i = 0; i < mem->params.len; i++) {
        Param *p = mem->params.data[i];
        if (p->mod == 1 || p->mod == 2) m->pmods[first + i] = p->mod;
        m->defaults[first + i] = p->def;
    }
    m->decl = mem;
    m->lambda = (Node *)(intptr_t)first; // number of hidden leading parameters
    lf->m = m;
}

Method *find_local_function(const char *name, Ctx **where) {
    Ctx *def;
    Node *n = find_localfn_node(name, &def);
    if (!n) return NULL;
    ensure_localfn_method(n, def);
    if (where) *where = def;
    return localfn_of(n)->m;
}

void compile_local_function(Node *n) {
    ensure_localfn_method(n, ctx);
    LocalFn *lf = n->sym;
    if (lf->compiled || dry) return;
    lf->compiled = true;
    Method *m = lf->m;
    Member *mem = n->fn;
    Ctx *c = xcalloc(1, sizeof(Ctx));
    Code *code = xcalloc(1, sizeof(Code));
    code->cw = ctx->code->cw;
    code->reachable = true;
    c->outer = ctx;
    c->code = code;
    c->cls = ctx->cls;
    c->decl = ctx->decl;
    c->m = m;
    c->is_lambda = true;
    c->has_this = lf->has_this;
    c->ret = m->ret;
    for (int i = 0; i < ctx->tparams.len; i++) vpush(c->tparams, ctx->tparams.data[i]);
    for (int i = 0; i < mem->tparams.len; i++) vpush(c->tparams, mem->tparams.data[i]);
    captured_names(mem->body, &c->captured);
    Ctx *saved = ctx;
    ctx = c;
    if (lf->has_this) alloc_slot(ty_object);
    for (int i = 0; i < lf->caps.len; i++) {
        Local *o = lf->caps.data[i];
        Local *l = xcalloc(1, sizeof(Local));
        l->name = o->name;
        l->type = o->type;
        l->boxed = o->boxed;
        l->slot = alloc_slot(o->boxed ? ty_object : o->type);
        vpush(c->locals, l);
    }
    int first = (int)(intptr_t)m->lambda;
    int *slots_of = xcalloc(mem->params.len + 1, sizeof(int));
    for (int i = 0; i < mem->params.len; i++) slots_of[i] = alloc_slot(m->params[first + i]);
    for (int i = 0; i < mem->params.len; i++) {
        Param *p = mem->params.data[i];
        Type *t = m->params[first + i];
        int slot = slots_of[i];
        Local *l = xcalloc(1, sizeof(Local));
        l->name = p->name;
        if (p->mod == 1 || p->mod == 2) {
            l->type = t->elem;
            l->boxed = true;
            l->slot = slot;
            vpush(c->locals, l);
            continue;
        }
        l->type = t;
        l->slot = slot;
        bool cap = false;
        for (int k = 0; k < c->captured.len; k++)
            if (!strcmp(c->captured.data[k], p->name)) cap = true;
        if (cap) {
            Local *b = new_var(p->name, t);
            load_slot(t, slot);
            store_local(b);
            continue;
        }
        vpush(c->locals, l);
    }
    // the function can call itself
    vpush(c->localfns, n);
    if (mem->expr_body) {
        if (m->ret->kind == T_VOID) gen_discard(mem->body);
        else gen_expr_to(mem->body, m->ret);
        op_return(m->ret);
    } else {
        gen_stmt(mem->body);
        if (code->reachable) {
            if (m->ret->kind != T_VOID) type_error(mem->line, "not all code paths return a value");
            op(RETURN);
        }
    }
    ctx = saved;
    method_desc(m);
    cw_method(ctx->code->cw, 0x1009, m->jname, method_desc(m), code, NULL);
}

static Type *gen_localfn_call(Node *call, Method *m, Ctx *def, Type **targs, int nt) {
    (void)def;
    Node *n = find_localfn_node(m->name, NULL);
    LocalFn *lf = n->sym;
    if (lf->has_this) load_slot(ty_object, 0);
    for (int i = 0; i < lf->caps.len; i++) {
        Local *o = lf->caps.data[i];
        Local *l = find_local(o->name, NULL);
        if (!l) {
            type_error(call->line, "local '%s' is not available here", o->name);
            op(ACONST_NULL);
            continue;
        }
        if (o->boxed && !l->boxed) type_error(call->line, "cannot capture '%s'", o->name);
        load_slot(o->boxed ? array_of(l->type) : l->type, l->slot);
    }
    int first = (int)(intptr_t)m->lambda;
    // a view of the method without the hidden parameters
    Method view = *m;
    view.params = m->params + first;
    view.nparams = m->nparams - first;
    view.pmods = m->pmods + first;
    view.defaults = m->defaults + first;
    view.desc = NULL;
    int nargs = call->args.len;
    Arg *args = xcalloc(nargs + 1, sizeof(Arg));
    analyze_args(&call->args, args);
    MethodVec v = {0};
    vpush(v, &view);
    Cand *c = pick(&v, NULL, args, nargs, targs, nt, call->line, m->name, true);
    if (!c) return ty_error;
    c->m = m;
    // emit_call over the real method with the mapping shifted
    for (int i = 0; i < nargs; i++) c->map[i] += first;
    Method shifted = *m;
    // emit the arguments for parameters first..np-1 only
    WbVec wb = {0};
    for (int j = first; j < m->nparams; j++) {
        Type *p = m->params[j];
        if (m->tparams.len && c->targs) p = subst(p, &m->tparams, c->targs);
        Arg *g = NULL;
        for (int i = 0; i < nargs; i++)
            if (c->map[i] == j) g = &args[i];
        if (!g) {
            Node *d = m->defaults[j];
            if (d) gen_expr_to(d, p);
            else op(ACONST_NULL);
            continue;
        }
        if (g->mod) {
            gen_ref_arg(g, p, m->params[j], &wb);
            continue;
        }
        gen_arg_value(g->node, p, m->params[j]);
    }
    invoke(&shifted, false);
    Type *rt = m->ret;
    if (m->tparams.len && c->targs) {
        Type *rcs = subst(rt, &m->tparams, c->targs);
        adapt_load_pub(rt, rcs);
        rt = rcs;
    }
    if (wb.len) do_writebacks(&wb, NULL);
    return rt;
}

// ---------------- lambdas ----------------

static int lambda_counter;

// A class known only by name (generated lambda classes).
static Class *new_class_stub(const char *name) {
    Class *c = find_class(name);
    if (!c) {
        c = new_class(name);
        c->loaded = true;
    }
    return c;
}

// Compiles a lambda's body for delegate type dtype. With `check`, only
// type checks it (dry) and reports the body's type.
static bool compile_lambda(Node *lam, Type *dtype, bool check, Type **body_type, Method **out) {
    Method *sm = sam_of(dtype);
    if (!sm) return false;
    if (sm->nparams != lam->params.len) return false;
    Type *sret = member_type(dtype, sm->owner, sm->ret);
    bool infer = has_placeholder(sret) || check;
    Ctx *c = xcalloc(1, sizeof(Ctx));
    Code *code = xcalloc(1, sizeof(Code));
    code->cw = ctx->code->cw;
    code->reachable = true;
    c->outer = ctx;
    c->code = code;
    c->cls = ctx->cls;
    c->decl = ctx->decl;
    c->m = ctx->m;
    c->is_lambda = true;
    c->has_this = ctx->has_this;
    c->ret = has_placeholder(sret) ? NULL : sret;
    c->jret = erasure(sm->ret);
    c->infer_ret = infer;
    for (int i = 0; i < ctx->tparams.len; i++) vpush(c->tparams, ctx->tparams.data[i]);
    captured_names(lam->body ? lam->body : lam->lhs, &c->captured);
    // captures
    StrVec used = {0};
    names_in(lam->body ? lam->body : lam->lhs, &used, false, true);
    VEC(Local *) caps = {0};
    for (int i = 0; i < used.len; i++) {
        bool is_param = false;
        for (int k = 0; k < lam->params.len; k++)
            if (!strcmp(lam->params.data[k]->name, used.data[i])) is_param = true;
        if (is_param) continue;
        Local *o = find_local(used.data[i], NULL);
        if (o && o->name[0] != '$') vpush(caps, o);
    }
    Ctx *saved = ctx;
    bool saved_dry = dry;
    ctx = c;
    if (check) dry = true;
    int saved_errors = dry_errors;
    if (c->has_this) alloc_slot(ty_object);
    for (int i = 0; i < caps.len; i++) {
        Local *o = caps.data[i];
        Local *l = xcalloc(1, sizeof(Local));
        l->name = o->name;
        l->type = o->type;
        l->boxed = o->boxed;
        l->slot = alloc_slot(o->boxed ? ty_object : o->type);
        vpush(c->locals, l);
    }
    // local functions of the enclosing bodies stay callable
    for (Ctx *x = saved; x; x = x->outer)
        for (int i = 0; i < x->localfns.len; i++) vpush(c->localfns, x->localfns.data[i]);
    TypeVec jparams = {0}, csparams = {0};
    int *pslot = xcalloc(sm->nparams + 1, sizeof(int));
    // all the JVM parameter slots first, then locals for the converted ones
    for (int i = 0; i < sm->nparams; i++) {
        Type *j = erasure(sm->params[i]);
        Type *cs = member_type(dtype, sm->owner, sm->params[i]);
        Param *p = lam->params.data[i];
        if (p->type) cs = resolve_type(p->type);
        if (has_placeholder(cs)) {
            ctx = saved;
            dry = saved_dry;
            dry_errors = saved_errors;
            return false;
        }
        vpush(jparams, j);
        vpush(csparams, cs);
        pslot[i] = alloc_slot(j);
    }
    for (int i = 0; i < sm->nparams; i++) {
        Type *j = jparams.data[i], *cs = csparams.data[i];
        Param *p = lam->params.data[i];
        int slot = pslot[i];
        bool cap = false;
        for (int k = 0; k < c->captured.len; k++)
            if (!strcmp(c->captured.data[k], p->name)) cap = true;
        if (!cap && same_type(erasure(cs), j)) {
            Local *l = xcalloc(1, sizeof(Local));
            l->name = p->name;
            l->type = cs;
            l->slot = slot;
            vpush(c->locals, l);
        } else {
            Local *l = new_var(p->name, cs);
            load_slot(j, slot);
            adapt_load_pub(j, cs);
            store_local(l);
        }
    }
    Type *bt = ty_void;
    Node *body = lam->body ? lam->body : lam->lhs;
    if (!lam->body) {
        if (c->ret && c->ret->kind == T_VOID) {
            gen_discard(body);
            op(RETURN);
        } else if (c->ret) {
            gen_expr_to(body, c->ret);
            adapt_store_pub(c->ret, c->jret);
            op_return(c->jret);
            bt = c->ret;
        } else {
            bt = gen_expr(body, NULL);
            if (bt->kind != T_VOID) op_pop(bt);
        }
    } else {
        gen_stmt(body);
        if (code->reachable) {
            if (c->ret && c->ret->kind != T_VOID && !check) type_error(lam->line, "not all code paths return a value");
            op(RETURN);
        }
        bt = c->ret ? c->ret : c->inferred ? c->inferred : ty_void;
        if (!c->ret && c->inferred) bt = c->inferred;
    }
    bool ok = dry_errors == saved_errors;
    ctx = saved;
    dry = saved_dry;
    if (check) dry_errors = saved_errors;
    if (body_type) *body_type = bt;
    if (check) {
        // the body's type must fit the delegate's return type
        if (ok && !has_placeholder(sret) && sret->kind != T_VOID) {
            if (bt->kind == T_VOID) ok = false;
            else if (!implicit_ok(bt, sret, lam->body ? NULL : lam->lhs) && bt->kind != T_ERROR && bt->kind != T_NULL) ok = false;
        }
        return ok;
    }
    // the synthetic method: static, [this] caps params
    Method *m = xcalloc(1, sizeof(Method));
    m->owner = saved->cls;
    const char *outer = saved->m ? saved->m->jname : "init";
    if (outer[0] == '<') outer = !strcmp(outer, "<init>") ? "new" : "static";
    m->jname = m->name = fmt("lambda$%s$%d", outer, saved->cls->lambdas++);
    m->is_static = true;
    TypeVec ps = {0};
    if (c->has_this) vpush(ps, class_type(saved->cls, NULL, 0));
    for (int i = 0; i < caps.len; i++) vpush(ps, caps.data[i]->boxed ? array_of(caps.data[i]->type) : caps.data[i]->type);
    int ncap = ps.len;
    for (int i = 0; i < jparams.len; i++) vpush(ps, jparams.data[i]);
    m->params = ps.data;
    m->nparams = ps.len;
    m->ret = erasure(sm->ret);
    if (!saved_dry) cw_method(saved->code->cw, 0x1009, m->jname, method_desc(m), code, NULL);
    // a class implementing the delegate interface holds the captures and
    // calls the static method
    char *lname = fmt("%s$Lambda$%d", saved->cls->name, saved->cls->lambdas - 1);
    char *cdesc = "(";
    for (int i = 0; i < ncap; i++) cdesc = fmt("%s%s", cdesc, descriptor(ps.data[i]));
    cdesc = fmt("%s)V", cdesc);
    if (!saved_dry) {
        extern Zip *out_zip;
        ClassWriter *lw = cw_new(lname, "java/lang/Object", 1 | 0x20 | 0x10 | 0x1000);
        cw_add_iface(lw, dtype->cls->name);
        for (int i = 0; i < ncap; i++) cw_field(lw, 0x12, fmt("c%d", i), descriptor(ps.data[i]), 0);
        Ctx *k = xcalloc(1, sizeof(Ctx));
        k->code = xcalloc(1, sizeof(Code));
        k->code->cw = lw;
        k->code->reachable = true;
        k->cls = saved->cls;
        Ctx *keep = ctx;
        ctx = k;
        alloc_slot(ty_object);
        load_slot(ty_object, 0);
        invoke_special("java/lang/Object", "<init>", "()V");
        for (int i = 0; i < ncap; i++) {
            int slot = alloc_slot(ps.data[i]);
            load_slot(ty_object, 0);
            load_slot(ps.data[i], slot);
            emit_u1(PUTFIELD);
            emit_u2(cp_field(lw, lname, fmt("c%d", i), descriptor(ps.data[i])));
            stack_adj(-1 - slots(ps.data[i]));
        }
        op(RETURN);
        cw_method(lw, 1, "<init>", cdesc, k->code, NULL);
        // the SAM method
        k->code = xcalloc(1, sizeof(Code));
        k->code->cw = lw;
        k->code->reachable = true;
        alloc_slot(ty_object);
        for (int i = 0; i < ncap; i++) {
            load_slot(ty_object, 0);
            emit_u1(GETFIELD);
            emit_u2(cp_field(lw, lname, fmt("c%d", i), descriptor(ps.data[i])));
            stack_adj(slots(ps.data[i]) - 1);
        }
        for (int i = 0; i < jparams.len; i++) {
            int slot = alloc_slot(jparams.data[i]);
            load_slot(jparams.data[i], slot);
        }
        invoke_static(saved->cls->name, m->jname, method_desc(m));
        op_return(m->ret);
        cw_method(lw, 1, sm->jname, method_desc(sm), k->code, NULL);
        size_t len;
        uint8_t *data = cw_finish(lw, &len);
        zip_add(out_zip, fmt("%s.class", lname), data, len);
        ctx = keep;
    }
    op_class(NEW, class_type(new_class_stub(lname), NULL, 0));
    op(DUP);
    if (c->has_this) load_slot(ty_object, 0);
    for (int i = 0; i < caps.len; i++) {
        Local *o = caps.data[i];
        load_slot(o->boxed ? array_of(o->type) : o->type, o->slot);
    }
    invoke_special(lname, "<init>", cdesc);
    if (out) *out = m;
    (void)lambda_counter;
    return ok;
}

bool lambda_fits(Node *lam, Type *dtype, Type **ret_out) {
    if (!is_functional(dtype)) return false;
    Type *bt = NULL;
    bool ok = compile_lambda(lam, dtype, true, &bt, NULL);
    if (ret_out) *ret_out = bt;
    return ok;
}

Type *gen_lambda(Node *e, Type *dtype) {
    if (!is_functional(dtype)) {
        type_error(e->line, "cannot convert lambda expression to type '%s'", type_name(dtype));
        return ty_error;
    }
    Method *sm = sam_of(dtype);
    if (sm->nparams != e->params.len) {
        type_error(e->line, "delegate '%s' does not take %d arguments", type_name(dtype), e->params.len);
        return ty_error;
    }
    if (dry) {
        // the value only: no body
        op(ACONST_NULL);
        return dtype;
    }
    compile_lambda(e, dtype, false, NULL, NULL);
    return dtype;
}

// A method group (or local function) converted to a delegate: a lambda
// that calls it.
// (p0, p1) => group(p0, p1): how a method group becomes a delegate
static Node *group_lambda(Node *e, int nparams) {
    Node *lam = xcalloc(1, sizeof(Node));
    lam->kind = E_LAMBDA;
    lam->line = e->line;
    Node *call = xcalloc(1, sizeof(Node));
    call->kind = E_CALL;
    call->line = e->line;
    call->lhs = e;
    for (int i = 0; i < nparams; i++) {
        Param *p = xcalloc(1, sizeof(Param));
        p->name = fmt("$p%d", i);
        vpush(lam->params, p);
        Node *a = xcalloc(1, sizeof(Node));
        a->kind = E_NAME;
        a->line = e->line;
        a->name = p->name;
        vpush(call->args, a);
    }
    lam->lhs = call;
    return lam;
}

Type *gen_group_to_delegate(Node *e, Type *dtype) {
    Method *sm = sam_of(dtype);
    if (!sm) {
        type_error(e->line, "cannot convert method group to '%s'", type_name(dtype));
        return ty_error;
    }
    return gen_lambda(group_lambda(e, sm->nparams), dtype);
    Node *lam = xcalloc(1, sizeof(Node));
    lam->kind = E_LAMBDA;
    lam->line = e->line;
    Node *call = xcalloc(1, sizeof(Node));
    call->kind = E_CALL;
    call->line = e->line;
    call->lhs = e;
    for (int i = 0; i < sm->nparams; i++) {
        Param *p = xcalloc(1, sizeof(Param));
        p->name = fmt("$p%d", i);
        vpush(lam->params, p);
        Node *a = xcalloc(1, sizeof(Node));
        a->kind = E_NAME;
        a->line = e->line;
        a->name = p->name;
        vpush(call->args, a);
    }
    lam->lhs = call;
    return gen_lambda(lam, dtype);
}

// ---------------- calls ----------------


static Type **explicit_targs(SynVec *v, int *n) {
    *n = v->len;
    if (!v->len) return NULL;
    Type **r = xcalloc(v->len + 1, sizeof(Type *));
    for (int i = 0; i < v->len; i++) r[i] = resolve_type(v->data[i]);
    return r;
}


static Type *gen_call_target(Node *call, Target *tg, Type **targs, int nt, const char *name) {
    int n = call->args.len;
    Arg *args = xcalloc(n + 2, sizeof(Arg));
    Arg *a = args;
    if (tg->ext) {
        args[0].on_stack = true;
        args[0].type = tg->recv;
        a = args + 1;
    }
    analyze_args(&call->args, a);
    int total = n + (tg->ext ? 1 : 0);
    Type *recv = tg->ext ? NULL : tg->recv;
    // instance methods need a receiver; static ones must not have one
    MethodVec ok = {0};
    for (int i = 0; i < tg->group.len; i++) {
        Method *m = tg->group.data[i];
        if (tg->ext && !m->is_static) continue;
        if (tg->mode == 0 && !m->is_static && !tg->ext) continue;
        vpush(ok, m);
    }
    if (!ok.len) ok = tg->group;
    Cand *c = pick(&ok, recv, args, total, targs, nt, call->line, name, true);
    if (!c) {
        if (tg->mode == 2 && !tg->ext) op_pop(tg->recv);
        return ty_error;
    }
    Method *m = c->m;
    if (!tg->ext) {
        if (m->is_static && (tg->mode == 2 || tg->mode == 3)) {
            // e.g. a static method through an instance: drop the receiver
            op_pop(tg->recv);
        } else if (!m->is_static && tg->mode == 1) {
            if (!ctx->has_this) {
                type_error(call->line, "an object reference is required for the non-static method '%s'", name);
                return ty_error;
            }
            // the receiver goes under the arguments: emit it now
            load_slot(ty_object, 0);
        } else if (!m->is_static && tg->mode == 0) {
            type_error(call->line, "an object reference is required for the non-static method '%s'", name);
            return ty_error;
        }
    }
    return emit_call(c, recv, args, total, call->line, tg->mode == 3, recv);
}

Type *gen_call(Node *e, Type *expected) {
    (void)expected;
    Node *fn = e->lhs;
    if (fn->kind == E_MEMBER && fn->flag) {
        // a?.M(): handled as a conditional access over the call
        extern Type *gen_conditional_call(Node *e);
        return gen_conditional_call(e);
    }
    Target tg = {0};
    int nt;
    Type **targs = explicit_targs(&fn->targs, &nt);
    if (fn->kind == E_NAME) {
        Ctx *def;
        Method *lf = find_local(fn->name, NULL) ? NULL : find_local_function(fn->name, &def);
        if (lf) return gen_localfn_call(e, lf, def, targs, nt);
    }
    Type *vt = call_target_expr(fn, &tg);
    if (vt) {
        // a delegate value on the stack
        if (vt->kind == T_ERROR) return ty_error;
        return gen_invoke_delegate(vt, &e->args, e->line);
    }
    if (!tg.group.len) return ty_error;
    const char *name = fn->kind == E_NAME || fn->kind == E_MEMBER ? fn->name : "?";
    return gen_call_target(e, &tg, targs, nt, name);
}

// ---------------- object creation ----------------

static void collection_add(Type *t, NodeVec *args, int line) {
    // collection on the stack (dup'ed by the caller)
    MethodVec v = {0};
    collect_methods(t, "Add", false, true, &v);
    if (!v.len) {
        type_error(line, "'%s' has no Add method for a collection initializer", type_name(t));
        return;
    }
    Node call = {0};
    call.kind = E_CALL;
    call.line = line;
    call.args = *args;
    Target tg = {0};
    tg.group = v;
    tg.recv = t;
    tg.mode = 2;
    Type *r = gen_call_target(&call, &tg, NULL, 0, "Add");
    op_pop(r);
}

void gen_object_init(Type *t, Node *init) {
    for (int i = 0; i < init->args.len; i++) {
        Node *x = init->args.data[i];
        if (x->kind == E_INITOBJ && x->name) {
            op(DUP);
            // obj.Name = value, through a temporary name
            Local *tmp = temp_local(t);
            store_slot(t, tmp->slot);
            Local *alias = add_local("$obj", t);
            alias->slot = tmp->slot;
            Node base = {0};
            base.kind = E_NAME;
            base.name = "$obj";
            base.line = x->line;
            Node mem = {0};
            mem.kind = E_MEMBER;
            mem.line = x->line;
            mem.lhs = &base;
            mem.name = x->name;
            if (x->rhs->kind == E_ARRAYLIT) {
                // Items = { a, b }: add to the existing collection
                Type *mt = gen_expr(&mem, NULL);
                if (mt->kind == T_ARRAY) {
                    op_pop(mt);
                    Node as = {0};
                    as.kind = E_ASSIGN;
                    as.line = x->line;
                    as.lhs = &mem;
                    as.rhs = x->rhs;
                    gen_discard(&as);
                } else {
                    gen_object_init(mt, x->rhs);
                    op_pop(mt);
                }
                continue;
            }
            Node as = {0};
            as.kind = E_ASSIGN;
            as.line = x->line;
            as.lhs = &mem;
            as.rhs = x->rhs;
            gen_discard(&as);
            continue;
        }
        if (x->kind == E_INITOBJ && x->lhs) {
            // [key] = value
            op(DUP);
            Local *tmp = temp_local(t);
            store_slot(t, tmp->slot);
            Local *alias = add_local("$obj", t);
            alias->slot = tmp->slot;
            Node base = {0};
            base.kind = E_NAME;
            base.name = "$obj";
            Node idx = {0};
            idx.kind = E_INDEX;
            idx.line = x->line;
            idx.lhs = &base;
            vpush(idx.args, x->lhs);
            Node as = {0};
            as.kind = E_ASSIGN;
            as.line = x->line;
            as.lhs = &idx;
            as.rhs = x->rhs;
            gen_discard(&as);
            continue;
        }
        op(DUP);
        if (x->kind == E_ARRAYLIT) collection_add(t, &x->args, x->line);
        else {
            NodeVec one = {0};
            vpush(one, x);
            collection_add(t, &one, x->line);
        }
    }
}

Type *gen_new_object(Type *t, NodeVec *args, Node *init, int line) {
    if (t->kind == T_ERROR) return t;
    if (is_prim(t) || t->kind == T_ENUM) {
        default_value(t);
        return t;
    }
    if (t->kind == T_TVAR) {
        type_error(line, "cannot create an instance of the type parameter '%s'", t->tvname);
        return ty_error;
    }
    if (t->kind != T_CLASS) {
        type_error(line, "cannot create an instance of '%s'", type_name(t));
        return ty_error;
    }
    if (is_delegate(t) && args->len == 1) return gen_expr(args->data[0], t);
    if (is_string(t)) {
        Class *h = jvm_class("System/StringExt");
        MethodVec v = {0};
        collect_methods(class_type(h, NULL, 0), "New", true, false, &v);
        Node call = {0};
        call.kind = E_CALL;
        call.line = line;
        call.args = *args;
        Target tg = {0};
        tg.group = v;
        tg.recv = class_type(h, NULL, 0);
        return gen_call_target(&call, &tg, NULL, 0, "string") , ty_string;
    }
    Class *c = t->cls;
    load_members(c);
    if (c->flags & (C_INTERFACE | C_ABSTRACT)) {
        type_error(line, "cannot create an instance of the abstract type or interface '%s'", type_name(t));
        return ty_error;
    }
    MethodVec ctors = {0};
    for (int i = 0; i < c->methods.len; i++)
        if (c->methods.data[i]->is_ctor) vpush(ctors, c->methods.data[i]);
    if (!ctors.len) {
        type_error(line, "'%s' has no constructors", type_name(t));
        return ty_error;
    }
    int n = args->len;
    Arg *a = xcalloc(n + 1, sizeof(Arg));
    analyze_args(args, a);
    Cand *cd = pick(&ctors, t, a, n, NULL, 0, line, c->csname, true);
    // generic class without type arguments: infer from the constructor? (no)
    op_class(NEW, t);
    op(DUP);
    if (cd) emit_call(cd, t, a, n, line, false, t);
    else stack_adj(-1);
    if (init) gen_object_init(t, init);
    return t;
}

void gen_array_literal(Node *init, Type *arr) {
    if (arr->kind != T_ARRAY) {
        type_error(init->line, "an array initializer needs an array type");
        return;
    }
    Type *et = arr->elem;
    push_int(init->args.len);
    op_newarray(et);
    for (int i = 0; i < init->args.len; i++) {
        op(DUP);
        push_int(i);
        Node *x = init->args.data[i];
        if (x->kind == E_ARRAYLIT && et->kind == T_ARRAY) gen_array_literal(x, et);
        else gen_expr_to(x, et);
        op_astore(et);
    }
}

// ---------------- conditional calls ----------------

Type *gen_conditional_call(Node *e) {
    Node *fn = e->lhs;
    Type *t = gen_expr(fn->lhs, NULL);
    Label *isnull = new_label(), *end = new_label();
    op(DUP);
    jump(IFNULL, isnull);
    Local *tmp = temp_local(t);
    store_slot(t, tmp->slot);
    Local *alias = add_local("$cond", t);
    alias->slot = tmp->slot;
    Node base = {0};
    base.kind = E_NAME;
    base.name = "$cond";
    base.line = e->line;
    Node f2 = *fn;
    f2.flag = false;
    f2.lhs = &base;
    Node c2 = *e;
    c2.lhs = &f2;
    c2.ty = NULL;
    Type *rt = gen_call(&c2, NULL);
    if (rt->kind == T_VOID) {
        jump(GOTO, end);
        place(isnull);
        op(POP);
        place(end);
        return ty_void;
    }
    if (is_prim(rt) || rt->kind == T_ENUM) {
        coerce(rt, box_type(rt), NULL, e->line);
        rt = box_type(rt);
    }
    jump(GOTO, end);
    place(isnull);
    place(end);
    return rt;
}

// base(...)/this(...) in a constructor: the uninitialized this is on the stack
Type *gen_ctor_call(Node *call, Target *tg) {
    return gen_call_target(call, tg, NULL, 0, "constructor");
}

// ---------------- multicast delegates ----------------

// d += f and d -= f: a class per delegate type that holds two delegates and
// calls both (System/Multicast does the list work).
static const char *multicast_class(Type *dt) {
    static Class *done[256];
    static int ndone;
    char *name = fmt("$Multi$%s", dt->cls->name);
    for (char *p = name; *p; p++)
        if (*p == '/') *p = '_';
    if (dry) return name;
    for (int i = 0; i < ndone; i++)
        if (done[i] == dt->cls) return name;
    if (ndone < 256) done[ndone++] = dt->cls;
    Method *sm = dt->cls->invoke ? dt->cls->invoke : sam_method(dt->cls);
    extern Zip *out_zip;
    ClassWriter *w = cw_new(name, "System/Multicast", 1 | 0x20 | 0x10 | 0x1000);
    cw_add_iface(w, dt->cls->name);
    Ctx *k = xcalloc(1, sizeof(Ctx));
    k->cls = ctx->cls;
    Ctx *keep = ctx;
    ctx = k;
    const char *oo = "(Ljava/lang/Object;Ljava/lang/Object;)";
    // constructor
    k->code = xcalloc(1, sizeof(Code));
    k->code->cw = w;
    k->code->reachable = true;
    alloc_slot(ty_object);
    alloc_slot(ty_object);
    alloc_slot(ty_object);
    load_slot(ty_object, 0);
    load_slot(ty_object, 1);
    load_slot(ty_object, 2);
    invoke_special("System/Multicast", "<init>", fmt("%sV", oo));
    op(RETURN);
    cw_method(w, 1, "<init>", fmt("%sV", oo), k->code, NULL);
    // make(a, b)
    k->code = xcalloc(1, sizeof(Code));
    k->code->cw = w;
    k->code->reachable = true;
    alloc_slot(ty_object);
    alloc_slot(ty_object);
    alloc_slot(ty_object);
    Type *self = class_type(new_class_stub(name), NULL, 0);
    op_class(NEW, self);
    op(DUP);
    load_slot(ty_object, 1);
    load_slot(ty_object, 2);
    invoke_special(name, "<init>", fmt("%sV", oo));
    op(ARETURN);
    cw_method(w, 1, "make", fmt("%sLSystem/Multicast;", oo), k->code, NULL);
    // the delegate's method: a(...), then b(...)
    k->code = xcalloc(1, sizeof(Code));
    k->code->cw = w;
    k->code->reachable = true;
    alloc_slot(ty_object);
    int *pslots = xcalloc(sm->nparams + 1, sizeof(int));
    Type **pt = xcalloc(sm->nparams + 1, sizeof(Type *));
    for (int i = 0; i < sm->nparams; i++) {
        pt[i] = erasure(sm->params[i]);
        pslots[i] = alloc_slot(pt[i]);
    }
    Type *ret = erasure(sm->ret);
    const char *fields[2] = {"a", "b"};
    for (int f = 0; f < 2; f++) {
        load_slot(ty_object, 0);
        emit_u1(GETFIELD);
        emit_u2(cp_field(w, "System/Multicast", fields[f], "Ljava/lang/Object;"));
        op_class(CHECKCAST, class_type(dt->cls, NULL, 0));
        for (int i = 0; i < sm->nparams; i++) load_slot(pt[i], pslots[i]);
        invoke(sm, false);
        if (f == 0 && ret->kind != T_VOID) op_pop(ret);
    }
    op_return(ret);
    cw_method(w, 1, sm->jname, method_desc(sm), k->code, NULL);
    size_t len;
    uint8_t *data = cw_finish(w, &len);
    zip_add(out_zip, fmt("%s.class", name), data, len);
    ctx = keep;
    return name;
}

// stack: current value, the delegate to add or remove -> the new value
void gen_delegate_combine(Type *dt, bool remove) {
    const char *name = multicast_class(dt);
    op_class(NEW, class_type(new_class_stub(name), NULL, 0));
    op(DUP);
    op(ACONST_NULL);
    op(ACONST_NULL);
    invoke_special(name, "<init>", "(Ljava/lang/Object;Ljava/lang/Object;)V");
    invoke_static("System/Multicast", remove ? "Remove" : "Combine",
                  "(Ljava/lang/Object;Ljava/lang/Object;LSystem/Multicast;)Ljava/lang/Object;");
    op_class(CHECKCAST, dt);
}
