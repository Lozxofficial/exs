// The compiler: syntax tree to bytecode.
#include "php.h"
#include "ops.h"

typedef struct Patch {
    int *v;
    int n, cap;
} Patch;

typedef struct Loop {
    Patch brk, cont;
    bool is_switch;
    struct Loop *prev;
} Loop;

typedef struct TryFin { // an enclosing try with a finally, for return
    int st, val;
    int target_patch; // patch list for jumps to the finally body
    Patch to_fin;
    struct TryFin *prev;
} TryFin;

typedef struct Comp {
    VM *vm;
    Func *f;
    struct Comp *parent;
    Arr *names; // variable name -> slot
    int32_t *code, *lines;
    int ncode, capcode;
    Value *consts;
    int nconsts, capconsts;
    Arr *const_idx; // string constants -> index
    Handler *handlers;
    int nhandlers;
    Loop *loop;
    TryFin *fin;
    ClassDecl *cls;
    Class *klass;
    int line;
    const char *file;
    jmp_buf *jb;
    char *err;
    bool generator;
    int nstatics;
    int ncache;
} Comp;

static void c_expr(Comp *C, Node *n);
static void c_stmt(Comp *C, Node *n);
static Func *compile_func(Comp *parent, FuncDecl *fd, Class *klass, ClassDecl *cd);
static Class *compile_class(Comp *C, ClassDecl *cd);
static void c_quiet(Comp *C, Node *n);

__attribute__((noreturn)) static void cerr(Comp *C, const char *fmt, ...) {
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    Comp *root = C;
    while (root->parent) root = root->parent;
    char *m = xmalloc(400);
    snprintf(m, 400, "\nFatal error: %s in %s on line %d", msg, C->file, C->line);
    *root->jb[0] = *root->jb[0];
    root->err = m;
    longjmp(*root->jb, 1);
}

static void emit(Comp *C, int32_t w) {
    if (C->ncode == C->capcode) {
        C->capcode = C->capcode ? C->capcode * 2 : 64;
        C->code = xrealloc(C->code, sizeof(int32_t) * C->capcode);
        C->lines = xrealloc(C->lines, sizeof(int32_t) * C->capcode);
    }
    C->lines[C->ncode] = C->line;
    C->code[C->ncode++] = w;
}

static void op0(Comp *C, int op) { emit(C, op); }
static void op1(Comp *C, int op, int a) { emit(C, op); emit(C, a); }
static void op2(Comp *C, int op, int a, int b) { emit(C, op); emit(C, a); emit(C, b); }
static void op3(Comp *C, int op, int a, int b, int c) { emit(C, op); emit(C, a); emit(C, b); emit(C, c); }

// a jump with its target to be patched: returns the operand's position
static int jump(Comp *C, int op) {
    emit(C, op);
    emit(C, -1);
    return C->ncode - 1;
}
static void patch_here(Comp *C, int at) { C->code[at] = C->ncode; }
static void patch_add(Patch *p, int at) {
    if (p->n == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 4;
        p->v = xrealloc(p->v, sizeof(int) * p->cap);
    }
    p->v[p->n++] = at;
}
static void patch_all(Comp *C, Patch *p, int target) {
    for (int i = 0; i < p->n; i++) C->code[p->v[i]] = target;
    free(p->v);
    p->v = NULL;
    p->n = p->cap = 0;
}

static int add_const(Comp *C, Value v) {
    if (v.t == T_STR) {
        if (!C->const_idx) C->const_idx = arr_new(16);
        Value *e = arr_get(C->const_idx, v);
        if (e) {
            decref(v);
            return (int)e->i;
        }
    }
    if (C->nconsts == C->capconsts) {
        C->capconsts = C->capconsts ? C->capconsts * 2 : 16;
        C->consts = xrealloc(C->consts, sizeof(Value) * C->capconsts);
    }
    if (v.t == T_STR) {
        Value k;
        key_normalize(v, &k);
        if (k.t == T_STR) arr_set(C->const_idx, v, v_int(C->nconsts));
        // integer-like strings are not shared (their key would be an int)
    }
    C->consts[C->nconsts] = v;
    return C->nconsts++;
}

static int str_const(Comp *C, Str *s) {
    s->rc++;
    return add_const(C, v_str(s));
}

static int cstr_const(Comp *C, const char *s) { return add_const(C, v_str(str_c(s))); }

static int slot_of(Comp *C, Str *name) {
    Value *v = arr_get_str(C->names, name);
    if (v) return (int)v->i;
    int slot = (int)C->names->count;
    arr_set_str(C->names, name, v_int(slot));
    return slot;
}

static int hidden_slot(Comp *C) {
    Str *s = str_fmt("\x01tmp%u", C->names->count);
    int slot = slot_of(C, s);
    decref(v_str(s));
    return slot;
}

static bool is_this(Node *n) { return n->kind == N_VAR && str_eqc(n->s, "this"); }

// --- class operands -----------------------------------------------------------------------------

// Returns the class operand for a class reference node. Dynamic ones are pushed.
static int class_operand(Comp *C, Node *n) {
    if (n->kind == N_NAME) {
        if (!strcasecmp(n->s->data, "self")) return CLS_SELF;
        if (!strcasecmp(n->s->data, "parent")) return CLS_PARENT;
        if (!strcasecmp(n->s->data, "static")) return CLS_STATIC;
        return str_const(C, n->s);
    }
    c_expr(C, n);
    return CLS_DYN;
}

// --- by-reference arguments ---------------------------------------------------------------------

static Arr *g_method_byref; // lowercase method name -> mask (any class)
static Arr *g_func_decls;   // lowercase function name -> T_PTR FuncDecl (user functions in the program)

static uint32_t decl_mask(FuncDecl *fd, bool *rest) {
    uint32_t m = 0;
    *rest = false;
    for (int i = 0; i < fd->nparams && i < 32; i++) {
        if (fd->params[i].byref) {
            m |= 1u << i;
            if (fd->params[i].variadic) *rest = true;
        }
    }
    return m;
}

static bool arg_byref(uint32_t mask, bool rest, int i) {
    if (i < 32 && (mask & (1u << i))) return true;
    if (rest) {
        // all arguments from the highest set bit on
        int hi = 31;
        while (hi >= 0 && !(mask & (1u << hi))) hi--;
        return i >= hi;
    }
    return false;
}

static bool lvalue_node(Node *n) {
    return n->kind == N_VAR || n->kind == N_DIM || n->kind == N_PROP || n->kind == N_SPROP || n->kind == N_VARVAR;
}

// --- lvalues ------------------------------------------------------------------------------------

static bool lv_base_ok(Node *n) {
    return n->kind == N_VAR || n->kind == N_VARVAR || n->kind == N_DIM || n->kind == N_PROP || n->kind == N_SPROP;
}

