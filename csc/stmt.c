// Statements, method bodies and class output.
#include <stdlib.h>
#include <string.h>
#include "gen.h"

Zip *out_zip;

static Jump *innermost(bool for_continue) {
    for (int i = ctx->jumps.len - 1; i >= 0; i--) {
        if (for_continue && ctx->jumps.data[i].is_switch) continue;
        return &ctx->jumps.data[i];
    }
    return NULL;
}

// Inlines the finally blocks between here and `depth`.
static void run_finallies(int depth) {
    int saved = ctx->finallies.len;
    for (int i = saved - 1; i >= depth; i--) {
        Node *f = ctx->finallies.data[i];
        ctx->finallies.len = i; // a finally does not run itself again
        gen_stmt(f);
    }
    ctx->finallies.len = saved;
}

static bool contains_yield(Node *n) {
    if (!n) return false;
    if (n->kind == S_YIELD || n->kind == S_YIELDBREAK) return true;
    if (n->kind == E_LAMBDA || n->kind == S_LOCALFN) return false;
    if (contains_yield(n->lhs) || contains_yield(n->rhs) || contains_yield(n->body) || contains_yield(n->els) ||
        contains_yield(n->init) || contains_yield(n->cond))
        return true;
    for (int i = 0; i < n->args.len; i++)
        if (contains_yield(n->args.data[i])) return true;
    for (int i = 0; i < n->list2.len; i++)
        if (contains_yield(n->list2.data[i])) return true;
    return false;
}

static void gen_return_value(void) {
    // the value (of ctx->ret) is on the stack
    Type *jr = ctx->jret ? ctx->jret : ctx->ret;
    adapt_store_pub(ctx->ret, jr);
    if (ctx->finallies.len) {
        Local *tmp = temp_local(jr);
        store_slot(jr, tmp->slot);
        run_finallies(0);
        load_slot(jr, tmp->slot);
    }
    op_return(jr);
}

// the end of an iterator: the collected list, or its Iterator for IEnumerator methods
static void iterator_return(void) {
    load_local(ctx->yield_list);
    Type *r = ctx->m ? erasure(ctx->m->ret) : NULL;
    if (r && r->kind == T_CLASS && !strcmp(r->cls->name, "java/util/Iterator"))
        invoke_virtual("System/Collections/Generic/List", "iterator", "()Ljava/util/Iterator;");
    op(ARETURN);
}

static void gen_return(Node *s) {
    if (ctx->iterator) {
        if (s->lhs) type_error(s->line, "cannot return a value from an iterator; use yield return");
        run_finallies(0);
        iterator_return();
        return;
    }
    if (ctx->infer_ret && !ctx->ret) {
        // a lambda whose return type is inferred
        Type *t = s->lhs ? gen_expr(s->lhs, NULL) : ty_void;
        if (t->kind != T_VOID) op_pop(t);
        if (!ctx->inferred || ctx->inferred->kind == T_NULL) ctx->inferred = t;
        else if (t->kind != T_NULL && !implicit_ok(t, ctx->inferred, s->lhs) && implicit_ok(ctx->inferred, t, NULL))
            ctx->inferred = t;
        op(RETURN);
        return;
    }
    if (!s->lhs) {
        if (ctx->ret && ctx->ret->kind != T_VOID) type_error(s->line, "an object of a type convertible to '%s' is required", type_name(ctx->ret));
        run_finallies(0);
        op(RETURN);
        return;
    }
    if (!ctx->ret || ctx->ret->kind == T_VOID) {
        type_error(s->line, "since the method returns void, a return keyword must not be followed by an expression");
        gen_discard(s->lhs);
        op(RETURN);
        return;
    }
    if (s->lhs->kind == E_ARRAYLIT && ctx->ret->kind == T_ARRAY) gen_array_literal(s->lhs, ctx->ret);
    else gen_expr_to(s->lhs, ctx->ret);
    gen_return_value();
}

// ---- local variables ----

static void gen_var(Node *s) {
    for (int i = 0; i < s->args.len; i++) {
        Node *v = s->args.data[i];
        Type *t;
        if (s->type->is_var) {
            if (!v->rhs) {
                type_error(v->line, "implicitly-typed variables must be initialized");
                t = ty_error;
            } else {
                t = type_of(v->rhs, NULL);
                if (t->kind == T_NULL) {
                    type_error(v->line, "cannot assign <null> to an implicitly-typed variable");
                    t = ty_object;
                }
                if (t->kind == T_VOID) {
                    type_error(v->line, "cannot assign void to an implicitly-typed variable");
                    t = ty_error;
                }
                if (t->kind == T_GROUP || t->kind == T_LAMBDA) {
                    // var f = (int x) => ...: the natural delegate type
                    if (t->kind == T_LAMBDA) {
                        Local *l;
                        Type *lt = gen_expr(v->rhs, NULL);
                        l = new_var(v->name, lt);
                        store_local(l);
                        continue;
                    }
                    type_error(v->line, "cannot assign a method group to an implicitly-typed variable");
                    t = ty_error;
                }
            }
        } else t = resolve_type(s->type);
        if (find_local(v->name, NULL) && find_local(v->name, NULL)->depth >= 0 && !s->flag) {
            // C# forbids shadowing a local in an enclosing scope
            Local *o = find_local(v->name, NULL);
            if (o->depth == ctx->depth && o->name[0] != '$') type_error(v->line, "a local variable named '%s' is already defined in this scope", v->name);
        }
        if (s->flag && v->rhs) {
            // const: a local whose value is constant
            Local *l = new_var(v->name, t);
            gen_expr_to(v->rhs, t);
            store_local(l);
            l->is_const = true;
            continue;
        }
        if (!v->rhs) {
            Local *l = new_var(v->name, t);
            if (is_struct(t)) {
                default_value(t);
                store_local(l);
            }
            continue;
        }
        // the initializer is evaluated before the variable is in scope
        if (v->rhs->kind == E_ARRAYLIT && t->kind == T_ARRAY) gen_array_literal(v->rhs, t);
        else gen_expr_to(v->rhs, t);
        Local *l = new_var(v->name, t);
        if (l->boxed && !is_wide(t)) {
            // value; cell -> store
            store_local(l);
        } else store_local(l);
    }
}

// ---- foreach ----

Type *element_type(Type *t) {
    if (t->kind == T_ARRAY) return t->elem;
    if (is_string(t)) return ty_char;
    Type *v = super_view(t, jvm_class("java/lang/Iterable"));
    if (v && v->nargs == 1) return v->args[0];
    if (v) return ty_object;
    return NULL;
}