// pushes what a path needs (keys, dynamic names, rvalue bases); returns how many
static int lv_keys(Comp *C, Node *n) {
    switch (n->kind) {
    case N_VAR: return 0;
    case N_VARVAR: c_expr(C, n->a); return 1;
    case N_DIM: {
        int k = lv_base_ok(n->a) ? lv_keys(C, n->a) : (c_expr(C, n->a), 1);
        if (n->b) {
            c_expr(C, n->b);
            k++;
        }
        return k;
    }
    case N_PROP: {
        int k = lv_base_ok(n->a) ? lv_keys(C, n->a) : (c_expr(C, n->a), 1);
        if (!n->s) {
            c_expr(C, n->b);
            k++;
        }
        return k;
    }
    case N_SPROP:
        if (n->a->kind != N_NAME) {
            c_expr(C, n->a);
            return 1;
        }
        return 0;
    default: cerr(C, "Cannot assign to this expression");
    }
}

// emits the path; *idx counts keys consumed, total is how many were pushed
static void lv_path(Comp *C, Node *n, int *idx, int total) {
    switch (n->kind) {
    case N_VAR:
        if (is_this(n)) op0(C, OP_LV_THIS);
        else op1(C, OP_LV_LOCAL, slot_of(C, n->s));
        return;
    case N_VARVAR: op1(C, OP_LV_VV, total - (*idx)++); return;
    case N_DIM:
        if (lv_base_ok(n->a)) lv_path(C, n->a, idx, total);
        else op1(C, OP_LV_TMP, total - (*idx)++);
        if (n->b) op1(C, OP_LV_DIM, total - (*idx)++);
        else op0(C, OP_LV_APPEND);
        return;
    case N_PROP:
        if (lv_base_ok(n->a)) lv_path(C, n->a, idx, total);
        else op1(C, OP_LV_TMP, total - (*idx)++);
        if (n->s) op1(C, OP_LV_PROP, str_const(C, n->s));
        else op1(C, OP_LV_PROPX, total - (*idx)++);
        return;
    case N_SPROP: {
        if (n->a->kind == N_NAME) {
            int cls = class_operand(C, n->a);
            op2(C, OP_LV_SPROP, cls, str_const(C, n->s));
        } else {
            // the class value was pushed as a key: point reg at it, then resolve
            op1(C, OP_LV_TMP, total - (*idx)++);
            op2(C, OP_LV_SPROP, CLS_DYN, str_const(C, n->s));
        }
        return;
    }
    default: cerr(C, "Cannot assign to this expression");
    }
}

static int c_lv(Comp *C, Node *n) {
    int total = lv_keys(C, n);
    int idx = 0;
    lv_path(C, n, &idx, total);
    return total;
}

static void c_destructure(Comp *C, Node *list);

// assigns the value on top of the stack to target, leaving it there
static void c_assign_top(Comp *C, Node *target) {
    if (target->kind == N_LIST || target->kind == N_ARRAY) {
        c_destructure(C, target);
        return;
    }
    if (target->kind == N_VAR && !is_this(target)) {
        op1(C, OP_ASSIGN, slot_of(C, target->s));
        return;
    }
    int n = c_lv(C, target);
    op1(C, OP_ASSIGN_LV, n);
}

// [array] stays on the stack; each item is assigned from it
static void c_destructure(Comp *C, Node *list) {
    int64_t idx = 0;
    for (int i = 0; i < list->k.n; i++) {
        Node *it = list->k.v[i];
        if (!it) {
            idx++;
            continue;
        }
        op0(C, OP_DUP);
        if (it->a) c_expr(C, it->a);
        else op1(C, OP_INT, (int)idx++);
        if (it->flags & 1) {
            // [&$a] = $arr: not supported by reference; assign by value
        }
        op0(C, OP_DIM);
        c_assign_top(C, it->b);
        op0(C, OP_POP);
    }
}

// --- expressions --------------------------------------------------------------------------------

static bool const_node(Node *n) {
    if (n->kind == N_LIT) return true;
    if (n->kind == N_ARRAY) {
        for (int i = 0; i < n->k.n; i++) {
            Node *it = n->k.v[i];
            if (!it || it->flags) return false;
            if (it->a && it->a->kind != N_LIT) return false;
            if (!const_node(it->b)) return false;
        }
        return true;
    }
    return false;
}

static Value const_value(Node *n) {
    if (n->kind == N_LIT) {
        incref(n->val);
        return n->val;
    }
    Arr *a = arr_new(n->k.n);
    for (int i = 0; i < n->k.n; i++) {
        Node *it = n->k.v[i];
        if (it->a) arr_set(a, it->a->val, const_value(it->b));
        else arr_push(a, const_value(it->b));
    }
    return v_arr(a);
}

static int bin_opcode(int op) {
    switch (op) {
    case '+': return OP_ADD;
    case '-': return OP_SUB;
    case '*': return OP_MUL;
    case '/': return OP_DIV;
    case '%': return OP_MOD;
    case TK_POW: return OP_POW;
    case '.': return OP_CONCAT;
    case '&': return OP_BAND;
    case '|': return OP_BOR;
    case '^': return OP_BXOR;
    case TK_SHL: return OP_SHL;
    case TK_SHR: return OP_SHR;
    case TK_EQ: return OP_EQ;
    case TK_NE: return OP_NE;
    case TK_IDENT_EQ: return OP_IDENT;
    case TK_NIDENT: return OP_NIDENT;
    case '<': return OP_LT;
    case TK_LE: return OP_LE;
    case '>': return OP_GT;
    case TK_GE: return OP_GE;
    case TK_SPACESHIP: return OP_CMP;
    default: return OP_NOP;
    }
}

// call arguments: returns argc, or -1 when they were packed into one array
static int c_args(Comp *C, Node *call, uint32_t mask, bool rest) {
    bool packed = false;
    for (int i = 0; i < call->k.n; i++)
        if (call->k.v[i]->kind == N_SPREAD || call->k.v[i]->kind == N_NAMED) packed = true;
    if (!packed) {
        for (int i = 0; i < call->k.n; i++) {
            Node *a = call->k.v[i];
            if (arg_byref(mask, rest, i) && lvalue_node(a)) {
                int n = c_lv(C, a);
                op1(C, OP_REF_LV, n);
            } else
                c_expr(C, a);
        }
        return call->k.n;
    }
    op1(C, OP_ARR_NEW, call->k.n);
    for (int i = 0; i < call->k.n; i++) {
        Node *a = call->k.v[i];
        if (a->kind == N_SPREAD) {
            c_expr(C, a->a);
            op0(C, OP_ARR_SPREAD);
        } else if (a->kind == N_NAMED) {
            op1(C, OP_CONST, str_const(C, a->s));
            c_expr(C, a->a);
            op0(C, OP_ARR_SET);
        } else if (arg_byref(mask, rest, i) && lvalue_node(a)) {
            int n = c_lv(C, a);
            op1(C, OP_REF_LV, n);
            op0(C, OP_ARR_PUSH_REF);
        } else {
            c_expr(C, a);
            op0(C, OP_ARR_PUSH);
        }
    }
    return -1;
}

static Str *func_display_name(Comp *C) {
    Comp *c = C;
    while (c && c->f->flags & F_CLOSURE) c = c->parent;
    (void)c;
    if (C->f->flags & F_CLOSURE) return str_c("{closure}");
    if (!C->parent && !C->klass && str_eqc(C->f->name, "{main}")) return str_c("");
    C->f->name->rc++;
    return C->f->name;
}