static void push_loop(Label *brk, Label *cont, bool is_switch) {
    Jump j = {brk, cont, ctx->finallies.len, is_switch};
    vpush(ctx->jumps, j);
}

static void gen_foreach(Node *s) {
    push_scope();
    Type *t = gen_expr(s->lhs, NULL);
    Label *head = new_label(), *brk = new_label(), *cont = new_label();
    Type *vt = NULL;
    Type *et = t->kind == T_ERROR ? ty_error : element_type(t);
    if (!et) {
        type_error(s->line, "foreach statement cannot operate on variables of type '%s'", type_name(t));
        op_pop(t);
        pop_scope();
        return;
    }
    if (t->kind == T_ARRAY && t->rank > 1) {
        // all the elements of T[,], row by row
        push_int(t->rank);
        invoke_static("System/ArrayExt", "MdFlatten", "(Ljava/lang/Object;I)Ljava/lang/Object;");
        t = array_of(md_base(t));
        checkcast(t);
        et = t->elem;
    }
    vt = s->type->is_var ? et : resolve_type(s->type);
    if (t->kind == T_ARRAY || is_string(t)) {
        Local *arr = temp_local(t);
        store_slot(t, arr->slot);
        Local *idx = temp_local(ty_int);
        op(ICONST_0);
        store_slot(ty_int, idx->slot);
        place(head);
        load_slot(ty_int, idx->slot);
        load_slot(t, arr->slot);
        if (t->kind == T_ARRAY) op(ARRAYLENGTH);
        else invoke_virtual("java/lang/String", "length", "()I");
        jump(IF_ICMPGE, brk);
        push_scope();
        load_slot(t, arr->slot);
        load_slot(ty_int, idx->slot);
        if (t->kind == T_ARRAY) op_aload(et);
        else invoke_virtual("java/lang/String", "charAt", "(I)C");
        explicit_convert(et, vt, s->line);
        Local *v = new_var(s->name, vt);
        store_local(v);
        push_loop(brk, cont, false);
        gen_stmt(s->body);
        ctx->jumps.len--;
        pop_scope();
        place(cont);
        emit_u1(IINC);
        emit_u1(idx->slot);
        emit_u1(1);
        jump(GOTO, head);
        place(brk);
        pop_scope();
        return;
    }
    coerce(t, class_type(jvm_class("java/lang/Iterable"), NULL, 0), NULL, s->line);
    invoke_iface("java/lang/Iterable", "iterator", "()Ljava/util/Iterator;");
    Type *itt = class_type(jvm_class("java/util/Iterator"), NULL, 0);
    Local *it = temp_local(itt);
    store_slot(itt, it->slot);
    place(head);
    load_slot(itt, it->slot);
    invoke_iface("java/util/Iterator", "hasNext", "()Z");
    jump(IFEQ, brk);
    push_scope();
    load_slot(itt, it->slot);
    invoke_iface("java/util/Iterator", "next", "()Ljava/lang/Object;");
    adapt_load_pub(ty_object, et);
    explicit_convert(et, vt, s->line);
    Local *v = new_var(s->name, vt);
    store_local(v);
    push_loop(brk, cont, false);
    gen_stmt(s->body);
    ctx->jumps.len--;
    pop_scope();
    place(cont);
    jump(GOTO, head);
    place(brk);
    pop_scope();
}

// ---- switch ----

typedef struct {
    Label **bodies;
    int nsec;
    Node *sw;
    Label *deflt;
} SwitchInfo;

static void gen_switch(Node *s) {
    push_scope();
    Type *t = gen_expr(s->lhs, NULL);
    Local *v = temp_local(t);
    store_slot(t, v->slot);
    Label *brk = new_label();
    int n = s->args.len;
    Label **bodies = xcalloc(n + 1, sizeof(Label *));
    Label *deflt = NULL;
    for (int i = 0; i < n; i++) bodies[i] = new_label();
    for (int i = 0; i < n; i++) {
        Node *sec = s->args.data[i];
        for (int k = 0; k < sec->list2.len; k++) {
            Node *lab = sec->list2.data[k];
            if (lab->kind == P_ANY && lab->flag) {
                deflt = bodies[i];
                continue;
            }
            Label *next = new_label();
            gen_pattern(lab->lhs, t, v, next);
            if (lab->cond) gen_cond(lab->cond, next, false);
            jump(GOTO, bodies[i]);
            place(next);
        }
    }
    jump(GOTO, deflt ? deflt : brk);
    SwitchInfo *si = xcalloc(1, sizeof(SwitchInfo));
    si->bodies = bodies;
    si->nsec = n;
    si->sw = s;
    si->deflt = deflt;
    void *saved_sw = ctx->sw;
    ctx->sw = si;
    push_loop(brk, NULL, true);
    for (int i = 0; i < n; i++) {
        Node *sec = s->args.data[i];
        place(bodies[i]);
        push_scope();
        gen_block_stmts(&sec->args);
        pop_scope();
        if (ctx->code->reachable) {
            if (i + 1 < n) type_error(sec->line, "control cannot fall through from one case label to another");
            jump(GOTO, brk);
        }
    }
    ctx->jumps.len--;
    ctx->sw = saved_sw;
    place(brk);
    pop_scope();
}

static void gen_goto(Node *s) {
    SwitchInfo *si = ctx->sw;
    if (!si) {
        if (s->name) type_error(s->line, "goto is not supported");
        else type_error(s->line, "goto case outside a switch");
        return;
    }
    Jump *j = NULL;
    for (int i = ctx->jumps.len - 1; i >= 0; i--)
        if (ctx->jumps.data[i].is_switch) {
            j = &ctx->jumps.data[i];
            break;
        }
    if (j) run_finallies(j->finally_depth);
    if (s->flag) {
        if (!si->deflt) type_error(s->line, "no default label");
        else jump(GOTO, si->deflt);
        return;
    }
    Node want;
    if (!s->lhs || !is_constant(s->lhs, &want)) {
        type_error(s->line, "goto case needs a constant");
        return;
    }
    for (int i = 0; i < si->nsec; i++) {
        Node *sec = si->sw->args.data[i];
        for (int k = 0; k < sec->list2.len; k++) {
            Node *lab = sec->list2.data[k];
            if (lab->kind == P_ANY || !lab->lhs || lab->lhs->kind != P_CONST) continue;
            Node c;
            if (!is_constant(lab->lhs->lhs, &c)) continue;
            bool same = c.kind == E_STRING ? want.kind == E_STRING && !strcmp(c.str, want.str) : c.ival == want.ival;
            if (same) {
                jump(GOTO, si->bodies[i]);
                return;
            }
        }
    }
    type_error(s->line, "no such case label");
}

// ---- try ----

static Type *throwable(void) {
    return class_type(jvm_class("java/lang/Throwable"), NULL, 0);
}

static void add_handler(int start, int end, int handler, const char *type) {
    if (dry || start >= end) return;
    Code *c = ctx->code;
    if (c->nex == c->exap) {
        c->exap = c->exap ? c->exap * 2 : 8;
        c->ex = xrealloc(c->ex, c->exap * sizeof *c->ex);
    }
    c->ex[c->nex].start = start;
    c->ex[c->nex].end = end;
    c->ex[c->nex].handler = handler;
    c->ex[c->nex].type = type ? cp_class(c->cw, type) : 0;
    c->nex++;
}

static Local *cur_exception;

static void gen_try(Node *s) {
    Code *c = ctx->code;
    Label *after = new_label();
    int ranges[64][2];
    int nranges = 0;
    if (s->els) vpush(ctx->finallies, s->els);
    int start = c->len;
    gen_stmt(s->body);
    int end = c->len;
    ranges[nranges][0] = start;
    ranges[nranges][1] = end;
    nranges++;
    if (s->els) ctx->finallies.len--;
    if (c->reachable) {
        if (s->els) gen_stmt(s->els);
        jump(GOTO, after);
    }
    for (int i = 0; i < s->list2.len; i++) {
        Node *k = s->list2.data[i];
        Type *et = k->type ? resolve_type(k->type) : throwable();
        if (et->kind != T_CLASS || !is_subclass(et->cls, throwable()->cls)) {
            if (et->kind != T_ERROR) type_error(k->line, "the type caught must be an exception");
            et = throwable();
        }
        int handler = c->len;
        add_handler(start, end, handler, et->cls->name);
        c->reachable = true;
        c->stack = 1;
        if (c->stack > c->max_stack) c->max_stack = 1;
        push_scope();
        if (s->els) vpush(ctx->finallies, s->els);
        int hstart = c->len;
        Local *ex;
        if (k->name) ex = new_var(k->name, et);
        else ex = temp_local(et);
        store_local(ex);
        if (k->cond) {
            Label *ok = new_label();
            gen_cond(k->cond, ok, true);
            load_local(ex);
            op(ATHROW);
            place(ok);
        }
        Local *saved = cur_exception;
        cur_exception = ex;
        gen_stmt(k->body);
        cur_exception = saved;
        int hend = c->len;
        if (nranges < 64) {
            ranges[nranges][0] = hstart;
            ranges[nranges][1] = hend;
            nranges++;
        }
        if (s->els) ctx->finallies.len--;
        pop_scope();
        if (c->reachable) {
            if (s->els) gen_stmt(s->els);
            jump(GOTO, after);
        }
    }
    if (s->els) {
        int handler = c->len;
        for (int i = 0; i < nranges; i++) add_handler(ranges[i][0], ranges[i][1], handler, NULL);
        c->reachable = true;
        c->stack = 1;
        if (c->max_stack < 1) c->max_stack = 1;
        Local *ex = temp_local(throwable());
        store_slot(throwable(), ex->slot);
        gen_stmt(s->els);
        if (c->reachable) {
            load_slot(throwable(), ex->slot);
            op(ATHROW);
        }
    }
    place(after);
}

// using (x) body: try { body } finally { x?.Dispose(); }
static void gen_using(Node *s, NodeVec *rest) {
    push_scope();
    Local *res;
    Type *t;
    if (s->init) {
        gen_stmt(s->init);
        Node *v = s->init->args.data[s->init->args.len - 1];
        res = find_local(v->name, NULL);
        t = res->type;
    } else {
        t = gen_expr(s->lhs, NULL);
        res = new_var("$using", t);
        store_local(res);
    }
    // the finally block, as a statement: if (res != null) res.Dispose();
    Node *nm = xcalloc(1, sizeof(Node));
    nm->kind = E_NAME;
    nm->name = res->name;
    nm->line = s->line;
    Node *mem = xcalloc(1, sizeof(Node));
    mem->kind = E_MEMBER;
    mem->lhs = nm;
    mem->line = s->line;
    MethodVec v = {0};
    collect_methods(t, "Dispose", false, true, &v);
    mem->name = v.len ? "Dispose" : "Close";
    Node *call = xcalloc(1, sizeof(Node));
    call->kind = E_CALL;
    call->lhs = mem;
    call->line = s->line;
    Node *st = xcalloc(1, sizeof(Node));
    st->kind = S_EXPR;
    st->lhs = call;
    Node *nn = xcalloc(1, sizeof(Node));
    nn->kind = E_NULL;
    Node *cmp = xcalloc(1, sizeof(Node));
    cmp->kind = E_BINARY;
    cmp->op = OP_NE;
    cmp->lhs = nm;
    cmp->rhs = nn;
    Node *iff = xcalloc(1, sizeof(Node));
    iff->kind = S_IF;
    iff->cond = cmp;
    iff->body = st;
    Node *tr = xcalloc(1, sizeof(Node));
    tr->kind = S_TRY;
    tr->line = s->line;
    if (rest) {
        Node *b = xcalloc(1, sizeof(Node));
        b->kind = S_BLOCK;
        b->args = *rest;
        tr->body = b;
    } else tr->body = s->body;
    tr->els = iff;
    gen_try(tr);
    pop_scope();
}

void gen_block_stmts(NodeVec *v) {
    int nfn = ctx->localfns.len;
    for (int i = 0; i < v->len; i++)
        if (v->data[i]->kind == S_LOCALFN) vpush(ctx->localfns, v->data[i]);
    for (int i = 0; i < v->len; i++) {
        Node *s = v->data[i];
        if (s->kind == S_USING && s->flag) {
            NodeVec rest = {0};
            for (int k = i + 1; k < v->len; k++) vpush(rest, v->data[k]);
            gen_using(s, &rest);
            break;
        }
        gen_stmt(s);
    }
    // local functions never called are still compiled
    for (int i = nfn; i < ctx->localfns.len; i++) compile_local_function(ctx->localfns.data[i]);
    ctx->localfns.len = nfn;
}