static void collect_vars(Node *n, Arr *out);

static void c_closure(Comp *C, Node *n) {
    FuncDecl *fd = n->fn;
    if (fd->flags & F_ARROW) {
        // capture every variable of the parent used in the body, by value
        Arr *names = arr_new(8);
        collect_vars(fd->body, names);
        for (int i = 0; i < fd->nparams; i++) arr_del(names, v_str(fd->params[i].name));
        arr_del(names, v_str(str_intern("this")));
        fd->nuses = 0;
        fd->uses = xmalloc(sizeof(Str *) * (names->count + 1));
        fd->use_byref = xcalloc(names->count + 1, sizeof(bool));
        ARR_FOREACH(names, i, bk) {
            bk->key->rc++;
            fd->uses[fd->nuses++] = bk->key;
        }
        decref(v_arr(names));
    }
    for (int i = 0; i < fd->nuses; i++) {
        if (fd->use_byref[i]) {
            op1(C, OP_LV_LOCAL, slot_of(C, fd->uses[i]));
            op1(C, OP_REF_LV, 0);
        } else
            op1(C, OP_LOADQ, slot_of(C, fd->uses[i]));
    }
    Func *f = compile_func(C, fd, C->klass, C->cls);
    op2(C, OP_CLOSURE, add_const(C, v_ptr(f)), fd->nuses);
}

static void collect_vars(Node *n, Arr *out) {
    if (!n) return;
    if (n->kind == N_VAR) {
        arr_set_str(out, n->s, v_int(1));
        return;
    }
    if (n->kind == N_CLOSURE) {
        FuncDecl *fd = n->fn;
        if (fd->flags & F_ARROW) {
            Arr *inner = arr_new(8);
            collect_vars(fd->body, inner);
            for (int i = 0; i < fd->nparams; i++) arr_del(inner, v_str(fd->params[i].name));
            ARR_FOREACH(inner, i, bk) arr_set_str(out, bk->key, v_int(1));
            decref(v_arr(inner));
        } else
            for (int i = 0; i < fd->nuses; i++) arr_set_str(out, fd->uses[i], v_int(1));
        return;
    }
    collect_vars(n->a, out);
    collect_vars(n->b, out);
    collect_vars(n->c, out);
    collect_vars(n->d, out);
    for (int i = 0; i < n->k.n; i++) collect_vars(n->k.v[i], out);
    for (int i = 0; i < n->k2.n; i++) collect_vars(n->k2.v[i], out);
    for (int i = 0; i < n->k3.n; i++) collect_vars(n->k3.v[i], out);
}

static void c_call(Comp *C, Node *n) {
    if (n->a->kind == N_NAME) {
        Str *name = n->a->s;
        const char *s = name->data;
        if (n->flags & 0x100) { // strlen(...)
            op1(C, OP_CONST, str_const(C, name));
            op0(C, OP_MKCLOSURE);
            return;
        }
        // functions that need the compiler
        if (!strcasecmp(s, "func_get_args") && !n->k.n) {
            op0(C, OP_FUNC_ARGS);
            return;
        }
        if (!strcasecmp(s, "func_num_args") && !n->k.n) {
            op0(C, OP_FUNC_NUM_ARGS);
            return;
        }
        if (!strcasecmp(s, "get_called_class") && !n->k.n) {
            op0(C, OP_CALLED_CLASS);
            return;
        }
        if (!strcasecmp(s, "get_defined_vars") && !n->k.n) {
            op0(C, OP_GET_DEFINED_VARS);
            return;
        }
        if (!strcasecmp(s, "compact")) {
            // make sure the named variables have slots
            for (int i = 0; i < n->k.n; i++) {
                Node *a = n->k.v[i];
                if (a->kind == N_LIT && a->val.t == T_STR) slot_of(C, a->val.s);
                c_expr(C, a);
            }
            op1(C, OP_COMPACT, n->k.n);
            return;
        }
        if (!strcasecmp(s, "extract") && n->k.n == 1) {
            c_expr(C, n->k.v[0]);
            op0(C, OP_EXTRACT);
            return;
        }
        uint32_t mask = 0;
        bool rest = false;
        Str *l = str_lower(name);
        Value *fv = arr_get_str(C->vm->functions, l);
        if (fv && ((Func *)fv->p)->native) {
            Func *f = fv->p;
            mask = f->byref_mask;
            rest = f->byref_rest;
        } else if (fv) {
            Func *f = fv->p;
            for (int i = 0; i < f->nparams && i < 32; i++)
                if (f->params[i].byref) {
                    mask |= 1u << i;
                    if (f->params[i].variadic) rest = true;
                }
        } else if (g_func_decls && (fv = arr_get_str(g_func_decls, l))) {
            mask = decl_mask(fv->p, &rest);
        }
        decref(v_str(l));
        int argc = c_args(C, n, mask, rest);
        op3(C, OP_CALL, str_const(C, name), argc, C->ncache++);
        return;
    }
    if (n->flags & 0x100) {
        c_expr(C, n->a);
        op0(C, OP_MKCLOSURE);
        return;
    }
    c_expr(C, n->a);
    int argc = c_args(C, n, 0, false);
    op1(C, OP_CALL_DYN, argc);
}

static void c_mcall(Comp *C, Node *n) {
    c_expr(C, n->a);
    int ns = -1;
    if (n->flags & 1) ns = jump(C, OP_NULLSAFE);
    if (n->k2.n == 0 && (n->flags & 0x100)) {
        // $obj->method(...): [obj, 'method'] as a closure
        if (n->s) op1(C, OP_CONST, str_const(C, n->s));
        else c_expr(C, n->b);
        op1(C, OP_ARR_NEW, 2);
        op0(C, OP_SWAP);
        // stack: obj arr name -> build [obj, name]
        cerr(C, "first-class method callables are not supported");
    }
    uint32_t mask = 0;
    if (n->s && g_method_byref) {
        Str *l = str_lower(n->s);
        Value *m = arr_get_str(g_method_byref, l);
        if (m) mask = (uint32_t)m->i;
        decref(v_str(l));
    }
    if (n->s) {
        int argc = c_args(C, n, mask, false);
        op2(C, OP_CALL_M, str_const(C, n->s), argc);
    } else {
        c_expr(C, n->b);
        int argc = c_args(C, n, 0, false);
        op1(C, OP_CALL_MX, argc);
    }
    if (ns >= 0) patch_here(C, ns);
}

static void c_magic(Comp *C, Node *n) {
    switch (n->op) {
    case 1: op1(C, OP_INT, n->line); return;
    case 2: op1(C, OP_CONST, cstr_const(C, C->file)); return;
    case 3: {
        char *d = strdup(C->file);
        char *sl = strrchr(d, '/');
        if (sl && sl != d) *sl = 0;
        else if (sl) d[1] = 0;
        else strcpy(d, ".");
        op1(C, OP_CONST, cstr_const(C, d));
        free(d);
        return;
    }
    case 4: op1(C, OP_CONST, add_const(C, v_str(func_display_name(C)))); return;
    case 5: op1(C, OP_CONST, cstr_const(C, C->klass ? C->klass->name->data : "")); return;
    case 6: {
        Str *f = func_display_name(C);
        Str *m = C->klass && !(C->f->flags & F_CLOSURE) ? str_fmt("%s::%s", C->klass->name->data, f->data) : (f->rc++, f);
        decref(v_str(f));
        op1(C, OP_CONST, add_const(C, v_str(m)));
        return;
    }
    default: op1(C, OP_CONST, cstr_const(C, "")); return;
    }
}