void gen_stmt(Node *s) {
    if (!s) return;
    if (!ctx->code->reachable && s->kind != S_BLOCK && s->kind != S_LOCALFN && s->kind != S_EMPTY) {
        // unreachable code: still type checked, not emitted
        Code tmp = {0};
        tmp.cw = ctx->code->cw;
        tmp.reachable = true;
        tmp.max_locals = ctx->code->max_locals;
        Code *saved = ctx->code;
        ctx->code = &tmp;
        bool sd = dry;
        dry = true;
        int saved_errors = dry_errors;
        gen_stmt(s);
        dry_errors = saved_errors;
        dry = sd;
        saved->max_locals = tmp.max_locals > saved->max_locals ? tmp.max_locals : saved->max_locals;
        ctx->code = saved;
        return;
    }
    line_number(s->line);
    switch (s->kind) {
    case S_BLOCK:
        push_scope();
        gen_block_stmts(&s->args);
        pop_scope();
        return;
    case S_EMPTY: return;
    case S_EXPR:
        gen_discard(s->lhs);
        return;
    case S_VAR: gen_var(s); return;
    case S_IF: {
        Label *els = new_label(), *end = new_label();
        gen_cond(s->cond, els, false);
        push_scope();
        gen_stmt(s->body);
        pop_scope();
        if (s->els) {
            jump(GOTO, end);
            place(els);
            push_scope();
            gen_stmt(s->els);
            pop_scope();
            place(end);
        } else place(els);
        return;
    }
    case S_WHILE: {
        Label *head = new_label(), *brk = new_label();
        place(head);
        if (!(s->cond->kind == E_BOOL && s->cond->ival)) gen_cond(s->cond, brk, false);
        push_loop(brk, head, false);
        push_scope();
        gen_stmt(s->body);
        pop_scope();
        ctx->jumps.len--;
        jump(GOTO, head);
        place(brk);
        return;
    }
    case S_DO: {
        Label *head = new_label(), *brk = new_label(), *cont = new_label();
        place(head);
        push_loop(brk, cont, false);
        push_scope();
        gen_stmt(s->body);
        pop_scope();
        ctx->jumps.len--;
        place(cont);
        gen_cond(s->cond, head, true);
        place(brk);
        return;
    }
    case S_FOR: {
        push_scope();
        if (s->init) gen_stmt(s->init);
        Label *head = new_label(), *brk = new_label(), *cont = new_label();
        place(head);
        if (s->cond) gen_cond(s->cond, brk, false);
        push_loop(brk, cont, false);
        push_scope();
        gen_stmt(s->body);
        pop_scope();
        ctx->jumps.len--;
        place(cont);
        for (int i = 0; i < s->list2.len; i++) gen_discard(s->list2.data[i]);
        jump(GOTO, head);
        place(brk);
        pop_scope();
        return;
    }
    case S_FOREACH: gen_foreach(s); return;
    case S_SWITCH: gen_switch(s); return;
    case S_BREAK: {
        Jump *j = innermost(false);
        if (!j) {
            type_error(s->line, "no enclosing loop out of which to break");
            return;
        }
        run_finallies(j->finally_depth);
        jump(GOTO, j->brk);
        return;
    }
    case S_CONTINUE: {
        Jump *j = innermost(true);
        if (!j) {
            type_error(s->line, "no enclosing loop out of which to continue");
            return;
        }
        run_finallies(j->finally_depth);
        jump(GOTO, j->cont);
        return;
    }
    case S_RETURN: gen_return(s); return;
    case S_THROW:
        if (!s->lhs) {
            if (!cur_exception) {
                type_error(s->line, "a throw statement with no arguments is not allowed outside of a catch clause");
                return;
            }
            load_local(cur_exception);
            op(ATHROW);
            return;
        }
        {
            Type *t = gen_expr(s->lhs, NULL);
            if (t->kind != T_CLASS || !is_subclass(t->cls, throwable()->cls)) {
                if (t->kind != T_ERROR) type_error(s->line, "the type thrown must be an exception");
            }
            op(ATHROW);
        }
        return;
    case S_TRY: gen_try(s); return;
    case S_USING:
        if (s->flag) gen_using(s, NULL); // `using var` as the last statement
        else gen_using(s, NULL);
        return;
    case S_LOCALFN: compile_local_function(s); return;
    case S_LABEL:
        type_error(s->line, "labels and goto are not supported");
        gen_stmt(s->lhs);
        return;
    case S_GOTO: gen_goto(s); return;
    case S_YIELD: {
        if (!ctx->iterator) {
            type_error(s->line, "yield return outside an iterator");
            return;
        }
        load_local(ctx->yield_list);
        Type *et = ctx->ret && ctx->ret->kind == T_CLASS && ctx->ret->nargs ? ctx->ret->args[0] : ty_object;
        gen_expr_to(s->lhs, et);
        coerce(et, ty_object, NULL, s->line);
        invoke_virtual("System/Collections/Generic/List", "Add", "(Ljava/lang/Object;)V");
        return;
    }
    case S_YIELDBREAK:
        load_local(ctx->yield_list);
        op(ARETURN);
        return;
    }
    type_error(s->line, "unsupported statement");
}

// ---------------- method bodies ----------------

static Ctx *new_ctx(Class *c, Method *m, bool is_static) {
    Ctx *x = xcalloc(1, sizeof(Ctx));
    x->code = xcalloc(1, sizeof(Code));
    x->code->cw = c->out;
    x->code->reachable = true;
    x->cls = c;
    x->decl = c->decl;
    x->m = m;
    x->is_static = is_static;
    x->has_this = !is_static;
    if (m) {
        x->ret = m->is_ctor ? ty_void : m->ret;
        for (int i = 0; i < m->tparams.len; i++) vpush(x->tparams, m->tparams.data[i]);
    } else x->ret = ty_void;
    return x;
}

static void declare_params(Method *m, Member *mem, int extra_value) {
    if (ctx->has_this) alloc_slot(ty_object);
    int n = mem ? mem->params.len : 0;
    // parameter slots first: captured parameters get a cell after them
    int *slots_of = xcalloc(m->nparams + 1, sizeof(int));
    for (int i = 0; i < m->nparams; i++) slots_of[i] = alloc_slot(m->params[i]);
    for (int i = 0; i < m->nparams; i++) {
        Type *t = m->params[i];
        int slot = slots_of[i];
        const char *name = i < n ? mem->params.data[i]->name : (extra_value && i == m->nparams - 1 ? "value" : NULL);
        if (!name && m->decl == NULL && i < n) name = NULL;
        if (!name) continue;
        Local *l = xcalloc(1, sizeof(Local));
        l->name = (char *)name;
        l->slot = slot;
        if (m->pmods && m->pmods[i]) {
            l->type = t->elem;
            l->boxed = true;
            vpush(ctx->locals, l);
            continue;
        }
        l->type = t;
        bool cap = false;
        for (int k = 0; k < ctx->captured.len; k++)
            if (!strcmp(ctx->captured.data[k], name)) cap = true;
        if (cap) {
            Local *b = new_var(name, t);
            load_slot(t, slot);
            store_local(b);
            continue;
        }
        vpush(ctx->locals, l);
    }
}

static void finish_method(Method *m, int access, const char *name, const char *desc) {
    Code *c = ctx->code;
    if (dry) return;
    cw_method(c->cw, access, name, desc, c, NULL);
    (void)m;
}

static int method_access(Method *m) {
    int a = 1; // public
    if (m->is_static) a |= 8;
    if (m->is_abstract) a |= 0x400;
    if (m->varargs) a |= 0x80;
    return a;
}

// field initializers (instance or static) of a declaration
static void gen_field_inits(Decl *d, bool st) {
    Class *c = d->cls;
    for (int i = 0; i < d->members.len; i++) {
        Member *mem = d->members.data[i];
        Field *f = mem->field;
        if (!f || f->is_static != st) continue;
        if (f->is_const && f->cv_kind) continue;
        bool is_auto = mem->kind == K_PROPERTY;
        Node *init = mem->init;
        if (!init) {
            if (is_struct(f->type) && !is_auto) {
                if (!st) load_slot(ty_object, 0);
                default_value(f->type);
                put_field(f);
            }
            continue;
        }
        if (!st) load_slot(ty_object, 0);
        line_number(mem->line);
        if (init->kind == E_ARRAYLIT && f->type->kind == T_ARRAY) gen_array_literal(init, f->type);
        else gen_expr_to(init, f->type);
        put_field(f);
        (void)c;
    }
}

static Method *find_ctor_call(Class *target, NodeVec *args, int line, Type *recv) {
    (void)target;
    (void)args;
    (void)line;
    (void)recv;
    return NULL;
}

// base(...) / this(...) / implicit super()
static void gen_ctor_prologue(Decl *d, Member *mem) {
    Class *c = d->cls;
    Type *target = (mem && mem->ctor_call == 2) ? class_type(c, NULL, 0) : c->super;
    if (d->kind == D_STRUCT || (c->super && c->super == ty_object)) target = c->super ? c->super : ty_object;
    if (mem && mem->ctor_call == 2) target = class_type(c, NULL, 0);
    NodeVec none = {0};
    NodeVec *args = mem && mem->ctor_call ? &mem->ctor_args : &none;
    if (d->kind == D_RECORD && !mem && d->base_args) args = &d->base_args->args;
    // new Base(args) without the `new`: reuse the constructor call machinery
    load_slot(ty_object, 0);
    MethodVec ctors = {0};
    load_members(target->cls);
    for (int i = 0; i < target->cls->methods.len; i++)
        if (target->cls->methods.data[i]->is_ctor) vpush(ctors, target->cls->methods.data[i]);
    if (!ctors.len) {
        invoke_special(target->cls->name, "<init>", "()V");
        return;
    }
    Target tg = {0};
    tg.group = ctors;
    tg.recv = target;
    tg.mode = 3; // the receiver (uninitialized this) is on the stack
    Node call = {0};
    call.kind = E_CALL;
    call.line = mem ? mem->line : d->line;
    call.args = *args;
    extern Type *gen_ctor_call(Node *call, Target *tg);
    gen_ctor_call(&call, &tg);
    (void)find_ctor_call;
}

static void compile_body(Node *body, bool expr_body, Type *ret, int line) {
    if (!body) {
        op(RETURN);
        return;
    }
    if (expr_body) {
        if (!ret || ret->kind == T_VOID) {
            gen_discard(body);
            op(RETURN);
        } else {
            if (body->kind == E_ARRAYLIT && ret->kind == T_ARRAY) gen_array_literal(body, ret);
            else gen_expr_to(body, ret);
            op_return(ret);
        }
        return;
    }
    if (ctx->iterator) {
        Class *lc = jvm_class("System/Collections/Generic/List");
        Local *l = temp_local(class_type(lc, NULL, 0));
        op_class(NEW, class_type(lc, NULL, 0));
        op(DUP);
        invoke_special(lc->name, "<init>", "()V");
        store_slot(l->type, l->slot);
        ctx->yield_list = l;
    }
    gen_stmt(body);
    if (ctx->code->reachable) {
        if (ctx->iterator) {
            iterator_return();
        } else if (ret && ret->kind != T_VOID) {
            type_error(line, "not all code paths return a value");
            op(RETURN);
        } else op(RETURN);
    }
}

void compile_method_body(Method *m, Member *mem, Node *body, bool expr_body, Ctx *outer) {
    (void)outer;
    Ctx *saved = ctx;
    ctx = new_ctx(m->owner, m, m->is_static);
    if (body) captured_names(body, &ctx->captured);
    if (body && !expr_body && contains_yield(body)) ctx->iterator = true;
    bool setter = !strncmp(m->name, "set_", 4) && mem && (mem->kind == K_PROPERTY || mem->kind == K_INDEXER);
    declare_params(m, mem, setter);
    compile_body(body, expr_body, m->ret, mem ? mem->line : 0);
    finish_method(m, method_access(m), m->jname, method_desc(m));
    ctx = saved;
}

Type *gen_ctor_call(Node *call, Target *tg);

static void compile_ctor(Decl *d, Method *m, Member *mem) {
    Ctx *saved = ctx;
    ctx = new_ctx(d->cls, m, false);
    if (mem && mem->body) captured_names(mem->body, &ctx->captured);
    declare_params(m, mem, 0);
    if (d->kind == D_ENUM) {
        load_slot(ty_object, 0);
        load_slot(ty_int, 1);
        invoke_special("System/Enum", "<init>", "(I)V");
        op(RETURN);
        finish_method(m, 1, "<init>", "(I)V");
        ctx = saved;
        return;
    }
    gen_ctor_prologue(d, mem);
    if (!mem || mem->ctor_call != 2) gen_field_inits(d, false);
    if (d->kind == D_RECORD && m->generated) {
        // primary constructor: assign the properties
        for (int i = 0; i < d->params.len; i++) {
            Param *p = d->params.data[i];
            Field *f = NULL;
            for (int k = 0; k < d->cls->fields.len; k++)
                if (!strcmp(d->cls->fields.data[k]->jname, fmt("%s$backing", p->name))) f = d->cls->fields.data[k];
            int slot = 1;
            for (int k = 0; k < i; k++) slot += slots(m->params[k]);
            load_slot(ty_object, 0);
            load_slot(m->params[i], slot);
            put_field(f);
        }
    }
    if (mem) compile_body(mem->body, mem->expr_body, ty_void, mem->line);
    else op(RETURN);
    finish_method(m, method_access(m), "<init>", method_desc(m));
    ctx = saved;
}