static void c_isset_one(Comp *C, Node *x) {
    if (is_this(x)) {
        op0(C, OP_TRUE);
        return;
    }
    if (x->kind == N_PROP && x->s) {
        // isset($o->p) asks __isset and never calls __get
        c_quiet(C, x->a);
        int ns = jump(C, OP_NULLSAFE);
        op1(C, OP_ISSET_PROP, str_const(C, x->s));
        patch_here(C, ns);
        op0(C, OP_ISSET);
        return;
    }
    c_quiet(C, x);
    op0(C, OP_ISSET);
}

static void c_expr(Comp *C, Node *n) {
    int save_line = C->line;
    C->line = n->line;
    switch (n->kind) {
    case N_LIT:
        switch (n->val.t) {
        case T_NULL: op0(C, OP_NULL); break;
        case T_BOOL: op0(C, n->val.b ? OP_TRUE : OP_FALSE); break;
        case T_INT:
            if (n->val.i >= INT32_MIN && n->val.i <= INT32_MAX) op1(C, OP_INT, (int32_t)n->val.i);
            else op1(C, OP_CONST, add_const(C, n->val));
            break;
        default: incref(n->val); op1(C, OP_CONST, add_const(C, n->val)); break;
        }
        break;
    case N_INTERP:
        for (int i = 0; i < n->k.n; i++) c_expr(C, n->k.v[i]);
        if (n->k.n == 0) op1(C, OP_CONST, cstr_const(C, ""));
        else op1(C, OP_ROPE, n->k.n);
        break;
    case N_VAR:
        if (is_this(n)) op0(C, OP_THIS);
        else op1(C, OP_LOAD, slot_of(C, n->s));
        break;
    case N_VARVAR:
        c_expr(C, n->a);
        op0(C, OP_LOAD_VV);
        break;
    case N_ARRAY:
        if (const_node(n)) {
            op1(C, OP_CONST, add_const(C, const_value(n)));
            break;
        }
        op1(C, OP_ARR_NEW, n->k.n);
        for (int i = 0; i < n->k.n; i++) {
            Node *it = n->k.v[i];
            if (!it) cerr(C, "Cannot use empty array elements in arrays");
            if (it->flags == 2) {
                c_expr(C, it->b);
                op0(C, OP_ARR_SPREAD);
                continue;
            }
            if (it->a) c_expr(C, it->a);
            if (it->flags == 1 && lvalue_node(it->b)) {
                int k = c_lv(C, it->b);
                op1(C, OP_REF_LV, k);
                op0(C, it->a ? OP_ARR_SET_REF : OP_ARR_PUSH_REF);
            } else {
                c_expr(C, it->b);
                op0(C, it->a ? OP_ARR_SET : OP_ARR_PUSH);
            }
        }
        break;
    case N_LIST: cerr(C, "Cannot use list() outside an assignment");
    case N_DIM:
        if (!n->b) cerr(C, "Cannot use [] for reading");
        c_expr(C, n->a);
        c_expr(C, n->b);
        op0(C, OP_DIM);
        break;
    case N_PROP: {
        c_expr(C, n->a);
        int ns = -1;
        if (n->flags & 1) ns = jump(C, OP_NULLSAFE);
        if (n->s) op1(C, OP_PROP, str_const(C, n->s));
        else {
            c_expr(C, n->b);
            op0(C, OP_PROPX);
        }
        if (ns >= 0) patch_here(C, ns);
        break;
    }
    case N_SPROP: {
        int cls = class_operand(C, n->a);
        op2(C, OP_SPROP, cls, str_const(C, n->s));
        break;
    }
    case N_CCONST: {
        if (str_eqc(n->s, "class") && n->a->kind == N_NAME && strcasecmp(n->a->s->data, "self") &&
            strcasecmp(n->a->s->data, "static") && strcasecmp(n->a->s->data, "parent")) {
            op1(C, OP_CONST, str_const(C, n->a->val.t == T_STR ? n->a->val.s : n->a->s));
            break;
        }
        int cls = class_operand(C, n->a);
        op2(C, OP_CCONST, cls, str_const(C, n->s));
        break;
    }
    case N_CONST: op2(C, OP_CONSTANT, str_const(C, n->s), C->ncache++); break;
    case N_MAGIC: c_magic(C, n); break;
    case N_CALL: c_call(C, n); break;
    case N_MCALL: c_mcall(C, n); break;
    case N_SCALL: {
        int cls = class_operand(C, n->a);
        if (!n->s) cerr(C, "dynamic static method names are not supported");
        uint32_t mask = 0;
        if (g_method_byref) {
            Str *l = str_lower(n->s);
            Value *m = arr_get_str(g_method_byref, l);
            if (m) mask = (uint32_t)m->i;
            decref(v_str(l));
        }
        int argc = c_args(C, n, mask, false);
        op3(C, OP_CALL_S, cls, str_const(C, n->s), argc);
        break;
    }
    case N_NEW: {
        int cls = class_operand(C, n->a);
        int argc = c_args(C, n, 0, false);
        op2(C, OP_NEW, cls, argc);
        break;
    }
    case N_BIN:
        c_expr(C, n->a);
        c_expr(C, n->b);
        op0(C, bin_opcode(n->op));
        break;
    case N_AND:
    case N_OR: {
        c_expr(C, n->a);
        int j1 = jump(C, n->kind == N_AND ? OP_JZ : OP_JNZ);
        c_expr(C, n->b);
        op0(C, OP_BOOL);
        int j2 = jump(C, OP_JMP);
        patch_here(C, j1);
        op0(C, n->kind == N_AND ? OP_FALSE : OP_TRUE);
        patch_here(C, j2);
        break;
    }
    case N_XOR:
        c_expr(C, n->a);
        op0(C, OP_BOOL);
        c_expr(C, n->b);
        op0(C, OP_BOOL);
        op0(C, OP_NIDENT);
        break;
    case N_COALESCE: {
        c_quiet(C, n->a);
        int j = jump(C, OP_JNN_KEEP);
        c_expr(C, n->b);
        patch_here(C, j);
        break;
    }
    case N_TERNARY:
        if (n->b) {
            c_expr(C, n->a);
            int j1 = jump(C, OP_JZ);
            c_expr(C, n->b);
            int j2 = jump(C, OP_JMP);
            patch_here(C, j1);
            c_expr(C, n->c);
            patch_here(C, j2);
        } else {
            c_expr(C, n->a);
            int j = jump(C, OP_JNZ_KEEP);
            c_expr(C, n->c);
            patch_here(C, j);
        }
        break;
    case N_UNARY:
        c_expr(C, n->a);
        op0(C, n->op == '!' ? OP_NOT : n->op == '-' ? OP_NEG : n->op == '+' ? OP_PLUS : OP_BNOT);
        break;
    case N_CAST:
        c_expr(C, n->a);
        op1(C, OP_CAST, n->op);
        break;
    case N_ASSIGN:
        c_expr(C, n->b);
        c_assign_top(C, n->a);
        break;
    case N_ASSIGN_OP:
        if (n->op == TK_COALESCE) {
            c_quiet(C, n->a);
            int j = jump(C, OP_JNN_KEEP);
            c_expr(C, n->b);
            c_assign_top(C, n->a);
            patch_here(C, j);
            break;
        }
        c_expr(C, n->b);
        {
            int k = c_lv(C, n->a);
            op2(C, OP_ASSIGNOP_LV, bin_opcode(n->op), k);
        }
        break;
    case N_ASSIGN_REF:
        if (lvalue_node(n->b)) {
            int k = c_lv(C, n->b);
            op1(C, OP_REF_LV, k);
            int k2 = c_lv(C, n->a);
            op1(C, OP_ASSIGNREF_LV, k2);
        } else {
            c_expr(C, n->b);
            c_assign_top(C, n->a);
        }
        break;
    case N_INCDEC: {
        int k = c_lv(C, n->a);
        op2(C, OP_INCDEC_LV, (n->flags ? 2 : 0) + (n->op == '-'), k);
        break;
    }
    case N_ISSET: {
        if (n->k.n == 1) {
            c_isset_one(C, n->k.v[0]);
            break;
        }
        Patch f = {0};
        for (int i = 0; i < n->k.n; i++) {
            c_isset_one(C, n->k.v[i]);
            patch_add(&f, jump(C, OP_JZ));
        }
        op0(C, OP_TRUE);
        int j = jump(C, OP_JMP);
        patch_all(C, &f, C->ncode);
        op0(C, OP_FALSE);
        patch_here(C, j);
        break;
    }
    case N_EMPTY:
        c_quiet(C, n->a);
        op0(C, OP_EMPTY);
        break;
    case N_INSTANCEOF: {
        c_expr(C, n->a);
        int cls = class_operand(C, n->b);
        op1(C, OP_INSTANCEOF, cls);
        break;
    }
    case N_CLOSURE: c_closure(C, n); break;
    case N_MATCH: {
        c_expr(C, n->a);
        int t = hidden_slot(C);
        op1(C, OP_STORE, t);
        Patch *bodies = xcalloc(n->k.n, sizeof(Patch));
        int def = -1;
        for (int i = 0; i < n->k.n; i++) {
            Node *arm = n->k.v[i];
            if (arm->flags) {
                def = i;
                continue;
            }
            for (int j = 0; j < arm->k.n; j++) {
                op1(C, OP_LOAD, t);
                c_expr(C, arm->k.v[j]);
                op0(C, OP_IDENT);
                patch_add(&bodies[i], jump(C, OP_JNZ));
            }
        }
        if (def >= 0) patch_add(&bodies[def], jump(C, OP_JMP));
        else {
            op1(C, OP_LOAD, t);
            op0(C, OP_MATCH_ERR);
        }
        Patch end = {0};
        for (int i = 0; i < n->k.n; i++) {
            patch_all(C, &bodies[i], C->ncode);
            c_expr(C, n->k.v[i]->b);
            patch_add(&end, jump(C, OP_JMP));
        }
        patch_all(C, &end, C->ncode);
        free(bodies);
        break;
    }
    case N_PRINT:
        c_expr(C, n->a);
        op0(C, OP_ECHO);
        op1(C, OP_INT, 1);
        break;
    case N_EXIT:
        if (n->a) c_expr(C, n->a);
        else op0(C, OP_NULL);
        op0(C, OP_EXIT);
        op0(C, OP_NULL);
        break;
    case N_CLONE:
        c_expr(C, n->a);
        op0(C, OP_CLONE);
        break;
    case N_THROW:
        c_expr(C, n->a);
        op0(C, OP_THROW);
        op0(C, OP_NULL);
        break;
    case N_SILENCE:
        op1(C, OP_SILENCE, 1);
        c_expr(C, n->a);
        op1(C, OP_SILENCE, 0);
        break;
    case N_INCLUDE:
        c_expr(C, n->a);
        op1(C, OP_INCLUDE, n->op);
        break;
    case N_YIELD:
        C->generator = true;
        if (n->a) c_expr(C, n->a);
        else op0(C, OP_NULL);
        if (n->b) c_expr(C, n->b);
        op1(C, OP_YIELD, n->b != NULL);
        break;
    case N_YIELD_FROM:
        C->generator = true;
        c_expr(C, n->a);
        op0(C, OP_YIELD_FROM);
        break;
    case N_SPREAD: cerr(C, "Spread operator is not allowed here");
    case N_NAME: cerr(C, "unexpected class name");
    default: cerr(C, "cannot compile expression (kind %d)", n->kind);
    }
    C->line = save_line;
}