// ---- generated members ----

static Field *backing(Class *c, const char *prop) {
    for (int i = 0; i < c->fields.len; i++)
        if (!strcmp(c->fields.data[i]->jname, fmt("%s$backing", prop))) return c->fields.data[i];
    return NULL;
}

static void gen_auto_accessor(Method *m, Member *mem, bool get) {
    Ctx *saved = ctx;
    ctx = new_ctx(m->owner, m, m->is_static);
    declare_params(m, mem, !get);
    Field *f = mem->field;
    if (get) {
        if (!m->is_static) load_slot(ty_object, 0);
        get_field(f);
        op_return(m->ret);
    } else {
        if (!m->is_static) load_slot(ty_object, 0);
        load_slot(f->type, m->is_static ? 0 : 1);
        put_field(f);
        op(RETURN);
    }
    finish_method(m, method_access(m), m->jname, method_desc(m));
    ctx = saved;
}

// the fields shown by a record's ToString/Equals: its properties
typedef VEC(Method *) Getters;

static void record_getters(Class *c, Getters *out) {
    for (int i = 0; i < c->methods.len; i++) {
        Method *m = c->methods.data[i];
        if (!strncmp(m->name, "get_", 4) && !m->nparams && !m->is_static) vpush(*out, m);
    }
}

static void gen_record_tostring(Class *c, Method *m) {
    Ctx *saved = ctx;
    ctx = new_ctx(c, m, false);
    alloc_slot(ty_object);
    Getters gs = {0};
    record_getters(c, &gs);
    op_class(NEW, class_type(jvm_class("java/lang/StringBuilder"), NULL, 0));
    op(DUP);
    invoke_special("java/lang/StringBuilder", "<init>", "()V");
    char *head = fmt("%s {%s", c->csname, gs.len ? " " : " }");
    push_string(head, strlen(head));
    invoke_virtual("java/lang/StringBuilder", "append", "(Ljava/lang/String;)Ljava/lang/StringBuilder;");
    for (int i = 0; i < gs.len; i++) {
        char *lab = fmt("%s%s = ", i ? ", " : "", gs.data[i]->name + 4);
        push_string(lab, strlen(lab));
        invoke_virtual("java/lang/StringBuilder", "append", "(Ljava/lang/String;)Ljava/lang/StringBuilder;");
        load_slot(ty_object, 0);
        invoke(gs.data[i], false);
        gen_to_string(gs.data[i]->ret, 0);
        invoke_virtual("java/lang/StringBuilder", "append", "(Ljava/lang/String;)Ljava/lang/StringBuilder;");
    }
    if (gs.len) {
        push_string(" }", 2);
        invoke_virtual("java/lang/StringBuilder", "append", "(Ljava/lang/String;)Ljava/lang/StringBuilder;");
    }
    invoke_virtual("java/lang/StringBuilder", "toString", "()Ljava/lang/String;");
    op(ARETURN);
    finish_method(m, 1, "toString", "()Ljava/lang/String;");
    ctx = saved;
}

// equals/hashCode over the instance fields (records: backing fields)
static void gen_value_equals(Class *c, Method *m) {
    Ctx *saved = ctx;
    ctx = new_ctx(c, m, false);
    alloc_slot(ty_object);
    alloc_slot(ty_object);
    Label *no = new_label();
    Type *ct = class_type(c, NULL, 0);
    load_slot(ty_object, 1);
    op_class(INSTANCEOF, ct);
    jump(IFEQ, no);
    load_slot(ty_object, 1);
    op_class(CHECKCAST, ct);
    store_slot(ty_object, 1);
    for (int i = 0; i < c->fields.len; i++) {
        Field *f = c->fields.data[i];
        if (f->is_static) continue;
        load_slot(ty_object, 0);
        get_field(f);
        load_slot(ty_object, 1);
        get_field(f);
        Type *t = f->type;
        if (is_ref(t)) {
            invoke_static("java/util/Objects", "equals", "(Ljava/lang/Object;Ljava/lang/Object;)Z");
            jump(IFEQ, no);
        } else if (is_wide(t) || t->kind == T_FLOAT) {
            if (t->kind == T_LONG || t->kind == T_ULONG) op(LCMP);
            else if (t->kind == T_FLOAT) op(FCMPL);
            else op(DCMPL);
            jump(IFNE, no);
        } else jump(IF_ICMPNE, no);
    }
    op(ICONST_0 + 1);
    op(IRETURN);
    place(no);
    op(ICONST_0);
    op(IRETURN);
    finish_method(m, 1, "equals", "(Ljava/lang/Object;)Z");
    ctx = saved;
}

static void gen_value_hash(Class *c, Method *m) {
    Ctx *saved = ctx;
    ctx = new_ctx(c, m, false);
    alloc_slot(ty_object);
    push_int(17);
    for (int i = 0; i < c->fields.len; i++) {
        Field *f = c->fields.data[i];
        if (f->is_static) continue;
        push_int(31);
        op(IMUL);
        load_slot(ty_object, 0);
        get_field(f);
        coerce(f->type, ty_object, NULL, 0);
        invoke_static("java/util/Objects", "hashCode", "(Ljava/lang/Object;)I");
        op(IADD);
    }
    op(IRETURN);
    finish_method(m, 1, "hashCode", "()I");
    ctx = saved;
}

// the base class of a record, when it is a record too
static Class *rec_super(Class *c) {
    if (!(c->flags & C_RECORD) || !c->super || c->super->kind != T_CLASS) return NULL;
    Class *s = c->super->cls;
    return s != c && (s->flags & C_RECORD) ? s : NULL;
}

static void gen_struct_copy(Class *c, Method *m) {
    Ctx *saved = ctx;
    ctx = new_ctx(c, m, false);
    alloc_slot(ty_object);
    Type *ct = class_type(c, NULL, 0);
    // a shallow copy without running constructors: new, then fields
    op_class(NEW, ct);
    op(DUP);
    op(ICONST_0);
    invoke_special(c->name, "<init>", "(Z)V");
    for (Class *k = c; k; k = rec_super(k)) {
        for (int i = 0; i < k->fields.len; i++) {
            Field *f = k->fields.data[i];
            if (f->is_static) continue;
            op(DUP);
            load_slot(ty_object, 0);
            get_field(f);
            if (is_struct(f->type)) invoke_virtual(f->type->cls->name, "$copy", fmt("()L%s;", f->type->cls->name));
            put_field(f);
        }
    }
    op(ARETURN);
    finish_method(m, 1, "$copy", fmt("()L%s;", c->name));
    // the raw constructor used by $copy
    Method raw = {0};
    raw.owner = c;
    ctx = new_ctx(c, &raw, false);
    alloc_slot(ty_object);
    alloc_slot(ty_int);
    load_slot(ty_object, 0);
    if (rec_super(c)) {
        op(ICONST_0);
        invoke_special(rec_super(c)->name, "<init>", "(Z)V");
    } else invoke_special("java/lang/Object", "<init>", "()V");
    op(RETURN);
    finish_method(&raw, 1, "<init>", "(Z)V");
    if (c->flags & C_RECORD) {
        ctx = saved;
        return;
    }
    // $fill: default values in an array of this struct
    raw.is_static = true;
    ctx = new_ctx(c, &raw, true);
    alloc_slot(ty_object);
    Local *i = temp_local(ty_int);
    op(ICONST_0);
    store_slot(ty_int, i->slot);
    Label *head = new_label(), *end = new_label();
    place(head);
    load_slot(ty_int, i->slot);
    load_slot(ty_object, 0);
    op(ARRAYLENGTH);
    jump(IF_ICMPGE, end);
    load_slot(ty_object, 0);
    load_slot(ty_int, i->slot);
    op_class(NEW, ct);
    op(DUP);
    invoke_special(c->name, "<init>", "()V");
    op(AASTORE);
    emit_u1(IINC);
    emit_u1(i->slot);
    emit_u1(1);
    jump(GOTO, head);
    place(end);
    op(RETURN);
    finish_method(&raw, 9, "$fill", fmt("([L%s;)V", c->name));
    ctx = saved;
}

static void gen_enum_members(Decl *d) {
    Class *c = d->cls;
    ClassWriter *cw = c->out;
    bool flags = false;
    // [Flags] isn't kept by the parser: values that are all powers of two
    // and more than two of them, combined with |, print as flags
    int n = d->members.len;
    cw_field(cw, 9 | 0x10, "$names", "[Ljava/lang/String;", 0);
    cw_field(cw, 9 | 0x10, "$values", "[I", 0);
    Method clinit = {0};
    clinit.owner = c;
    clinit.is_static = true;
    clinit.jname = "<clinit>";
    Ctx *saved = ctx;
    ctx = new_ctx(c, &clinit, true);
    push_int(n);
    op_class(ANEWARRAY, ty_string);
    for (int i = 0; i < n; i++) {
        op(DUP);
        push_int(i);
        push_string(d->members.data[i]->name, strlen(d->members.data[i]->name));
        op(AASTORE);
    }
    emit_u1(PUTSTATIC);
    emit_u2(cp_field(cw, c->name, "$names", "[Ljava/lang/String;"));
    stack_adj(-1);
    push_int(n);
    op1(NEWARRAY, 10);
    for (int i = 0; i < n; i++) {
        op(DUP);
        push_int(i);
        push_int(d->members.data[i]->field->cv_int);
        op(IASTORE);
    }
    emit_u1(PUTSTATIC);
    emit_u2(cp_field(cw, c->name, "$values", "[I"));
    stack_adj(-1);
    op(RETURN);
    finish_method(&clinit, 8, "<clinit>", "()V");
    // static String $name(int v)
    Method nm = {0};
    nm.owner = c;
    nm.is_static = true;
    ctx = new_ctx(c, &nm, true);
    alloc_slot(ty_int);
    load_slot(ty_int, 0);
    emit_u1(GETSTATIC);
    emit_u2(cp_field(cw, c->name, "$names", "[Ljava/lang/String;"));
    stack_adj(1);
    emit_u1(GETSTATIC);
    emit_u2(cp_field(cw, c->name, "$values", "[I"));
    stack_adj(1);
    for (int i = 0; i < d->line && 0; i++) (void)flags;
    op(flags ? ICONST_0 + 1 : ICONST_0);
    invoke_static("System/Rt", "EnumName", "(I[Ljava/lang/String;[IZ)Ljava/lang/String;");
    op(ARETURN);
    finish_method(&nm, 9, "$name", "(I)Ljava/lang/String;");
    // String toString()
    nm.is_static = false;
    ctx = new_ctx(c, &nm, false);
    alloc_slot(ty_object);
    load_slot(ty_object, 0);
    invoke_virtual("System/Enum", "Value", "()I");
    invoke_static(c->name, "$name", "(I)Ljava/lang/String;");
    op(ARETURN);
    finish_method(&nm, 1, "toString", "()Ljava/lang/String;");
    // static Enum $box(int) used by Enum.Parse and friends: not needed
    ctx = saved;
}

static void gen_static_init(Decl *d) {
    Class *c = d->cls;
    Member *sctor = NULL;
    bool any = false;
    for (int i = 0; i < d->members.len; i++) {
        Member *m = d->members.data[i];
        if (m->kind == K_SCTOR) sctor = m;
        if (m->field && m->field->is_static && (m->init || is_struct(m->field->type)) && !(m->field->is_const && m->field->cv_kind)) any = true;
    }
    if (!any && !sctor) return;
    Method clinit = {0};
    clinit.owner = c;
    clinit.is_static = true;
    clinit.jname = "<clinit>";
    clinit.name = "<clinit>";
    clinit.ret = ty_void;
    Ctx *saved = ctx;
    ctx = new_ctx(c, &clinit, true);
    gen_field_inits(d, true);
    if (sctor) {
        captured_names(sctor->body, &ctx->captured);
        compile_body(sctor->body, sctor->expr_body, ty_void, sctor->line);
    } else op(RETURN);
    finish_method(&clinit, 8, "<clinit>", "()V");
    ctx = saved;
}