// fetches without warnings: for isset, empty and ??
static void c_quiet(Comp *C, Node *n) {
    int save = C->line;
    C->line = n->line;
    switch (n->kind) {
    case N_VAR:
        if (is_this(n)) op0(C, OP_THIS);
        else op1(C, OP_LOADQ, slot_of(C, n->s));
        break;
    case N_VARVAR:
        c_expr(C, n->a);
        op0(C, OP_LOAD_VVQ);
        break;
    case N_DIM:
        if (!n->b) cerr(C, "Cannot use [] for reading");
        c_quiet(C, n->a);
        c_expr(C, n->b);
        op0(C, OP_DIMQ);
        break;
    case N_PROP: {
        c_quiet(C, n->a);
        int ns = jump(C, OP_NULLSAFE);
        if (n->s) op1(C, OP_PROPQ, str_const(C, n->s));
        else {
            c_expr(C, n->b);
            op0(C, OP_PROPXQ);
        }
        patch_here(C, ns);
        break;
    }
    case N_SPROP: {
        int cls = class_operand(C, n->a);
        op2(C, OP_SPROPQ, cls, str_const(C, n->s));
        break;
    }
    default: c_expr(C, n);
    }
    C->line = save;
}

// --- statements ---------------------------------------------------------------------------------

static void c_block(Comp *C, Node *n) {
    if (!n) return;
    if (n->kind == N_BLOCK)
        for (int i = 0; i < n->k.n; i++) c_stmt(C, n->k.v[i]);
    else
        c_stmt(C, n);
}

static void loop_push(Comp *C, Loop *l, bool sw) {
    memset(l, 0, sizeof(*l));
    l->is_switch = sw;
    l->prev = C->loop;
    C->loop = l;
}