static void gen_main_wrapper(Class *c) {
    Method *m = NULL;
    for (int i = 0; i < c->methods.len; i++)
        if (!strcmp(c->methods.data[i]->name, "Main") && c->methods.data[i]->is_static) m = c->methods.data[i];
    if (!m) return;
    Method w = {0};
    w.owner = c;
    w.is_static = true;
    Ctx *saved = ctx;
    ctx = new_ctx(c, &w, true);
    alloc_slot(ty_object);
    int start = ctx->code->len;
    if (m->nparams == 1) load_slot(ty_object, 0);
    invoke(m, false);
    if (m->ret->kind == T_INT) invoke_static("System/Rt", "Exit", "(I)V");
    else if (m->ret->kind != T_VOID) op_pop(m->ret);
    int end = ctx->code->len;
    op(RETURN);
    int handler = ctx->code->len;
    add_handler(start, end, handler, "java/lang/Throwable");
    ctx->code->reachable = true;
    ctx->code->stack = 1;
    if (ctx->code->max_stack < 1) ctx->code->max_stack = 1;
    invoke_static("System/Rt", "Unhandled", "(Ljava/lang/Throwable;)V");
    op(RETURN);
    finish_method(&w, 9, "main", "([Ljava/lang/String;)V");
    ctx = saved;
}

static char *class_signature(Class *c) {
    (void)c;
    return NULL;
}

static void compile_decl(Decl *d) {
    Class *c = d->cls;
    decl_enter(d);
    int access = 1 | 0x20;
    if (c->flags & C_INTERFACE) access = 1 | 0x200 | 0x400;
    else if (c->flags & C_ABSTRACT) access |= 0x400;
    const char *super = c->super ? internal_name(c->super) : "java/lang/Object";
    if (c->flags & C_INTERFACE) super = "java/lang/Object";
    ClassWriter *cw = cw_new(c->name, super, access);
    c->out = cw;
    cw_set_source(cw, d->file ? d->file : "");
    for (int i = 0; i < c->ifaces.len; i++) cw_add_iface(cw, c->ifaces.data[i]->cls->name);
    (void)class_signature;
    // fields
    for (int i = 0; i < c->fields.len; i++) {
        Field *f = c->fields.data[i];
        int a = 1;
        if (f->is_static) a |= 8;
        int cv = 0;
        if (f->is_const && f->cv_kind) {
            a |= 0x10;
            Type *t = f->type;
            if (f->cv_kind == 3) cv = cp_string(cw, f->cv_str, strlen(f->cv_str));
            else if (t->kind == T_LONG || t->kind == T_ULONG) cv = cp_long(cw, f->cv_int);
            else if (t->kind == T_DOUBLE || t->kind == T_DECIMAL) cv = cp_double(cw, f->cv_kind == 2 ? f->cv_dbl : (double)f->cv_int);
            else if (t->kind == T_FLOAT) cv = cp_float(cw, f->cv_kind == 2 ? f->cv_dbl : (double)f->cv_int);
            else if (is_ref(t) && f->cv_kind != 3) cv = 0;
            else cv = cp_int(cw, (int32_t)f->cv_int);
        }
        cw_field(cw, a, f->jname, descriptor(f->type), cv);
    }
    if (d->kind == D_ENUM) {
        gen_enum_members(d);
        Method ctor = {0};
        ctor.owner = c;
        ctor.is_ctor = true;
        Type *p = ty_int;
        ctor.params = &p;
        ctor.nparams = 1;
        ctor.ret = ty_void;
        compile_ctor(d, &ctor, NULL);
    }
    // methods
    for (int i = 0; i < c->methods.len; i++) {
        Method *m = c->methods.data[i];
        Member *mem = m->decl;
        if (m->generated) {
            if (m->is_ctor) compile_ctor(d, m, NULL);
            else if (!strcmp(m->jname, "toString")) gen_record_tostring(c, m);
            else if (!strcmp(m->jname, "equals")) gen_value_equals(c, m);
            else if (!strcmp(m->jname, "hashCode")) gen_value_hash(c, m);
            else if (!strcmp(m->jname, "$copy")) gen_struct_copy(c, m);
            else if (!strncmp(m->name, "get_", 4)) {
                // record property getter
                Ctx *saved = ctx;
                ctx = new_ctx(c, m, false);
                alloc_slot(ty_object);
                load_slot(ty_object, 0);
                get_field(backing(c, m->name + 4));
                op_return(m->ret);
                finish_method(m, 1, m->jname, method_desc(m));
                ctx = saved;
            } else if (!strncmp(m->name, "set_", 4)) {
                // record property init accessor
                Ctx *saved = ctx;
                ctx = new_ctx(c, m, false);
                alloc_slot(ty_object);
                alloc_slot(m->params[0]);
                load_slot(ty_object, 0);
                load_slot(m->params[0], 1);
                put_field(backing(c, m->name + 4));
                op(RETURN);
                finish_method(m, 1, m->jname, method_desc(m));
                ctx = saved;
            }
            continue;
        }
        if (m->is_ctor) {
            compile_ctor(d, m, mem);
            continue;
        }
        if (d->kind == D_DELEGATE || m->is_abstract) {
            cw_method(cw, method_access(m) | 0x400, m->jname, method_desc(m), NULL, NULL);
            continue;
        }
        if (!mem) continue;
        if (mem->kind == K_PROPERTY || mem->kind == K_INDEXER) {
            bool get = !strncmp(m->name, "get_", 4);
            if (mem->auto_prop && mem->field) {
                gen_auto_accessor(m, mem, get);
                continue;
            }
            if (get) compile_method_body(m, mem, mem->get, mem->get_expr, NULL);
            else compile_method_body(m, mem, mem->set, mem->set_expr, NULL);
            continue;
        }
        if (c->flags & C_INTERFACE) {
            type_error(mem->line, "interface members with bodies (default interface methods) are not supported");
            continue;
        }
        compile_method_body(m, mem, mem->body, mem->expr_body, NULL);
    }
    // setters of auto properties are in c->methods via mem->setter
    gen_static_init(d);
    if (main_class && !strcmp(main_class, c->name)) gen_main_wrapper(c);
    size_t len;
    uint8_t *data = cw_finish(cw, &len);
    zip_add(out_zip, fmt("%s.class", c->name), data, len);
    for (int i = 0; i < d->nested.len; i++) compile_decl(d->nested.data[i]);
}

void compile_all(DeclVec *decls, Zip *zip) {
    out_zip = zip;
    for (int i = 0; i < decls->len; i++) compile_decl(decls->data[i]);
}