static void c_foreach(Comp *C, Node *n) {
    int it = hidden_slot(C);
    bool byref = n->flags & 1;
    if (byref && lvalue_node(n->a)) {
        int k = c_lv(C, n->a);
        op2(C, OP_ITER_INIT_REF, it, k);
    } else {
        c_expr(C, n->a);
        op1(C, OP_ITER_INIT, it);
    }
    Loop l;
    loop_push(C, &l, false);
    int top = C->ncode;
    op3(C, OP_ITER_NEXT, it, -1, (n->b ? 1 : 0) | (byref ? 2 : 0));
    int exit_at = C->ncode - 2;
    if (n->b) {
        c_assign_top(C, n->b);
        op0(C, OP_POP);
    }
    if (byref) {
        int k = c_lv(C, n->c);
        op1(C, OP_ASSIGNREF_LV, k);
        op0(C, OP_POP);
    } else {
        c_assign_top(C, n->c);
        op0(C, OP_POP);
    }
    c_block(C, n->d);
    patch_all(C, &l.cont, C->ncode);
    op1(C, OP_JMP, top);
    C->code[exit_at] = C->ncode;
    patch_all(C, &l.brk, C->ncode);
    op1(C, OP_ITER_FREE, it);
    C->loop = l.prev;
}

static void c_try(Comp *C, Node *n) {
    int start = C->ncode;
    TryFin tf = {0};
    bool has_fin = n->c != NULL;
    if (has_fin) {
        tf.st = hidden_slot(C);
        tf.val = hidden_slot(C);
        tf.prev = C->fin;
        C->fin = &tf;
    }
    c_block(C, n->a);
    int end = C->ncode;
    Patch to_end = {0};
    patch_add(&to_end, jump(C, OP_JMP));
    int dispatch = C->ncode;
    int nlocals_dummy = 0;
    (void)nlocals_dummy;
    if (n->k.n) {
        for (int i = 0; i < n->k.n; i++) {
            Node *c = n->k.v[i];
            int slot = c->s ? slot_of(C, c->s) : -1;
            Patch next = {0};
            Patch matched = {0};
            for (int j = 0; j < c->k.n; j++) {
                // CATCH cls slot t: on a match, falls through
                int last = j == c->k.n - 1;
                op3(C, OP_CATCH, str_const(C, c->k.v[j]->s), slot, -1);
                int miss = C->ncode - 1;
                if (!last) {
                    patch_add(&matched, jump(C, OP_JMP));
                    C->code[miss] = C->ncode;
                } else
                    patch_add(&next, miss);
            }
            patch_all(C, &matched, C->ncode);
            c_block(C, c->b);
            patch_add(&to_end, jump(C, OP_JMP));
            patch_all(C, &next, C->ncode);
        }
        op0(C, OP_RETHROW);
    }
    int catch_end = C->ncode;
    // handlers: the try body goes to the catches; everything goes to finally
    Comp *c = C;
    if (n->k.n) {
        c->handlers = xrealloc(c->handlers, sizeof(Handler) * (c->nhandlers + 1));
        c->handlers[c->nhandlers++] = (Handler){start, end, dispatch, 0};
    }
    if (has_fin) {
        C->fin = tf.prev;
        int exc_entry = C->ncode;
        op2(C, OP_FIN_EXC, tf.st, tf.val);
        int j = jump(C, OP_JMP);
        c->handlers = xrealloc(c->handlers, sizeof(Handler) * (c->nhandlers + 1));
        c->handlers[c->nhandlers++] = (Handler){start, catch_end, exc_entry, 0};
        patch_all(C, &to_end, C->ncode);
        op1(C, OP_FIN_CLEAR, tf.st);
        int fin_start = C->ncode;
        patch_here(C, j);
        patch_all(C, &tf.to_fin, fin_start);
        c_block(C, n->c);
        if (C->fin) {
            emit(C, OP_FIN_END);
            emit(C, tf.st);
            emit(C, tf.val);
            emit(C, C->fin->st);
            emit(C, C->fin->val);
            emit(C, -1);
            patch_add(&C->fin->to_fin, C->ncode - 1);
        } else {
            emit(C, OP_FIN_END);
            emit(C, tf.st);
            emit(C, tf.val);
            emit(C, -1);
            emit(C, -1);
            emit(C, -1);
        }
    } else {
        patch_all(C, &to_end, C->ncode);
    }
}

static void c_return(Comp *C, Node *value) {
    if (value) c_expr(C, value);
    else op0(C, OP_NULL);
    if (C->f->flags & F_RET_FLOAT) op0(C, OP_TOFLOAT);
    if (C->fin) {
        op2(C, OP_FIN_RET, C->fin->st, C->fin->val);
        patch_add(&C->fin->to_fin, jump(C, OP_JMP));
        return;
    }
    op0(C, OP_RET);
}

static void c_stmt(Comp *C, Node *n) {
    if (!n) return;
    C->line = n->line;
    switch (n->kind) {
    case N_NOP: break;
    case N_BLOCK: c_block(C, n); break;
    case N_ECHO:
        for (int i = 0; i < n->k.n; i++) {
            c_expr(C, n->k.v[i]);
            op0(C, OP_ECHO);
        }
        break;
    case N_HTML:
        op1(C, OP_CONST, str_const(C, n->s));
        op0(C, OP_ECHO);
        break;
    case N_EXPR: {
        Node *e = n->a;
        if (e->kind == N_ASSIGN && e->a->kind == N_VAR && !is_this(e->a)) {
            c_expr(C, e->b);
            op1(C, OP_STORE, slot_of(C, e->a->s));
            break;
        }
        if (e->kind == N_INCDEC && e->a->kind == N_VAR && !is_this(e->a)) {
            op1(C, e->op == '+' ? OP_INCL : OP_DECL, slot_of(C, e->a->s));
            break;
        }
        c_expr(C, e);
        op0(C, OP_POP);
        break;
    }
    case N_IF: {
        c_expr(C, n->a);
        int j = jump(C, OP_JZ);
        c_block(C, n->b);
        if (n->c) {
            int j2 = jump(C, OP_JMP);
            patch_here(C, j);
            c_block(C, n->c);
            patch_here(C, j2);
        } else
            patch_here(C, j);
        break;
    }
    case N_WHILE: {
        Loop l;
        loop_push(C, &l, false);
        int top = C->ncode;
        c_expr(C, n->a);
        patch_add(&l.brk, jump(C, OP_JZ));
        c_block(C, n->b);
        patch_all(C, &l.cont, top);
        op1(C, OP_JMP, top);
        patch_all(C, &l.brk, C->ncode);
        C->loop = l.prev;
        break;
    }
    case N_DOWHILE: {
        Loop l;
        loop_push(C, &l, false);
        int top = C->ncode;
        c_block(C, n->a);
        patch_all(C, &l.cont, C->ncode);
        c_expr(C, n->b);
        op1(C, OP_JNZ, top);
        patch_all(C, &l.brk, C->ncode);
        C->loop = l.prev;
        break;
    }
    case N_FOR: {
        for (int i = 0; i < n->k.n; i++) {
            c_expr(C, n->k.v[i]);
            op0(C, OP_POP);
        }
        Loop l;
        loop_push(C, &l, false);
        int top = C->ncode;
        for (int i = 0; i < n->k2.n; i++) {
            c_expr(C, n->k2.v[i]);
            if (i < n->k2.n - 1) op0(C, OP_POP);
        }
        if (n->k2.n) patch_add(&l.brk, jump(C, OP_JZ));
        c_block(C, n->a);
        patch_all(C, &l.cont, C->ncode);
        for (int i = 0; i < n->k3.n; i++) {
            Node *e = n->k3.v[i];
            if (e->kind == N_INCDEC && e->a->kind == N_VAR && !is_this(e->a)) {
                op1(C, e->op == '+' ? OP_INCL : OP_DECL, slot_of(C, e->a->s));
                continue;
            }
            c_expr(C, e);
            op0(C, OP_POP);
        }
        op1(C, OP_JMP, top);
        patch_all(C, &l.brk, C->ncode);
        C->loop = l.prev;
        break;
    }
    case N_FOREACH: c_foreach(C, n); break;
    case N_SWITCH: {
        c_expr(C, n->a);
        int t = hidden_slot(C);
        op1(C, OP_STORE, t);
        Loop l;
        loop_push(C, &l, true);
        int *jumps = xcalloc(n->k.n, sizeof(int));
        int def = -1;
        for (int i = 0; i < n->k.n; i++) {
            Node *c = n->k.v[i];
            if (c->flags) {
                def = i;
                continue;
            }
            op1(C, OP_LOAD, t);
            c_expr(C, c->a);
            op0(C, OP_EQ);
            jumps[i] = jump(C, OP_JNZ);
        }
        int jd = jump(C, OP_JMP);
        for (int i = 0; i < n->k.n; i++) {
            if (i == def) C->code[jd] = C->ncode;
            else patch_here(C, jumps[i]);
            Node *c = n->k.v[i];
            for (int j = 0; j < c->k.n; j++) c_stmt(C, c->k.v[j]);
        }
        if (def < 0) patch_here(C, jd);
        patch_all(C, &l.brk, C->ncode);
        patch_all(C, &l.cont, C->ncode);
        free(jumps);
        C->loop = l.prev;
        break;
    }
    case N_BREAK:
    case N_CONTINUE: {
        Loop *l = C->loop;
        for (int i = 1; i < n->op && l; i++) l = l->prev;
        if (!l) cerr(C, "'%s' not in the 'loop' or 'switch' context", n->kind == N_BREAK ? "break" : "continue");
        int j = jump(C, OP_JMP);
        if (n->kind == N_BREAK || l->is_switch) patch_add(&l->brk, j);
        else patch_add(&l->cont, j);
        break;
    }
    case N_RETURN: c_return(C, n->a); break;
    case N_FUNCDECL: {
        Func *f = compile_func(C, n->fn, NULL, NULL);
        Str *l = str_lower(f->name);
        if (arr_get_str(C->vm->functions, l)) {
            Value *e = arr_get_str(C->vm->functions, l);
            Func *old = e->p;
            if (!old->native) cerr(C, "Cannot redeclare %s()", f->name->data);
            cerr(C, "Cannot redeclare %s()", f->name->data);
        }
        arr_set_str(C->vm->functions, l, v_ptr(f));
        decref(v_str(l));
        break;
    }
    case N_CLASSDECL: compile_class(C, n->cls); break;
    case N_TRY: c_try(C, n); break;
    case N_GLOBAL:
        for (int i = 0; i < n->k.n; i++) op2(C, OP_GLOBAL, slot_of(C, n->k.v[i]->s), str_const(C, n->k.v[i]->s));
        break;
    case N_STATIC:
        for (int i = 0; i < n->k.n; i++) {
            Node *v = n->k.v[i];
            int slot = slot_of(C, v->s);
            int idx = C->nstatics++;
            op3(C, OP_STATIC_BIND, slot, idx, -1);
            int j = C->ncode - 1;
            if (v->a) c_expr(C, v->a);
            else op0(C, OP_NULL);
            op2(C, OP_STATIC_INIT, slot, idx);
            patch_here(C, j);
        }
        break;
    case N_UNSET:
        for (int i = 0; i < n->k.n; i++) {
            Node *x = n->k.v[i];
            if (x->kind == N_VAR) {
                if (is_this(x)) cerr(C, "Cannot unset $this");
                op1(C, OP_UNSET_LOCAL, slot_of(C, x->s));
            } else if (x->kind == N_DIM && x->b) {
                int total = lv_base_ok(x->a) ? lv_keys(C, x->a) : (c_expr(C, x->a), 1);
                c_expr(C, x->b);
                total++;
                int idx = 0;
                if (lv_base_ok(x->a)) lv_path(C, x->a, &idx, total);
                else op1(C, OP_LV_TMP, total - idx++);
                op2(C, OP_UNSET_DIM, total - idx, total);
            } else if (x->kind == N_PROP && x->s) {
                int total = lv_base_ok(x->a) ? lv_keys(C, x->a) : (c_expr(C, x->a), 1);
                int idx = 0;
                if (lv_base_ok(x->a)) lv_path(C, x->a, &idx, total);
                else op1(C, OP_LV_TMP, total - idx++);
                op2(C, OP_UNSET_PROP, str_const(C, x->s), total);
            } else
                cerr(C, "Cannot unset this expression");
        }
        break;
    case N_CONSTDECL:
        for (int i = 0; i < n->k.n; i++) {
            c_expr(C, n->k.v[i]->a);
            op2(C, OP_DEFINE, str_const(C, n->k.v[i]->s), 1000);
        }
        break;
    case N_THROW:
        c_expr(C, n->a);
        op0(C, OP_THROW);
        break;
    default: cerr(C, "cannot compile statement (kind %d)", n->kind);
    }
}

// --- functions ----------------------------------------------------------------------------------

static Func *finish(Comp *C) {
    Func *f = C->f;
    f->code = C->code;
    f->lines = C->lines;
    f->ncode = C->ncode;
    f->consts = C->consts;
    f->nconsts = C->nconsts;
    f->handlers = C->handlers;
    f->nhandlers = C->nhandlers;
    f->nlocals = (int)C->names->count;
    f->local_names = xcalloc(f->nlocals + 1, sizeof(Str *));
    ARR_FOREACH(C->names, i, bk) {
        bk->key->rc++;
        f->local_names[bk->v.i] = bk->key;
    }
    f->nstatics = C->nstatics;
    f->statics = xcalloc(C->nstatics + 1, sizeof(Ref *));
    f->ncache = C->ncache;
    f->cache = xcalloc(C->ncache + 1, sizeof(void *));
    f->file = C->file;
    if (C->generator) f->flags |= F_GENERATOR;
    decref(v_arr(C->names));
    if (C->const_idx) decref(v_arr(C->const_idx));
    return f;
}

static void comp_init(Comp *C, Comp *parent, VM *vm, const char *file) {
    memset(C, 0, sizeof(*C));
    C->vm = vm;
    C->parent = parent;
    C->file = file;
    C->names = arr_new(16);
    if (parent) {
        C->jb = parent->jb;
    }
}

static Func *compile_func(Comp *parent, FuncDecl *fd, Class *klass, ClassDecl *cd) {
    Comp C;
    comp_init(&C, parent, parent->vm, parent->file);
    C.jb = parent->jb;
    C.klass = klass;
    C.cls = cd;
    C.line = fd->line;
    Func *f = xcalloc(1, sizeof(Func));
    f->name = fd->name;
    fd->name->rc++;
    f->flags = fd->flags;
    f->scope = klass;
    f->nparams = fd->nparams;
    f->params = fd->params;
    f->line = fd->line;
    f->nuses = fd->nuses;
    f->use_byref = fd->use_byref;
    C.f = f;
    f->nrequired = 0;
    for (int i = 0; i < fd->nparams; i++) {
        slot_of(&C, fd->params[i].name);
        if (!fd->params[i].has_default && !fd->params[i].variadic) f->nrequired = i + 1;
    }
    for (int i = 0; i < fd->nuses; i++) slot_of(&C, fd->uses[i]);
    // defaults
    for (int i = 0; i < fd->nparams; i++) {
        if (!fd->params[i].has_default) continue;
        op2(&C, OP_RECV_DEF, i, -1);
        int j = C.ncode - 1;
        c_expr(&C, fd->defaults[i]);
        op1(&C, OP_STORE, i);
        patch_here(&C, j);
    }
    for (int i = 0; i < fd->nparams; i++)
        if (fd->params[i].to_float && !fd->params[i].variadic) op1(&C, OP_COERCE_F, i);
    // constructor promotion
    for (int i = 0; i < fd->nparams; i++) {
        if (!fd->params[i].promote) continue;
        op1(&C, OP_LOAD, i);
        op0(&C, OP_LV_THIS);
        op1(&C, OP_LV_PROP, str_const(&C, fd->params[i].name));
        op1(&C, OP_ASSIGN_LV, 0);
        op0(&C, OP_POP);
    }
    if (!fd->body) {
        // abstract
        op0(&C, OP_RET_NULL);
    } else if (fd->flags & F_ARROW) {
        c_expr(&C, fd->body);
        if (fd->flags & F_RET_FLOAT) op0(&C, OP_TOFLOAT);
        op0(&C, OP_RET);
    } else {
        c_block(&C, fd->body);
        C.line = fd->line;
        op0(&C, OP_RET_NULL);
    }
    fd->compiled = f;
    return finish(&C);
}

// --- classes ------------------------------------------------------------------------------------

static Class *compile_class(Comp *C, ClassDecl *cd) {
    VM *vm = C->vm;
    Class *k = xcalloc(1, sizeof(Class));
    k->name = cd->name;
    cd->name->rc++;
    k->lname = str_lower(cd->name);
    if (arr_get_str(vm->classes, k->lname)) {
        C->line = cd->line;
        cerr(C, "Cannot declare class %s, because the name is already in use", cd->name->data);
    }
    k->parent_name = cd->parent;
    k->iface_names = cd->ifaces;
    k->niface_names = cd->nifaces;
    k->trait_names = cd->traits;
    k->ntraits = cd->ntraits;
    k->flags = cd->flags;
    k->backed = cd->backed;
    k->methods = arr_new(8);
    k->consts = arr_new(4);
    k->defaults = arr_new(4);
    k->sprops = arr_new(2);
    k->props = xcalloc(cd->nm + 1, sizeof(PropDecl));
    // the initializer: constants, property defaults, static properties, enum cases
    Comp I;
    comp_init(&I, C, vm, C->file);
    I.jb = C->jb;
    I.klass = k;
    I.cls = cd;
    I.line = cd->line;
    Func *init = xcalloc(1, sizeof(Func));
    init->name = str_c("{class init}");
    init->scope = k;
    I.f = init;
    for (int i = 0; i < cd->nm; i++) {
        MemberDecl *m = &cd->m[i];
        I.line = m->expr ? m->expr->line : cd->line;
        if (m->kind == 2) continue;
        if (m->expr) c_expr(&I, m->expr);
        else op0(&I, OP_NULL);
        // [value] -> stored by name: kind 0 const, 1 prop, 3 case; static props too
        int kind = m->kind == 1 && (m->flags & F_STATIC) ? 4 : m->kind;
        if (m->kind == 1) {
            PropDecl *pd = &k->props[k->nprops++];
            pd->name = m->name;
            pd->flags = m->flags;
            pd->has_default = m->expr != NULL;
        }
        if ((kind == 1 || kind == 4) && (m->flags & 0x40000)) op0(&I, OP_TOFLOAT);
        op2(&I, OP_DEFINE, str_const(&I, m->name), kind);
    }
    // promoted constructor parameters are properties
    for (int i = 0; i < cd->nm; i++) {
        MemberDecl *m = &cd->m[i];
        if (m->kind != 2 || strcasecmp(m->name->data, "__construct")) continue;
        for (int j = 0; j < m->fn->nparams; j++) {
            Param *p = &m->fn->params[j];
            if (!p->promote) continue;
            PropDecl *pd = xcalloc(1, sizeof(PropDecl));
            k->props = xrealloc(k->props, sizeof(PropDecl) * (k->nprops + 1));
            pd = &k->props[k->nprops++];
            pd->name = p->name;
            pd->flags = p->promote & (F_PRIVATE | F_PROTECTED);
            pd->has_default = 0;
            op0(&I, OP_NULL);
            op2(&I, OP_DEFINE, str_const(&I, p->name), 1);
        }
    }
    op0(&I, OP_RET_NULL);
    k->init = finish(&I);
    // register first so methods can refer to it
    arr_set_str(vm->classes, k->lname, v_ptr(k));
    for (int i = 0; i < cd->nm; i++) {
        MemberDecl *m = &cd->m[i];
        if (m->kind != 2) continue;
        Func *f = compile_func(C, m->fn, k, cd);
        f->scope = k;
        Str *l = str_lower(m->name);
        arr_set_str(k->methods, l, v_ptr(f));
        decref(v_str(l));
    }
    return k;
}

// records methods taking references, so calls can pass them
static void scan_decls(Node *prog) {
    if (!g_method_byref) g_method_byref = arr_new(16);
    if (!g_func_decls) g_func_decls = arr_new(16);
    for (int i = 0; i < prog->k.n; i++) {
        Node *n = prog->k.v[i];
        if (n->kind == N_FUNCDECL) {
            Str *l = str_lower(n->fn->name);
            arr_set_str(g_func_decls, l, v_ptr(n->fn));
            decref(v_str(l));
        }
        if (n->kind != N_CLASSDECL) continue;
        ClassDecl *cd = n->cls;
        for (int j = 0; j < cd->nm; j++) {
            if (cd->m[j].kind != 2) continue;
            bool rest;
            uint32_t mask = decl_mask(cd->m[j].fn, &rest);
            if (!mask) continue;
            Str *l = str_lower(cd->m[j].name);
            Value *old = arr_get_str(g_method_byref, l);
            arr_set_str(g_method_byref, l, v_int(mask | (old ? old->i : 0)));
            decref(v_str(l));
        }
    }
}

Func *compile_program(VM *vm, Node *prog, const char *file, char **err) {
    jmp_buf jb;
    Comp C;
    comp_init(&C, NULL, vm, file);
    C.jb = &jb;
    Func *f = xcalloc(1, sizeof(Func));
    f->name = str_c("{main}");
    C.f = f;
    if (setjmp(jb)) {
        *err = C.err;
        return NULL;
    }
    scan_decls(prog);
    c_block(&C, prog);
    op0(&C, OP_RET_NULL);
    return finish(&C);
}
