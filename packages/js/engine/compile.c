// The compiler: a syntax tree to bytecode.
//
// First a resolver walks the tree and builds the scopes, so the compiler
// knows which variables inner functions capture. Those live in heap
// environments (Env); every other variable gets a slot in the frame.

enum {
    OP_NOP,
    OP_UNDEF, OP_NULL, OP_TRUE, OP_FALSE, OP_EMPTY, OP_INT, OP_CONST,
    OP_POP, OP_DUP, OP_DUP2, OP_SWAP, OP_OVER, OP_ROT3, OP_ROT4,
    OP_GET_LOC, OP_PUT_LOC, OP_SET_LOC, OP_GET_LOC_CHK, OP_SET_LOC_CHK,
    OP_GET_ENV, OP_PUT_ENV, OP_SET_ENV, OP_GET_ENV_CHK, OP_SET_ENV_CHK,
    OP_GET_GLOBAL, OP_SET_GLOBAL, OP_TYPEOF_GLOBAL, OP_DEF_GLOBAL, OP_DEL_GLOBAL,
    OP_GET_PROP, OP_GET_PROP2, OP_SET_PROP, OP_GET_ELEM, OP_GET_ELEM2, OP_SET_ELEM, OP_DEL_ELEM,
    OP_GET_SUPER, OP_GET_SUPER_ELEM, OP_SET_SUPER,
    OP_THIS, OP_NEWTARGET, OP_CALLEE, OP_ARGUMENTS, OP_REST,
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_POW, OP_BAND, OP_BOR, OP_BXOR, OP_SHL, OP_SAR, OP_SHR,
    OP_EQ, OP_NE, OP_SEQ, OP_SNE, OP_LT, OP_LE, OP_GT, OP_GE, OP_INSTANCEOF, OP_IN, OP_PRIVATE_IN,
    OP_NEG, OP_PLUS, OP_NOT, OP_BNOT, OP_TYPEOF, OP_INC, OP_DEC, OP_TOSTR, OP_TOKEY,
    OP_JMP, OP_JF, OP_JT, OP_JF_KEEP, OP_JT_KEEP, OP_JNN_KEEP, OP_JNULLISH, OP_JNOT_UNDEF,
    OP_CALL, OP_NEW, OP_CALL_ARR, OP_NEW_ARR, OP_SUPER_CALL, OP_SUPER_CALL_ARR,
    OP_RETURN, OP_RETURN_UNDEF, OP_CTOR_RET,
    OP_CLOSURE, OP_CLASS, OP_METHOD, OP_SET_FIELDS, OP_CALL_INIT, OP_INIT_FIELDS,
    OP_OBJECT, OP_ARRAY, OP_APPEND, OP_APPEND_SPREAD, OP_APPEND_HOLE,
    OP_DEF_FIELD, OP_DEF_ELEM, OP_COPY_PROPS, OP_REST_PROPS, OP_SET_PROTO_LIT,
    OP_THROW, OP_TRY, OP_END_TRY, OP_THROW_ERR,
    OP_PUSH_ENV, OP_POP_ENV, OP_COPY_ENV,
    OP_GET_ITER, OP_GET_ASYNC_ITER, OP_FOR_OF, OP_ITER_CLOSE, OP_ITER_CALL_NEXT, OP_ITER_RESULT,
    OP_ITER_VALUE, OP_ITER_REST, OP_ITER_CLOSE_IF,
    OP_FOR_IN, OP_FOR_IN_NEXT,
    OP_YIELD, OP_AWAIT, OP_YIELD_STAR_NEXT, OP_ASYNC_YIELD_FIX,
    OP_REGEXP, OP_DEBUGGER, OP_REQ_COERCIBLE, OP_IMPORT, OP_TEMPLATE, OP_SET_NAME,
    OP__COUNT
};

static const char *const op_names[] = {
    "nop", "undef", "null", "true", "false", "empty", "int", "const", "pop", "dup", "dup2", "swap", "over",
    "rot3", "rot4", "get_loc", "put_loc", "set_loc", "get_loc_chk", "set_loc_chk", "get_env", "put_env",
    "set_env", "get_env_chk", "set_env_chk", "get_global", "set_global", "typeof_global", "def_global",
    "del_global", "get_prop", "get_prop2", "set_prop", "get_elem", "get_elem2", "set_elem", "del_elem",
    "get_super", "get_super_elem", "set_super", "this", "newtarget", "callee", "arguments", "rest", "add", "sub",
    "mul", "div", "mod", "pow", "band", "bor", "bxor", "shl", "sar", "shr", "eq", "ne", "seq", "sne", "lt", "le",
    "gt", "ge", "instanceof", "in", "private_in", "neg", "plus", "not", "bnot", "typeof", "inc", "dec", "tostr",
    "tokey", "jmp", "jf", "jt", "jf_keep", "jt_keep", "jnn_keep", "jnullish", "jnot_undef", "call", "new",
    "call_arr", "new_arr", "super_call", "super_call_arr", "return", "return_undef", "ctor_ret", "closure",
    "class", "method", "set_fields", "call_init", "init_fields", "object", "array", "append", "append_spread",
    "append_hole", "def_field", "def_elem", "copy_props", "rest_props", "set_proto_lit", "throw", "try",
    "end_try", "throw_err", "push_env", "pop_env", "copy_env", "get_iter", "get_async_iter", "for_of",
    "iter_close", "iter_call_next", "iter_result", "iter_value", "iter_rest", "iter_close_if", "for_in",
    "for_in_next", "yield", "await", "yield_star_next", "async_yield_fix", "regexp", "debugger",
    "req_coercible", "import", "template", "set_name",
};

// operand layout of each op, for the disassembler: letters are
// u=u16 U=u32 i=i32 b=u8
static const char *op_operands(int op) {
    switch (op) {
    case OP_INT: return "i";
    case OP_CONST: case OP_GET_GLOBAL: case OP_SET_GLOBAL: case OP_TYPEOF_GLOBAL: case OP_DEF_GLOBAL:
    case OP_DEL_GLOBAL: case OP_GET_PROP: case OP_GET_PROP2: case OP_SET_PROP: case OP_GET_SUPER:
    case OP_SET_SUPER: case OP_CLOSURE: case OP_DEF_FIELD: case OP_SET_NAME:
        return "U";
    case OP_GET_LOC: case OP_PUT_LOC: case OP_SET_LOC: case OP_REST: case OP_CALL: case OP_NEW:
    case OP_SUPER_CALL: case OP_REST_PROPS: case OP_PUSH_ENV: case OP_ITER_CLOSE: case OP_ITER_CALL_NEXT:
    case OP_ITER_VALUE: case OP_ITER_REST: case OP_ITER_CLOSE_IF: case OP_TEMPLATE:
        return "u";
    case OP_GET_LOC_CHK: case OP_SET_LOC_CHK: return "uU";
    case OP_GET_ENV: case OP_PUT_ENV: case OP_SET_ENV: return "uu";
    case OP_GET_ENV_CHK: case OP_SET_ENV_CHK: return "uuU";
    case OP_JMP: case OP_JF: case OP_JT: case OP_JF_KEEP: case OP_JT_KEEP: case OP_JNN_KEEP: case OP_JNOT_UNDEF:
    case OP_ITER_RESULT:
        return "i";
    case OP_JNULLISH: return "bi";
    case OP_TRY: return "ib";
    case OP_FOR_OF: case OP_FOR_IN_NEXT: case OP_YIELD_STAR_NEXT: return "ui";
    case OP_CLASS: return "Ub";
    case OP_METHOD: return "bb";
    case OP_THROW_ERR: return "bU";
    case OP_ARRAY: return "U";
    case OP_REGEXP: return "UU";
    default: return "";
    }
}

// --- scopes ---

enum { V_VAR, V_LET, V_CONST, V_FUNC, V_PARAM, V_CLASS, V_CATCH, V_THIS, V_ARGS, V_CALLEE };

typedef struct Var {
    Str *name;
    uint8_t kind;
    bool captured, global;
    int slot, envidx;
} Var;

typedef struct Scope {
    struct Scope *parent;
    struct Scope *fscope; // the function scope this belongs to
    FuncInfo *fi;         // function scopes
    bool is_func, is_arrow, is_program, is_derived;
    Var **vars;
    int nvars, capvars;
    bool needs_env, allocated;
    int env_size;
    NodeList fdecls; // function declarations to hoist here
    struct Scope *next_alloc;
} Scope;

typedef struct Resolver {
    Parser *P;
    Scope *cur;
    Scope *all;
    bool repl;
    Str *s_this, *s_arguments;
} Resolver;

static Scope *scope_new(Resolver *Rs, bool is_func) {
    Scope *s = xcalloc(1, sizeof(Scope));
    s->parent = Rs->cur;
    s->is_func = is_func;
    s->fscope = is_func ? s : Rs->cur->fscope;
    s->next_alloc = Rs->all;
    Rs->all = s;
    return s;
}

static void scopes_free(Scope *s) {
    while (s) {
        Scope *n = s->next_alloc;
        for (int i = 0; i < s->nvars; i++) free(s->vars[i]);
        free(s->vars);
        free(s->fdecls.items);
        free(s);
        s = n;
    }
}

static Var *scope_find(Scope *s, Str *name) {
    for (int i = 0; i < s->nvars; i++)
        if (s->vars[i]->name == name) return s->vars[i];
    return NULL;
}

static Var *declare(Resolver *Rs, Scope *s, Str *name, int kind, Node *at) {
    Var *v = scope_find(s, name);
    if (v) {
        bool lex_new = kind == V_LET || kind == V_CONST || kind == V_CLASS;
        bool lex_old = v->kind == V_LET || v->kind == V_CONST || v->kind == V_CLASS;
        if ((lex_new || lex_old) && !(v->kind == V_PARAM && false)) {
            if (v->kind != V_CALLEE && v->kind != V_ARGS) {
                size_t n;
                char *u = str_utf8(name, &n);
                char msg[200];
                snprintf(msg, sizeof(msg), "Identifier '%s' has already been declared", u);
                free(u);
                lex_error_at(&Rs->P->L, at ? at->line : 0, at ? at->col : 0, "%s", msg);
            }
        }
        if (kind == V_FUNC || v->kind == V_CALLEE || v->kind == V_ARGS) v->kind = kind;
        return v;
    }
    if (s->nvars == s->capvars) {
        s->capvars = s->capvars ? s->capvars * 2 : 8;
        s->vars = xrealloc(s->vars, s->capvars * sizeof(Var *));
    }
    v = xcalloc(1, sizeof(Var));
    v->name = name;
    v->kind = kind;
    v->slot = -1;
    v->envidx = -1;
    v->global = Rs->repl && s->is_program;
    s->vars[s->nvars++] = v;
    return v;
}

static void declare_pattern(Resolver *Rs, Scope *s, Node *p, int kind) {
    switch (p->type) {
    case N_IDENT: declare(Rs, s, p->str, kind, p); break;
    case N_ASSIGN_PAT: declare_pattern(Rs, s, p->a, kind); break;
    case N_REST: declare_pattern(Rs, s, p->a, kind); break;
    case N_ARRAY_PAT:
        for (uint32_t i = 0; i < p->list.n; i++)
            if (p->list.items[i]->type != N_HOLE) declare_pattern(Rs, s, p->list.items[i], kind);
        break;
    case N_OBJECT_PAT:
        for (uint32_t i = 0; i < p->list.n; i++) declare_pattern(Rs, s, p->list.items[i]->b, kind);
        break;
    }
}

// var declarations anywhere in a function body (not in nested functions)
static void hoist_vars(Resolver *Rs, Node *n, Scope *fs) {
    if (!n) return;
    switch (n->type) {
    case N_VAR:
        if (n->op == D_VAR)
            for (uint32_t i = 0; i < n->list.n; i++) declare_pattern(Rs, fs, n->list.items[i]->a, V_VAR);
        break;
    case N_BLOCK:
        for (uint32_t i = 0; i < n->list.n; i++) hoist_vars(Rs, n->list.items[i], fs);
        break;
    case N_IF: hoist_vars(Rs, n->b, fs); hoist_vars(Rs, n->c, fs); break;
    case N_FOR: hoist_vars(Rs, n->a, fs); hoist_vars(Rs, n->d, fs); break;
    case N_FORIN: case N_FOROF: hoist_vars(Rs, n->a, fs); hoist_vars(Rs, n->d, fs); break;
    case N_WHILE: case N_DOWHILE: hoist_vars(Rs, n->b, fs); break;
    case N_TRY: hoist_vars(Rs, n->a, fs); hoist_vars(Rs, n->c, fs); hoist_vars(Rs, n->d, fs); break;
    case N_SWITCH:
        for (uint32_t i = 0; i < n->list.n; i++) {
            Node *c = n->list.items[i];
            for (uint32_t j = 0; j < c->list.n; j++) hoist_vars(Rs, c->list.items[j], fs);
        }
        break;
    case N_LABEL: hoist_vars(Rs, n->a, fs); break;
    }
}

// let/const/class/function declared directly in a statement list
static void declare_lexical(Resolver *Rs, Scope *s, NodeList *stmts) {
    for (uint32_t i = 0; i < stmts->n; i++) {
        Node *n = stmts->items[i];
        while (n->type == N_LABEL) n = n->a;
        if (n->type == N_VAR && n->op != D_VAR) {
            for (uint32_t j = 0; j < n->list.n; j++)
                declare_pattern(Rs, s, n->list.items[j]->a, n->op == D_LET ? V_LET : V_CONST);
        } else if (n->type == N_CLASS_DECL) {
            declare(Rs, s, n->str, V_CLASS, n);
        } else if (n->type == N_FUNC_DECL) {
            declare(Rs, s, n->fn->name, s->is_func ? V_FUNC : V_LET, n)->kind = V_FUNC;
            list_add(&s->fdecls, n);
        }
    }
}

static Scope *func_scope_for_this(Scope *s) {
    while (s && !(s->is_func && !s->is_arrow)) s = s->parent;
    return s;
}

static void mark_use(Resolver *Rs, Scope *vs, Var *v) {
    if (Rs->cur->fscope != vs->fscope) {
        v->captured = true;
        vs->needs_env = true;
    }
}

static Var *lookup(Resolver *Rs, Str *name, Scope **found_in) {
    for (Scope *s = Rs->cur; s; s = s->parent) {
        Var *v = scope_find(s, name);
        if (v) {
            *found_in = s;
            return v;
        }
        if (name == Rs->s_arguments && s->is_func && !s->is_arrow && !s->is_program) {
            v = declare(Rs, s, name, V_ARGS, NULL);
            *found_in = s;
            return v;
        }
    }
    return NULL;
}

static void use_this(Resolver *Rs) {
    Scope *f = func_scope_for_this(Rs->cur);
    if (!f) return;
    Var *v = scope_find(f, Rs->s_this);
    if (!v) v = declare(Rs, f, Rs->s_this, V_THIS, NULL);
    mark_use(Rs, f, v);
}

static void resolve(Resolver *Rs, Node *n);
static void resolve_list(Resolver *Rs, NodeList *l) {
    for (uint32_t i = 0; i < l->n; i++) resolve(Rs, l->items[i]);
}

static void resolve_function(Resolver *Rs, Node *f) {
    FuncInfo *fi = f->fn;
    Scope *s = scope_new(Rs, true);
    s->fi = fi;
    s->is_arrow = fi->flags & FN_ARROW;
    s->is_derived = (fi->flags & FN_DERIVED) != 0;
    fi->scope = s;
    Scope *save = Rs->cur;
    Rs->cur = s;
    // a named function expression can see its own name
    if (f->type == N_FUNC && fi->name && !(fi->flags & (FN_METHOD | FN_ARROW))) declare(Rs, s, fi->name, V_CALLEE, f);
    for (uint32_t i = 0; i < fi->params.n; i++) declare_pattern(Rs, s, fi->params.items[i], V_PARAM);
    for (uint32_t i = 0; i < fi->body.n; i++) hoist_vars(Rs, fi->body.items[i], s);
    declare_lexical(Rs, s, &fi->body);
    if (s->is_derived) {
        Var *v = declare(Rs, s, Rs->s_this, V_THIS, NULL);
        (void)v;
    }
    for (uint32_t i = 0; i < fi->params.n; i++) resolve(Rs, fi->params.items[i]);
    if (fi->expr_body) resolve(Rs, fi->expr_body);
    resolve_list(Rs, &fi->body);
    Rs->cur = save;
}

// class field initializers run as a method of the class
static FuncInfo *field_func(Resolver *Rs, Node *klass, Node *member) {
    FuncInfo *fi = new_info(Rs->P);
    fi->flags = FN_METHOD | FN_FIELDS;
    fi->klass = klass;
    if (member) list_add(&fi->body, member);
    else
        for (uint32_t i = 0; i < klass->list.n; i++) {
            Node *m = klass->list.items[i];
            if (m->op == PK_FIELD && !(m->flags & NF_STATIC)) list_add(&fi->body, m);
        }
    Scope *s = scope_new(Rs, true);
    s->fi = fi;
    fi->scope = s;
    Scope *save = Rs->cur;
    Rs->cur = s;
    use_this(Rs);
    for (uint32_t i = 0; i < fi->body.n; i++) {
        Node *m = fi->body.items[i];
        if (m->flags & NF_COMPUTED) resolve(Rs, m->a);
        if (m->b) resolve(Rs, m->b);
    }
    Rs->cur = save;
    return fi;
}

static void resolve_class(Resolver *Rs, Node *c) {
    if (c->a) resolve(Rs, c->a);
    Scope *s = scope_new(Rs, false);
    c->scope = s;
    Scope *save = Rs->cur;
    Rs->cur = s;
    if (c->str) declare(Rs, s, c->str, V_CONST, c);
    for (uint32_t i = 0; i < c->list.n; i++) {
        Node *m = c->list.items[i];
        if (m->flags & NF_COMPUTED && m->op != PK_FIELD) resolve(Rs, m->a);
        if (m->op == PK_FIELD) {
            if (m->flags & NF_STATIC) m->d = (Node *)field_func(Rs, c, m);
            continue;
        }
        if (m->b) resolve(Rs, m->b);
    }
    // instance fields
    bool any = false;
    for (uint32_t i = 0; i < c->list.n; i++) {
        Node *m = c->list.items[i];
        if (m->op == PK_FIELD && !(m->flags & NF_STATIC)) any = true;
    }
    if (any) c->d = (Node *)field_func(Rs, c, NULL);
    if (c->c) resolve(Rs, c->c);
    Rs->cur = save;
}

static void resolve(Resolver *Rs, Node *n) {
    if (!n) return;
    switch (n->type) {
    case N_IDENT: {
        Scope *s;
        Var *v = lookup(Rs, n->str, &s);
        if (v) mark_use(Rs, s, v);
        break;
    }
    case N_THIS:
        use_this(Rs);
        break;
    case N_SUPER:
        use_this(Rs);
        break;
    case N_FUNC:
    case N_FUNC_DECL:
        resolve_function(Rs, n);
        break;
    case N_CLASS:
    case N_CLASS_DECL:
        resolve_class(Rs, n);
        break;
    case N_BLOCK: {
        Scope *s = scope_new(Rs, false);
        n->scope = s;
        Scope *save = Rs->cur;
        Rs->cur = s;
        declare_lexical(Rs, s, &n->list);
        resolve_list(Rs, &n->list);
        Rs->cur = save;
        break;
    }
    case N_FOR: {
        Scope *s = scope_new(Rs, false);
        n->scope = s;
        Scope *save = Rs->cur;
        Rs->cur = s;
        if (n->a && n->a->type == N_VAR && n->a->op != D_VAR)
            for (uint32_t j = 0; j < n->a->list.n; j++)
                declare_pattern(Rs, s, n->a->list.items[j]->a, n->a->op == D_LET ? V_LET : V_CONST);
        resolve(Rs, n->a);
        resolve(Rs, n->b);
        resolve(Rs, n->c);
        resolve(Rs, n->d);
        Rs->cur = save;
        break;
    }
    case N_FORIN:
    case N_FOROF: {
        resolve(Rs, n->b);
        Scope *s = scope_new(Rs, false);
        n->scope = s;
        Scope *save = Rs->cur;
        Rs->cur = s;
        if (n->a->type == N_VAR && n->a->op != D_VAR)
            declare_pattern(Rs, s, n->a->list.items[0]->a, n->a->op == D_LET ? V_LET : V_CONST);
        resolve(Rs, n->a);
        resolve(Rs, n->d);
        Rs->cur = save;
        break;
    }
    case N_TRY: {
        resolve(Rs, n->a);
        if (n->c) {
            Scope *s = scope_new(Rs, false);
            n->scope = s;
            Scope *save = Rs->cur;
            Rs->cur = s;
            if (n->b) {
                declare_pattern(Rs, s, n->b, V_CATCH);
                resolve(Rs, n->b);
            }
            resolve(Rs, n->c);
            Rs->cur = save;
        }
        resolve(Rs, n->d);
        break;
    }
    case N_SWITCH: {
        resolve(Rs, n->a);
        Scope *s = scope_new(Rs, false);
        n->scope = s;
        Scope *save = Rs->cur;
        Rs->cur = s;
        for (uint32_t i = 0; i < n->list.n; i++) declare_lexical(Rs, s, &n->list.items[i]->list);
        for (uint32_t i = 0; i < n->list.n; i++) {
            Node *c = n->list.items[i];
            resolve(Rs, c->a);
            resolve_list(Rs, &c->list);
        }
        Rs->cur = save;
        break;
    }
    case N_PROP:
        if (n->flags & NF_COMPUTED) resolve(Rs, n->a);
        resolve(Rs, n->b);
        break;
    case N_DECL:
        resolve(Rs, n->a);
        resolve(Rs, n->b);
        break;
    case N_CALL:
        if (n->a->type == N_SUPER) use_this(Rs);
        resolve(Rs, n->a);
        resolve_list(Rs, &n->list);
        break;
    case N_MEMBER:
        resolve(Rs, n->a);
        if (n->flags & NF_COMPUTED) resolve(Rs, n->b);
        break;
    default:
        resolve(Rs, n->a);
        resolve(Rs, n->b);
        resolve(Rs, n->c);
        resolve(Rs, n->d);
        resolve_list(Rs, &n->list);
        break;
    }
}

// --- code generation ---

enum { CTL_LOOP, CTL_SWITCH, CTL_LABEL, CTL_TRY, CTL_ENV };

typedef struct Ctl {
    int kind;
    Str **labels;
    int nlabels;
    int *breaks, nbreaks;
    int *conts, nconts;
    int iter_slot; // for-of: the iterator to close on break (-1 none)
    Node *finally;
} Ctl;

typedef struct FS {
    struct FS *parent;
    uint32_t *calls;
    uint32_t ncalls, capcalls;
    bool strict;
    FuncInfo *fi;
    Scope *scope;
    Func *func;
    uint8_t *code;
    uint32_t n, cap;
    Value *consts;
    uint32_t nconsts, capconsts;
    Func **funcs;
    uint32_t nfuncs, capfuncs;
    uint32_t *lines;
    uint32_t nlines, caplines, last_line;
    int nslots;
    Ctl *ctl;
    int nctl, capctl;
    Str **pending_labels;
    int npending, cappending;
    int *opt_patches; // the optional chain being compiled
    int nopt, capopt;
    Resolver *Rs;
    bool is_derived;
} FS;

static void emit_byte(FS *fs, uint8_t b) {
    if (fs->n == fs->cap) {
        fs->cap = fs->cap ? fs->cap * 2 : 256;
        fs->code = xrealloc(fs->code, fs->cap);
    }
    fs->code[fs->n++] = b;
}
static void emit_u16(FS *fs, uint32_t v) {
    if (v > 0xFFFF) lex_error_at(&fs->Rs->P->L, fs->last_line, 0, "function too large");
    emit_byte(fs, v & 0xFF);
    emit_byte(fs, v >> 8);
}
static void emit_u32(FS *fs, uint32_t v) {
    for (int i = 0; i < 4; i++) emit_byte(fs, v >> (8 * i));
}
static void emit(FS *fs, int op) { emit_byte(fs, op); }
static void emit_u(FS *fs, int op, uint32_t v) {
    emit(fs, op);
    emit_u16(fs, v);
}
static void emit_U(FS *fs, int op, uint32_t v) {
    emit(fs, op);
    emit_u32(fs, v);
}

static void set_line(FS *fs, Node *n) {
    if (!n || !n->line || n->line == fs->last_line) return;
    fs->last_line = n->line;
    if (fs->nlines + 2 > fs->caplines) {
        fs->caplines = fs->caplines ? fs->caplines * 2 : 64;
        fs->lines = xrealloc(fs->lines, fs->caplines * sizeof(uint32_t));
    }
    fs->lines[fs->nlines++] = fs->n;
    fs->lines[fs->nlines++] = n->line;
}

static uint32_t add_const(FS *fs, Value v) {
    for (uint32_t i = 0; i < fs->nconsts; i++) {
        Value c = fs->consts[i];
        if (c.tag == v.tag && ((v.tag == T_STR && c.s == v.s) ||
                               (v.tag == T_NUM && c.n == v.n && signbit(c.n) == signbit(v.n))))
            return i;
    }
    if (fs->nconsts == fs->capconsts) {
        fs->capconsts = fs->capconsts ? fs->capconsts * 2 : 16;
        fs->consts = xrealloc(fs->consts, fs->capconsts * sizeof(Value));
    }
    fs->consts[fs->nconsts] = v;
    return fs->nconsts++;
}
static uint32_t name_const(FS *fs, Str *s) { return add_const(fs, V_STR(intern_str(s))); }

static int emit_jump(FS *fs, int op) {
    emit(fs, op);
    int at = fs->n;
    emit_u32(fs, 0);
    return at;
}
static void patch_to(FS *fs, int at, int target) {
    int32_t off = target - (at + 4);
    memcpy(fs->code + at, &off, 4);
}
static void patch(FS *fs, int at) { patch_to(fs, at, fs->n); }
static void emit_jump_to(FS *fs, int op, int target) {
    emit(fs, op);
    int at = fs->n;
    emit_u32(fs, 0);
    patch_to(fs, at, target);
}

static int new_slot(FS *fs) {
    if (fs->nslots >= 0xFFF0) lex_error_at(&fs->Rs->P->L, fs->last_line, 0, "too many local variables");
    return fs->nslots++;
}

static void ctl_push(FS *fs, int kind) {
    if (fs->nctl == fs->capctl) {
        fs->capctl = fs->capctl ? fs->capctl * 2 : 16;
        fs->ctl = xrealloc(fs->ctl, fs->capctl * sizeof(Ctl));
    }
    Ctl *c = &fs->ctl[fs->nctl++];
    memset(c, 0, sizeof(*c));
    c->kind = kind;
    c->iter_slot = -1;
    if (kind == CTL_LOOP || kind == CTL_SWITCH || kind == CTL_LABEL) {
        c->labels = fs->pending_labels;
        c->nlabels = fs->npending;
        fs->pending_labels = NULL;
        fs->npending = fs->cappending = 0;
    }
}
static void ctl_add(int **arr, int *n, int v) {
    *arr = xrealloc(*arr, (*n + 1) * sizeof(int));
    (*arr)[(*n)++] = v;
}
static void ctl_pop_patch(FS *fs, int cont_target) {
    Ctl *c = &fs->ctl[--fs->nctl];
    for (int i = 0; i < c->nbreaks; i++) patch(fs, c->breaks[i]);
    for (int i = 0; i < c->nconts; i++) patch_to(fs, c->conts[i], cont_target);
    free(c->breaks);
    free(c->conts);
    free(c->labels);
}

static void compile_expr(FS *fs, Node *n);
static void compile_stmt(FS *fs, Node *n);
static void compile_stmts(FS *fs, NodeList *l);
static void bind_pattern(FS *fs, Node *p, bool init);
static uint32_t compile_function(FS *parent, FuncInfo *fi, Node *klass);
static void compile_block_body(FS *fs, NodeList *stmts, Scope *s);

static void compile_unwind_finally(FS *fs, int i);

// The code to leave the control entries above index `to` (break/continue/return).
static void emit_unwind(FS *fs, int to, bool for_break_of_target) {
    for (int i = fs->nctl - 1; i > to; i--) {
        Ctl *c = &fs->ctl[i];
        if (c->kind == CTL_ENV) emit(fs, OP_POP_ENV);
        else if (c->kind == CTL_TRY) {
            emit(fs, OP_END_TRY);
            if (c->finally) compile_unwind_finally(fs, i);
        } else if (c->kind == CTL_LOOP && c->iter_slot >= 0)
            emit_u(fs, OP_ITER_CLOSE, c->iter_slot);
    }
    if (for_break_of_target && to >= 0 && fs->ctl[to].kind == CTL_LOOP && fs->ctl[to].iter_slot >= 0)
        emit_u(fs, OP_ITER_CLOSE, fs->ctl[to].iter_slot);
}

static void compile_unwind_finally(FS *fs, int i) {
    // the finally block runs as if the control entries from i up were gone
    int save = fs->nctl;
    Ctl *saved = xmalloc((save - i) * sizeof(Ctl));
    memcpy(saved, fs->ctl + i, (save - i) * sizeof(Ctl));
    Node *fin = fs->ctl[i].finally;
    fs->nctl = i;
    compile_stmt(fs, fin);
    if (fs->capctl < save) {
        fs->capctl = save;
        fs->ctl = xrealloc(fs->ctl, fs->capctl * sizeof(Ctl));
    }
    memcpy(fs->ctl + i, saved, (save - i) * sizeof(Ctl));
    fs->nctl = save;
    free(saved);
}

// --- variables ---

enum { REF_LOC, REF_ENV, REF_GLOBAL, REF_THIS_FRAME };
typedef struct Ref {
    int kind;
    int slot, depth, idx;
    Var *var;
    Str *name;
    bool tdz;
} Ref;

static void scope_alloc(FS *fs, Scope *s) {
    if (s->allocated) return;
    s->allocated = true;
    for (int i = 0; i < s->nvars; i++) {
        Var *v = s->vars[i];
        if (v->global) continue;
        if (v->captured) v->envidx = s->env_size++;
        else if (v->slot < 0)
            v->slot = new_slot(fs);
    }
    if (s->env_size) s->needs_env = true;
    else s->needs_env = false;
}

static Ref resolve_ref(FS *fs, Str *name) {
    Ref r = {0};
    r.name = name;
    int depth = 0;
    for (Scope *s = fs->scope; s; s = s->parent) {
        Var *v = scope_find(s, name);
        if (!v && name == fs->Rs->s_arguments && s->is_func && !s->is_arrow && !s->is_program) v = NULL;
        if (v) {
            r.var = v;
            if (v->global) {
                r.kind = REF_GLOBAL;
                return r;
            }
            r.tdz = v->kind == V_LET || v->kind == V_CONST || v->kind == V_CLASS ||
                    (v->kind == V_THIS && s->is_derived);
            if (v->captured) {
                r.kind = REF_ENV;
                r.depth = depth;
                r.idx = v->envidx;
            } else {
                r.kind = REF_LOC;
                r.slot = v->slot;
            }
            return r;
        }
        if (s->needs_env && s->allocated) depth++;
    }
    r.kind = REF_GLOBAL;
    return r;
}

static void emit_load(FS *fs, Ref *r) {
    switch (r->kind) {
    case REF_LOC:
        if (r->tdz) {
            emit_u(fs, OP_GET_LOC_CHK, r->slot);
            emit_u32(fs, name_const(fs, r->name));
        } else
            emit_u(fs, OP_GET_LOC, r->slot);
        break;
    case REF_ENV:
        emit(fs, r->tdz ? OP_GET_ENV_CHK : OP_GET_ENV);
        emit_u16(fs, r->depth);
        emit_u16(fs, r->idx);
        if (r->tdz) emit_u32(fs, name_const(fs, r->name));
        break;
    case REF_GLOBAL:
        emit_U(fs, OP_GET_GLOBAL, name_const(fs, r->name));
        break;
    }
}

// Stores the top of the stack; keep leaves it there.
static void emit_store(FS *fs, Ref *r, bool keep, bool init) {
    if (!init && r->var && (r->var->kind == V_CONST)) {
        if (r->var->kind == V_CONST) {
            emit(fs, OP_THROW_ERR);
            emit_byte(fs, E_TYPE);
            emit_u32(fs, add_const(fs, V_STR(str_c("Assignment to constant variable."))));
            return;
        }
    }
    if (!init && r->var && r->var->kind == V_CALLEE) { // assigning a function expression's own name: ignored
        if (!keep) emit(fs, OP_POP);
        return;
    }
    switch (r->kind) {
    case REF_LOC:
        if (r->tdz && !init) {
            if (!keep) {
                emit_u(fs, OP_SET_LOC_CHK, r->slot);
                emit_u32(fs, name_const(fs, r->name));
                emit(fs, OP_POP);
            } else {
                emit_u(fs, OP_SET_LOC_CHK, r->slot);
                emit_u32(fs, name_const(fs, r->name));
            }
        } else
            emit_u(fs, keep ? OP_SET_LOC : OP_PUT_LOC, r->slot);
        break;
    case REF_ENV:
        if (r->tdz && !init) {
            emit(fs, OP_SET_ENV_CHK);
            emit_u16(fs, r->depth);
            emit_u16(fs, r->idx);
            emit_u32(fs, name_const(fs, r->name));
            if (!keep) emit(fs, OP_POP);
        } else {
            emit(fs, keep ? OP_SET_ENV : OP_PUT_ENV);
            emit_u16(fs, r->depth);
            emit_u16(fs, r->idx);
        }
        break;
    case REF_GLOBAL:
        if (init && r->var) {
            if (keep) emit(fs, OP_DUP);
            emit_U(fs, OP_DEF_GLOBAL, name_const(fs, r->name));
        } else {
            emit_U(fs, OP_SET_GLOBAL, name_const(fs, r->name));
            if (!keep) emit(fs, OP_POP);
        }
        break;
    }
}

static void store_name(FS *fs, Str *name, bool keep, bool init) {
    Ref r = resolve_ref(fs, name);
    emit_store(fs, &r, keep, init);
}

static Scope *this_scope(FS *fs) {
    Scope *s = fs->scope;
    while (s && !(s->is_func && !s->is_arrow)) s = s->parent;
    return s;
}

static void emit_this(FS *fs) {
    Scope *f = this_scope(fs);
    Var *v = f ? scope_find(f, fs->Rs->s_this) : NULL;
    if (v && (v->captured || f->is_derived || f->fscope != fs->scope->fscope)) {
        Ref r = resolve_ref(fs, fs->Rs->s_this);
        emit_load(fs, &r);
    } else
        emit(fs, OP_THIS);
}

// --- scopes in code ---

static void enter_scope(FS *fs, Scope *s) {
    if (!s) return;
    scope_alloc(fs, s);
    fs->scope = s;
    if (s->needs_env) {
        emit_u(fs, OP_PUSH_ENV, s->env_size);
        ctl_push(fs, CTL_ENV);
    }
    // TDZ: lexical bindings start uninitialized
    for (int i = 0; i < s->nvars; i++) {
        Var *v = s->vars[i];
        if ((v->kind == V_LET || v->kind == V_CONST || v->kind == V_CLASS) && !v->global) {
            emit(fs, OP_EMPTY);
            Ref r = resolve_ref(fs, v->name);
            emit_store(fs, &r, false, true);
        } else if (v->kind == V_LET && v->global) {
        }
    }
    // hoisted function declarations
    for (uint32_t i = 0; i < s->fdecls.n; i++) {
        Node *f = s->fdecls.items[i];
        uint32_t idx = compile_function(fs, f->fn, NULL);
        emit_U(fs, OP_CLOSURE, idx);
        store_name(fs, f->fn->name, false, true);
    }
}

static void leave_scope(FS *fs, Scope *s) {
    if (!s) return;
    if (s->needs_env) {
        emit(fs, OP_POP_ENV);
        fs->nctl--;
    }
    fs->scope = s->parent;
}

// --- expressions ---

static void compile_args(FS *fs, NodeList *args, bool *spread) {
    *spread = false;
    for (uint32_t i = 0; i < args->n; i++)
        if (args->items[i]->type == N_SPREAD) *spread = true;
    if (*spread) {
        emit_U(fs, OP_ARRAY, 0);
        for (uint32_t i = 0; i < args->n; i++) {
            Node *a = args->items[i];
            if (a->type == N_SPREAD) {
                compile_expr(fs, a->a);
                emit(fs, OP_APPEND_SPREAD);
            } else {
                compile_expr(fs, a);
                emit(fs, OP_APPEND);
            }
        }
    } else
        for (uint32_t i = 0; i < args->n; i++) compile_expr(fs, args->items[i]);
}

static void opt_jump(FS *fs, int extra) {
    if (!fs->opt_patches && fs->nopt == 0 && fs->capopt == 0) {
    }
    emit(fs, OP_JNULLISH);
    emit_byte(fs, extra);
    int at = fs->n;
    emit_u32(fs, 0);
    if (fs->nopt == fs->capopt) {
        fs->capopt = fs->capopt ? fs->capopt * 2 : 8;
        fs->opt_patches = xrealloc(fs->opt_patches, fs->capopt * sizeof(int));
    }
    fs->opt_patches[fs->nopt++] = at;
}

static void compile_member_key(FS *fs, Node *m, bool keep_obj) {
    if (m->flags & NF_COMPUTED) {
        compile_expr(fs, m->b);
        emit(fs, keep_obj ? OP_GET_ELEM2 : OP_GET_ELEM);
    } else
        emit_U(fs, keep_obj ? OP_GET_PROP2 : OP_GET_PROP, name_const(fs, m->str));
}

static void compile_call(FS *fs, Node *n) {
    Node *callee = n->a;
    bool spread;
    if (callee->type == N_SUPER) {
        compile_args(fs, &n->list, &spread);
        set_line(fs, n);
        if (spread) emit(fs, OP_SUPER_CALL_ARR);
        else emit_u(fs, OP_SUPER_CALL, n->list.n);
        // the result is this
        Ref r = resolve_ref(fs, fs->Rs->s_this);
        if (r.var) emit_store(fs, &r, true, true);
        return;
    }
    if (callee->type == N_MEMBER && callee->a->type == N_SUPER) {
        emit_this(fs);
        emit(fs, OP_DUP);
        if (callee->flags & NF_COMPUTED) {
            compile_expr(fs, callee->b);
            emit(fs, OP_GET_SUPER_ELEM);
        } else
            emit_U(fs, OP_GET_SUPER, name_const(fs, callee->str));
        emit(fs, OP_SWAP);
    } else if (callee->type == N_MEMBER) {
        compile_expr(fs, callee->a);
        if (callee->flags & NF_OPTIONAL) opt_jump(fs, 0);
        set_line(fs, callee);
        compile_member_key(fs, callee, true);
        if (n->flags & NF_OPTIONAL) opt_jump(fs, 1);
        emit(fs, OP_SWAP);
    } else {
        compile_expr(fs, callee);
        if (n->flags & NF_OPTIONAL) opt_jump(fs, 0);
        emit(fs, OP_UNDEF);
    }
    compile_args(fs, &n->list, &spread);
    set_line(fs, n);
    fs->last_line = 0;
    set_line(fs, n);
    if (spread) emit(fs, OP_CALL_ARR);
    else emit_u(fs, OP_CALL, n->list.n);
    // remember the callee's text for "x.y is not a function"
    if (fs->ncalls + 3 > fs->capcalls) {
        fs->capcalls = fs->capcalls ? fs->capcalls * 2 : 24;
        fs->calls = xrealloc(fs->calls, fs->capcalls * sizeof(uint32_t));
    }
    fs->calls[fs->ncalls++] = fs->n;
    Node *left = callee;
    while ((left->type == N_MEMBER || left->type == N_CALL) && left->a) left = left->a;
    fs->calls[fs->ncalls++] = left->start;
    fs->calls[fs->ncalls++] = callee->end;
}

static void compile_function_value(FS *fs, Node *f) {
    uint32_t idx = compile_function(fs, f->fn, NULL);
    emit_U(fs, OP_CLOSURE, idx);
}

static void compile_class(FS *fs, Node *c) {
    if (c->a) compile_expr(fs, c->a);
    enter_scope(fs, c->scope);
    // the constructor
    FuncInfo *ctor;
    if (c->c) ctor = c->c->fn;
    else {
        ctor = new_info(fs->Rs->P);
        ctor->flags = FN_METHOD | FN_CTOR | FN_CLASS | (c->a ? FN_DERIVED : 0);
        ctor->is_class_ctor = true;
        ctor->klass = c;
        ctor->start = c->start;
        ctor->end = c->end;
        Scope *s = xcalloc(1, sizeof(Scope));
        s->parent = fs->scope;
        s->is_func = true;
        s->fscope = s;
        s->fi = ctor;
        s->is_derived = c->a != NULL;
        s->next_alloc = fs->Rs->all;
        fs->Rs->all = s;
        ctor->scope = s;
    }
    ctor->name = c->str ? c->str : c->str2;
    ctor->start = c->start;
    ctor->end = c->end;
    uint32_t idx = compile_function(fs, ctor, c);
    emit_U(fs, OP_CLASS, idx);
    emit_byte(fs, c->a ? 1 : 0);
    // stack: ctor proto
    if (c->str) {
        emit(fs, OP_OVER);
        store_name(fs, c->str, false, true);
    }
    for (uint32_t i = 0; i < c->list.n; i++) {
        Node *m = c->list.items[i];
        bool st = m->flags & NF_STATIC;
        if (m->op == PK_FIELD) {
            if (st) {
                FuncInfo *fi = (FuncInfo *)m->d;
                emit(fs, OP_OVER);
                emit_U(fs, OP_CLOSURE, compile_function(fs, fi, c));
                emit(fs, OP_CALL_INIT);
                emit(fs, OP_POP);
            }
            continue;
        }
        if (m->op == PK_STATIC_BLOCK) {
            emit(fs, OP_OVER);
            emit_U(fs, OP_CLOSURE, compile_function(fs, m->b->fn, c));
            emit(fs, OP_CALL_INIT);
            emit(fs, OP_POP);
            continue;
        }
        emit(fs, st ? OP_OVER : OP_DUP);
        if (m->flags & NF_COMPUTED) {
            compile_expr(fs, m->a);
            emit(fs, OP_TOKEY);
        } else
            emit_U(fs, OP_CONST, name_const(fs, m->a->str));
        compile_function_value(fs, m->b);
        emit(fs, OP_METHOD);
        emit_byte(fs, m->op == PK_GET ? 1 : m->op == PK_SET ? 2 : 0);
        emit_byte(fs, 0);
        emit(fs, OP_POP);
    }
    if (c->d) {
        emit(fs, OP_OVER);
        emit_U(fs, OP_CLOSURE, compile_function(fs, (FuncInfo *)c->d, c));
        emit(fs, OP_SET_FIELDS);
        emit(fs, OP_POP);
    }
    emit(fs, OP_POP); // proto
    leave_scope(fs, c->scope);
}

static void compile_template(FS *fs, Node *n) {
    // `a${b}c` -> "a" + String(b) + "c"
    bool first = true;
    for (uint32_t i = 0; i < n->list.n; i++) {
        Node *p = n->list.items[i];
        if (i % 2 == 0) {
            if (!p->str->len && !(first && n->list.n == 1)) continue;
            emit_U(fs, OP_CONST, add_const(fs, V_STR(p->str)));
        } else {
            compile_expr(fs, p);
            emit(fs, OP_TOSTR);
        }
        if (!first) emit(fs, OP_ADD);
        first = false;
    }
    if (first) emit_U(fs, OP_CONST, add_const(fs, V_STR(intern_c(""))));
}

static void compile_tagged(FS *fs, Node *n) {
    // tag(strings, ...values); strings has .raw
    Node *tag = n->a;
    if (tag->type == N_MEMBER && tag->a->type != N_SUPER) {
        compile_expr(fs, tag->a);
        compile_member_key(fs, tag, true);
        emit(fs, OP_SWAP);
    } else {
        compile_expr(fs, tag);
        emit(fs, OP_UNDEF);
    }
    uint32_t nstr = 0;
    for (uint32_t i = 0; i < n->list.n; i += 2) {
        Node *p = n->list.items[i];
        if (p->str) emit_U(fs, OP_CONST, add_const(fs, V_STR(p->str)));
        else emit(fs, OP_UNDEF);
        emit_U(fs, OP_CONST, add_const(fs, V_STR(p->str2)));
        nstr++;
    }
    emit_u(fs, OP_TEMPLATE, nstr);
    for (uint32_t i = 1; i < n->list.n; i += 2) compile_expr(fs, n->list.items[i]);
    set_line(fs, n);
    emit_u(fs, OP_CALL, 1 + n->list.n / 2);
}

static void compile_object(FS *fs, Node *n) {
    emit(fs, OP_OBJECT);
    for (uint32_t i = 0; i < n->list.n; i++) {
        Node *p = n->list.items[i];
        if (p->op == PK_SPREAD) {
            compile_expr(fs, p->b);
            emit(fs, OP_COPY_PROPS);
            continue;
        }
        if (p->op == PK_INIT && !(p->flags & NF_COMPUTED) && key_is(p->a, "__proto__")) {
            compile_expr(fs, p->b);
            emit(fs, OP_SET_PROTO_LIT);
            continue;
        }
        if (p->op == PK_METHOD || p->op == PK_GET || p->op == PK_SET) {
            if (p->flags & NF_COMPUTED) {
                compile_expr(fs, p->a);
                emit(fs, OP_TOKEY);
            } else
                emit_U(fs, OP_CONST, name_const(fs, p->a->str));
            compile_function_value(fs, p->b);
            emit(fs, OP_METHOD);
            emit_byte(fs, p->op == PK_GET ? 1 : p->op == PK_SET ? 2 : 0);
            emit_byte(fs, 1);
            continue;
        }
        if (p->flags & NF_COMPUTED) {
            compile_expr(fs, p->a);
            emit(fs, OP_TOKEY);
            compile_expr(fs, p->b);
            if ((p->b->type == N_FUNC && !p->b->fn->name) || (p->b->type == N_CLASS && !p->b->str && !p->b->str2))
                emit(fs, OP_SET_NAME), emit_u32(fs, 0xFFFFFFFF);
            emit(fs, OP_DEF_ELEM);
        } else {
            compile_expr(fs, p->b);
            emit_U(fs, OP_DEF_FIELD, name_const(fs, p->a->str));
        }
    }
}

static void compile_array(FS *fs, Node *n) {
    bool simple = true;
    for (uint32_t i = 0; i < n->list.n; i++)
        if (n->list.items[i]->type == N_SPREAD || n->list.items[i]->type == N_HOLE) simple = false;
    if (simple && n->list.n < 1024) {
        for (uint32_t i = 0; i < n->list.n; i++) compile_expr(fs, n->list.items[i]);
        emit_U(fs, OP_ARRAY, n->list.n);
        return;
    }
    emit_U(fs, OP_ARRAY, 0);
    for (uint32_t i = 0; i < n->list.n; i++) {
        Node *e = n->list.items[i];
        if (e->type == N_HOLE) emit(fs, OP_APPEND_HOLE);
        else if (e->type == N_SPREAD) {
            compile_expr(fs, e->a);
            emit(fs, OP_APPEND_SPREAD);
        } else {
            compile_expr(fs, e);
            emit(fs, OP_APPEND);
        }
    }
}

static int binop_of(int tk) {
    switch (tk) {
    case TK_PLUS: case TK_PLUS_ASSIGN: return OP_ADD;
    case TK_MINUS: case TK_MINUS_ASSIGN: return OP_SUB;
    case TK_STAR: case TK_STAR_ASSIGN: return OP_MUL;
    case TK_SLASH: case TK_SLASH_ASSIGN: return OP_DIV;
    case TK_PERCENT: case TK_PERCENT_ASSIGN: return OP_MOD;
    case TK_POW: case TK_POW_ASSIGN: return OP_POW;
    case TK_AMP: case TK_AMP_ASSIGN: return OP_BAND;
    case TK_PIPE: case TK_PIPE_ASSIGN: return OP_BOR;
    case TK_CARET: case TK_CARET_ASSIGN: return OP_BXOR;
    case TK_SHL: case TK_SHL_ASSIGN: return OP_SHL;
    case TK_SAR: case TK_SAR_ASSIGN: return OP_SAR;
    case TK_SHR: case TK_SHR_ASSIGN: return OP_SHR;
    case TK_EQ: return OP_EQ;
    case TK_NE: return OP_NE;
    case TK_SEQ: return OP_SEQ;
    case TK_SNE: return OP_SNE;
    case TK_LT: return OP_LT;
    case TK_LE: return OP_LE;
    case TK_GT: return OP_GT;
    case TK_GE: return OP_GE;
    case -KW_INSTANCEOF: return OP_INSTANCEOF;
    case -KW_IN: return OP_IN;
    }
    return OP_NOP;
}

static void name_anonymous(FS *fs, Node *value, Str *name) {
    (void)fs;
    if (value->type == N_FUNC && !value->fn->name) value->fn->name = name;
    else if (value->type == N_CLASS && !value->str && !value->str2) value->str2 = name;
}

static void compile_assign(FS *fs, Node *n, bool keep) {
    Node *t = n->a;
    int op = n->op;
    if (op == TK_ASSIGN) {
        if (t->type == N_IDENT) {
            name_anonymous(fs, n->b, t->str);
            compile_expr(fs, n->b);
            store_name(fs, t->str, keep, false);
            return;
        }
        if (t->type == N_MEMBER) {
            if (t->a->type == N_SUPER) {
                emit_this(fs);
                if (t->flags & NF_COMPUTED) compile_expr(fs, t->b);
                else emit_U(fs, OP_CONST, name_const(fs, t->str));
                compile_expr(fs, n->b);
                emit(fs, OP_SET_ELEM);
            } else {
                compile_expr(fs, t->a);
                if (t->flags & NF_COMPUTED) {
                    compile_expr(fs, t->b);
                    compile_expr(fs, n->b);
                    set_line(fs, n);
                    emit(fs, OP_SET_ELEM);
                } else {
                    compile_expr(fs, n->b);
                    set_line(fs, n);
                    emit_U(fs, OP_SET_PROP, name_const(fs, t->str));
                }
            }
            if (!keep) emit(fs, OP_POP);
            return;
        }
        // destructuring
        compile_expr(fs, n->b);
        if (keep) emit(fs, OP_DUP);
        bind_pattern(fs, t, false);
        return;
    }
    bool logical = op == TK_AND_ASSIGN || op == TK_OR_ASSIGN || op == TK_NULLISH_ASSIGN;
    int jop = op == TK_AND_ASSIGN ? OP_JF_KEEP : op == TK_OR_ASSIGN ? OP_JT_KEEP : OP_JNN_KEEP;
    if (t->type == N_IDENT) {
        Ref r = resolve_ref(fs, t->str);
        emit_load(fs, &r);
        if (logical) {
            int j = emit_jump(fs, jop);
            name_anonymous(fs, n->b, t->str);
            compile_expr(fs, n->b);
            emit_store(fs, &r, true, false);
            patch(fs, j);
        } else {
            compile_expr(fs, n->b);
            emit(fs, binop_of(op));
            emit_store(fs, &r, true, false);
        }
        if (!keep) emit(fs, OP_POP);
        return;
    }
    // member
    bool computed = t->flags & NF_COMPUTED;
    if (t->a->type == N_SUPER) emit_this(fs);
    else compile_expr(fs, t->a);
    if (computed) {
        compile_expr(fs, t->b);
        emit(fs, OP_TOKEY);
        emit(fs, OP_DUP2);
        emit(fs, OP_GET_ELEM);
    } else {
        emit(fs, OP_DUP);
        emit_U(fs, OP_GET_PROP, name_const(fs, t->str));
    }
    if (logical) {
        int j = emit_jump(fs, jop);
        compile_expr(fs, n->b);
        if (computed) emit(fs, OP_SET_ELEM);
        else emit_U(fs, OP_SET_PROP, name_const(fs, t->str));
        int jend = emit_jump(fs, OP_JMP);
        patch(fs, j);
        if (computed) {
            emit(fs, OP_ROT3);
            emit(fs, OP_POP);
            emit(fs, OP_POP);
        } else {
            emit(fs, OP_SWAP);
            emit(fs, OP_POP);
        }
        patch(fs, jend);
    } else {
        compile_expr(fs, n->b);
        emit(fs, binop_of(op));
        set_line(fs, n);
        if (computed) emit(fs, OP_SET_ELEM);
        else emit_U(fs, OP_SET_PROP, name_const(fs, t->str));
    }
    if (!keep) emit(fs, OP_POP);
}

static void compile_update(FS *fs, Node *n, bool keep) {
    Node *t = n->a;
    int op = n->op == TK_INC ? OP_INC : OP_DEC;
    bool prefix = (n->flags & NF_PREFIX) || !keep;
    if (t->type == N_IDENT) {
        Ref r = resolve_ref(fs, t->str);
        emit_load(fs, &r);
        if (prefix) {
            emit(fs, op);
            emit_store(fs, &r, keep, false);
        } else {
            emit(fs, OP_PLUS);
            emit(fs, OP_DUP);
            emit(fs, op);
            emit_store(fs, &r, false, false);
        }
        return;
    }
    bool computed = t->flags & NF_COMPUTED;
    if (t->a->type == N_SUPER) emit_this(fs);
    else compile_expr(fs, t->a);
    if (computed) {
        compile_expr(fs, t->b);
        emit(fs, OP_TOKEY);
        emit(fs, OP_DUP2);
        emit(fs, OP_GET_ELEM);
    } else {
        emit(fs, OP_DUP);
        emit_U(fs, OP_GET_PROP, name_const(fs, t->str));
    }
    if (prefix) {
        emit(fs, op);
        if (computed) emit(fs, OP_SET_ELEM);
        else emit_U(fs, OP_SET_PROP, name_const(fs, t->str));
        if (!keep) emit(fs, OP_POP);
    } else {
        emit(fs, OP_PLUS);
        emit(fs, OP_DUP);
        emit(fs, computed ? OP_ROT4 : OP_ROT3);
        emit(fs, op);
        if (computed) emit(fs, OP_SET_ELEM);
        else emit_U(fs, OP_SET_PROP, name_const(fs, t->str));
        emit(fs, OP_POP);
    }
}

static void compile_delete(FS *fs, Node *a) {
    if (a->type == N_OPTCHAIN) {
        int save = fs->nopt;
        Node *m = a->a;
        if (m->type == N_MEMBER) {
            compile_expr(fs, m->a);
            if (m->flags & NF_OPTIONAL) opt_jump(fs, 0);
            if (m->flags & NF_COMPUTED) compile_expr(fs, m->b);
            else emit_U(fs, OP_CONST, name_const(fs, m->str));
            emit(fs, OP_DEL_ELEM);
            int j = emit_jump(fs, OP_JMP);
            for (int i = save; i < fs->nopt; i++) patch(fs, fs->opt_patches[i]);
            fs->nopt = save;
            emit(fs, OP_TRUE);
            patch(fs, j);
            return;
        }
        compile_expr(fs, a);
        emit(fs, OP_POP);
        emit(fs, OP_TRUE);
        return;
    }
    if (a->type == N_MEMBER) {
        compile_expr(fs, a->a);
        if (a->flags & NF_COMPUTED) compile_expr(fs, a->b);
        else emit_U(fs, OP_CONST, name_const(fs, a->str));
        emit(fs, OP_DEL_ELEM);
    } else if (a->type == N_IDENT) {
        Ref r = resolve_ref(fs, a->str);
        if (r.kind == REF_GLOBAL) emit_U(fs, OP_DEL_GLOBAL, name_const(fs, a->str));
        else emit(fs, OP_FALSE);
    } else {
        compile_expr(fs, a);
        emit(fs, OP_POP);
        emit(fs, OP_TRUE);
    }
}

static void compile_yield_star(FS *fs, Node *n) {
    bool async = fs->fi->flags & FN_ASYNC;
    compile_expr(fs, n->a);
    emit(fs, async ? OP_GET_ASYNC_ITER : OP_GET_ITER);
    int s = new_slot(fs);
    new_slot(fs);
    new_slot(fs);
    emit_u(fs, OP_PUT_LOC, s + 1);
    emit_u(fs, OP_PUT_LOC, s);
    emit(fs, OP_UNDEF);
    int top = fs->n;
    // received value on the stack: call next(received) -> result
    emit_u(fs, OP_YIELD_STAR_NEXT, s);
    int done = fs->n;
    emit_u32(fs, 0);
    if (async) {
        emit(fs, OP_AWAIT);
        emit_jump_to(fs, OP_JMP, top - 0); // unreachable: async handled in VM
    }
    emit(fs, OP_YIELD);
    emit_jump_to(fs, OP_JMP, top);
    patch(fs, done);
}

static void compile_expr(FS *fs, Node *n) {
    switch (n->type) {
    case N_NUM: {
        double d = n->num;
        if (d == (int32_t)d && !(d == 0 && signbit(d))) {
            emit(fs, OP_INT);
            emit_u32(fs, (uint32_t)(int32_t)d);
        } else
            emit_U(fs, OP_CONST, add_const(fs, V_NUM(d)));
        break;
    }
    case N_BIGINT:
        emit_U(fs, OP_CONST, add_const(fs, V_NUM(n->num)));
        break;
    case N_STR:
        emit_U(fs, OP_CONST, add_const(fs, V_STR(n->str)));
        break;
    case N_TEMPLATE: compile_template(fs, n); break;
    case N_TAGGED: compile_tagged(fs, n); break;
    case N_REGEX:
        set_line(fs, n);
        emit(fs, OP_REGEXP);
        emit_u32(fs, add_const(fs, V_STR(n->str)));
        emit_u32(fs, add_const(fs, V_STR(n->str2)));
        break;
    case N_IDENT: {
        Ref r = resolve_ref(fs, n->str);
        set_line(fs, n);
        emit_load(fs, &r);
        break;
    }
    case N_THIS: emit_this(fs); break;
    case N_NULL: emit(fs, OP_NULL); break;
    case N_TRUE: emit(fs, OP_TRUE); break;
    case N_FALSE: emit(fs, OP_FALSE); break;
    case N_NEWTARGET: emit(fs, OP_NEWTARGET); break;
    case N_ARRAY: compile_array(fs, n); break;
    case N_OBJECT: compile_object(fs, n); break;
    case N_FUNC: compile_function_value(fs, n); break;
    case N_CLASS: compile_class(fs, n); break;
    case N_SEQ:
        for (uint32_t i = 0; i < n->list.n; i++) {
            compile_expr(fs, n->list.items[i]);
            if (i + 1 < n->list.n) emit(fs, OP_POP);
        }
        break;
    case N_UNARY:
        if (n->op == -KW_DELETE) {
            set_line(fs, n);
            compile_delete(fs, n->a);
            break;
        }
        if (n->op == -KW_TYPEOF && n->a->type == N_IDENT) {
            Ref r = resolve_ref(fs, n->a->str);
            if (r.kind == REF_GLOBAL) {
                emit_U(fs, OP_TYPEOF_GLOBAL, name_const(fs, n->a->str));
                break;
            }
        }
        compile_expr(fs, n->a);
        switch (n->op) {
        case TK_BANG: emit(fs, OP_NOT); break;
        case TK_TILDE: emit(fs, OP_BNOT); break;
        case TK_PLUS: emit(fs, OP_PLUS); break;
        case TK_MINUS: emit(fs, OP_NEG); break;
        case -KW_TYPEOF: emit(fs, OP_TYPEOF); break;
        case -KW_VOID: emit(fs, OP_POP); emit(fs, OP_UNDEF); break;
        }
        break;
    case N_UPDATE:
        set_line(fs, n);
        compile_update(fs, n, true);
        break;
    case N_BINARY:
        if (n->op == -KW_IN && n->a->type == N_STR && n->a->str->len && n->a->str->c[0] == '#') {
            compile_expr(fs, n->b);
            emit_U(fs, OP_CONST, add_const(fs, V_STR(n->a->str)));
            emit(fs, OP_PRIVATE_IN);
            break;
        }
        compile_expr(fs, n->a);
        compile_expr(fs, n->b);
        set_line(fs, n);
        emit(fs, binop_of(n->op));
        break;
    case N_LOGICAL: {
        compile_expr(fs, n->a);
        int j = emit_jump(fs, n->op == TK_AND ? OP_JF_KEEP : n->op == TK_OR ? OP_JT_KEEP : OP_JNN_KEEP);
        compile_expr(fs, n->b);
        patch(fs, j);
        break;
    }
    case N_COND: {
        compile_expr(fs, n->a);
        int j = emit_jump(fs, OP_JF);
        compile_expr(fs, n->b);
        int j2 = emit_jump(fs, OP_JMP);
        patch(fs, j);
        compile_expr(fs, n->c);
        patch(fs, j2);
        break;
    }
    case N_ASSIGN:
        set_line(fs, n);
        compile_assign(fs, n, true);
        break;
    case N_CALL:
        compile_call(fs, n);
        break;
    case N_NEW: {
        bool spread;
        compile_expr(fs, n->a);
        compile_args(fs, &n->list, &spread);
        set_line(fs, n);
        if (spread) emit(fs, OP_NEW_ARR);
        else emit_u(fs, OP_NEW, n->list.n);
        break;
    }
    case N_MEMBER:
        if (n->a->type == N_SUPER) {
            emit_this(fs);
            if (n->flags & NF_COMPUTED) {
                compile_expr(fs, n->b);
                emit(fs, OP_GET_SUPER_ELEM);
            } else
                emit_U(fs, OP_GET_SUPER, name_const(fs, n->str));
            break;
        }
        compile_expr(fs, n->a);
        if (n->flags & NF_OPTIONAL) opt_jump(fs, 0);
        set_line(fs, n);
        compile_member_key(fs, n, false);
        break;
    case N_OPTCHAIN: {
        int save = fs->nopt;
        compile_expr(fs, n->a);
        int j = emit_jump(fs, OP_JMP);
        for (int i = save; i < fs->nopt; i++) patch(fs, fs->opt_patches[i]);
        fs->nopt = save;
        emit(fs, OP_UNDEF);
        patch(fs, j);
        break;
    }
    case N_SPREAD:
        lex_error_at(&fs->Rs->P->L, n->line, n->col, "Unexpected token '...'");
    case N_YIELD:
        if (n->flags & NF_DELEGATE) {
            compile_yield_star(fs, n);
            break;
        }
        if (n->a) compile_expr(fs, n->a);
        else emit(fs, OP_UNDEF);
        if (fs->fi->flags & FN_ASYNC) emit(fs, OP_AWAIT); // async generators await the value they yield
        emit(fs, OP_YIELD);
        break;
    case N_AWAIT:
        compile_expr(fs, n->a);
        set_line(fs, n);
        emit(fs, OP_AWAIT);
        break;
    case N_IMPORT_CALL:
        compile_expr(fs, n->a);
        emit(fs, OP_IMPORT);
        break;
    case N_ARRAY_PAT: case N_OBJECT_PAT: case N_ASSIGN_PAT:
        lex_error_at(&fs->Rs->P->L, n->line, n->col, "Invalid destructuring assignment target");
    default:
        lex_error_at(&fs->Rs->P->L, n->line, n->col, "unsupported expression");
    }
}

static void compile_expr_discard(FS *fs, Node *n) {
    if (n->type == N_ASSIGN) {
        set_line(fs, n);
        compile_assign(fs, n, false);
    } else if (n->type == N_UPDATE) {
        set_line(fs, n);
        compile_update(fs, n, false);
    } else {
        compile_expr(fs, n);
        emit(fs, OP_POP);
    }
}

// --- destructuring ---

static void bind_target(FS *fs, Node *t, bool init) {
    if (t->type == N_IDENT) {
        store_name(fs, t->str, false, init);
    } else if (t->type == N_MEMBER) {
        // value is on the stack
        compile_expr(fs, t->a);
        if (t->flags & NF_COMPUTED) {
            compile_expr(fs, t->b);
            emit(fs, OP_ROT3);
            emit(fs, OP_ROT3);
            emit(fs, OP_SET_ELEM);
        } else {
            emit(fs, OP_SWAP);
            emit_U(fs, OP_SET_PROP, name_const(fs, t->str));
        }
        emit(fs, OP_POP);
    } else
        bind_pattern(fs, t, init);
}

static void bind_pattern(FS *fs, Node *p, bool init) {
    switch (p->type) {
    case N_IDENT: case N_MEMBER:
        bind_target(fs, p, init);
        break;
    case N_ASSIGN_PAT: {
        int j = emit_jump(fs, OP_JNOT_UNDEF);
        if (p->a->type == N_IDENT) name_anonymous(fs, p->b, p->a->str);
        compile_expr(fs, p->b);
        patch(fs, j);
        bind_pattern(fs, p->a, init);
        break;
    }
    case N_ARRAY_PAT: {
        emit(fs, OP_GET_ITER);
        int s = new_slot(fs);
        new_slot(fs);
        new_slot(fs);
        emit_u(fs, OP_PUT_LOC, s + 1);
        emit_u(fs, OP_PUT_LOC, s);
        emit(fs, OP_FALSE);
        emit_u(fs, OP_PUT_LOC, s + 2);
        for (uint32_t i = 0; i < p->list.n; i++) {
            Node *e = p->list.items[i];
            if (e->type == N_HOLE) {
                emit_u(fs, OP_ITER_VALUE, s);
                emit(fs, OP_POP);
            } else if (e->type == N_REST) {
                emit_u(fs, OP_ITER_REST, s);
                bind_pattern(fs, e->a, init);
            } else {
                emit_u(fs, OP_ITER_VALUE, s);
                bind_pattern(fs, e, init);
            }
        }
        emit_u(fs, OP_ITER_CLOSE_IF, s);
        break;
    }
    case N_OBJECT_PAT: {
        emit(fs, OP_REQ_COERCIBLE);
        for (uint32_t i = 0; i < p->list.n; i++) {
            Node *pr = p->list.items[i];
            if (pr->op == PK_SPREAD) {
                emit(fs, OP_DUP);
                uint32_t nk = 0;
                for (uint32_t j = 0; j < i; j++) {
                    Node *q = p->list.items[j];
                    if (q->flags & NF_COMPUTED) {
                        compile_expr(fs, q->a);
                        emit(fs, OP_TOKEY);
                    } else
                        emit_U(fs, OP_CONST, name_const(fs, q->a->str));
                    nk++;
                }
                emit_u(fs, OP_REST_PROPS, nk);
                bind_pattern(fs, pr->b, init);
                continue;
            }
            emit(fs, OP_DUP);
            if (pr->flags & NF_COMPUTED) {
                compile_expr(fs, pr->a);
                emit(fs, OP_GET_ELEM);
            } else
                emit_U(fs, OP_GET_PROP, name_const(fs, pr->a->str));
            bind_pattern(fs, pr->b, init);
        }
        emit(fs, OP_POP);
        break;
    }
    default:
        lex_error_at(&fs->Rs->P->L, p->line, p->col, "Invalid destructuring assignment target");
    }
}

// --- statements ---

static Ctl *find_target(FS *fs, Str *label, bool is_continue, int *index) {
    for (int i = fs->nctl - 1; i >= 0; i--) {
        Ctl *c = &fs->ctl[i];
        if (c->kind != CTL_LOOP && c->kind != CTL_SWITCH && c->kind != CTL_LABEL) continue;
        if (label) {
            for (int j = 0; j < c->nlabels; j++)
                if (c->labels[j] == label) {
                    if (is_continue && c->kind != CTL_LOOP) return NULL;
                    *index = i;
                    return c;
                }
            continue;
        }
        if (is_continue && c->kind != CTL_LOOP) continue;
        if (c->kind == CTL_LABEL) continue;
        *index = i;
        return c;
    }
    return NULL;
}

static void compile_var(FS *fs, Node *n) {
    for (uint32_t i = 0; i < n->list.n; i++) {
        Node *d = n->list.items[i];
        set_line(fs, d);
        if (d->b) {
            if (d->a->type == N_IDENT) name_anonymous(fs, d->b, d->a->str);
            compile_expr(fs, d->b);
            bind_pattern(fs, d->a, true);
        } else if (n->op != D_VAR) {
            emit(fs, OP_UNDEF);
            bind_pattern(fs, d->a, true);
        } else if (d->a->type == N_IDENT) {
            Ref r = resolve_ref(fs, d->a->str);
            if (r.kind == REF_GLOBAL && r.var) { // REPL: var x; makes x exist
                emit_U(fs, OP_TYPEOF_GLOBAL, name_const(fs, d->a->str));
                emit(fs, OP_POP);
            }
        }
    }
}

static void compile_for(FS *fs, Node *n) {
    enter_scope(fs, n->scope);
    bool per_iter = n->scope && n->scope->needs_env;
    if (n->a) {
        if (n->a->type == N_VAR) compile_var(fs, n->a);
        else compile_expr_discard(fs, n->a);
    }
    if (per_iter) emit(fs, OP_COPY_ENV);
    int top = fs->n;
    int jend = -1;
    if (n->b) {
        set_line(fs, n->b);
        compile_expr(fs, n->b);
        jend = emit_jump(fs, OP_JF);
    }
    ctl_push(fs, CTL_LOOP);
    compile_stmt(fs, n->d);
    int cont = fs->n;
    if (per_iter) emit(fs, OP_COPY_ENV);
    if (n->c) {
        set_line(fs, n->c);
        compile_expr_discard(fs, n->c);
    }
    emit_jump_to(fs, OP_JMP, top);
    if (jend >= 0) patch(fs, jend);
    ctl_pop_patch(fs, cont);
    leave_scope(fs, n->scope);
}

static void compile_for_in_of(FS *fs, Node *n) {
    bool of = n->type == N_FOROF;
    bool await = n->flags & NF_AWAIT;
    set_line(fs, n);
    compile_expr(fs, n->b);
    int s = new_slot(fs);
    if (of) {
        new_slot(fs);
        emit(fs, await ? OP_GET_ASYNC_ITER : OP_GET_ITER);
        emit_u(fs, OP_PUT_LOC, s + 1);
        emit_u(fs, OP_PUT_LOC, s);
    } else {
        emit(fs, OP_FOR_IN);
        emit_u(fs, OP_PUT_LOC, s);
    }
    int top = fs->n;
    int jend;
    if (await) {
        emit_u(fs, OP_ITER_CALL_NEXT, s);
        emit(fs, OP_AWAIT);
        jend = emit_jump(fs, OP_ITER_RESULT);
        emit(fs, OP_AWAIT);
    } else {
        emit_u(fs, of ? OP_FOR_OF : OP_FOR_IN_NEXT, s);
        jend = fs->n;
        emit_u32(fs, 0);
    }
    ctl_push(fs, CTL_LOOP);
    if (of) fs->ctl[fs->nctl - 1].iter_slot = s;
    enter_scope(fs, n->scope);
    if (n->a->type == N_VAR) bind_pattern(fs, n->a->list.items[0]->a, true);
    else bind_pattern(fs, n->a, false);
    compile_stmt(fs, n->d);
    leave_scope(fs, n->scope);
    int cont = fs->n;
    emit_jump_to(fs, OP_JMP, top);
    patch(fs, jend);
    ctl_pop_patch(fs, cont);
}

static void compile_try(FS *fs, Node *n) {
    if (n->d) {
        // try { try {A} catch {B} } finally {F}
        int jfin = fs->n;
        emit(fs, OP_TRY);
        emit_u32(fs, 0);
        emit_byte(fs, 1);
        ctl_push(fs, CTL_TRY);
        fs->ctl[fs->nctl - 1].finally = n->d;
        if (n->c) {
            Node inner = *n;
            inner.d = NULL;
            compile_try(fs, &inner);
        } else
            compile_stmt(fs, n->a);
        fs->nctl--;
        emit(fs, OP_END_TRY);
        compile_stmt(fs, n->d);
        int jend = emit_jump(fs, OP_JMP);
        patch(fs, jfin + 1);
        int tmp = new_slot(fs);
        emit_u(fs, OP_PUT_LOC, tmp);
        compile_stmt(fs, n->d);
        emit_u(fs, OP_GET_LOC, tmp);
        emit(fs, OP_THROW);
        patch(fs, jend);
        return;
    }
    int jcatch = fs->n;
    emit(fs, OP_TRY);
    emit_u32(fs, 0);
    emit_byte(fs, 0);
    ctl_push(fs, CTL_TRY);
    compile_stmt(fs, n->a);
    fs->nctl--;
    emit(fs, OP_END_TRY);
    int jend = emit_jump(fs, OP_JMP);
    patch(fs, jcatch + 1);
    enter_scope(fs, n->scope);
    if (n->b) bind_pattern(fs, n->b, true);
    else emit(fs, OP_POP);
    compile_stmt(fs, n->c);
    leave_scope(fs, n->scope);
    patch(fs, jend);
}

static void compile_switch(FS *fs, Node *n) {
    compile_expr(fs, n->a);
    int s = new_slot(fs);
    emit_u(fs, OP_PUT_LOC, s);
    enter_scope(fs, n->scope);
    int *jumps = xcalloc(n->list.n + 1, sizeof(int));
    int def = -1;
    for (uint32_t i = 0; i < n->list.n; i++) {
        Node *c = n->list.items[i];
        if (!c->a) {
            def = i;
            continue;
        }
        emit_u(fs, OP_GET_LOC, s);
        compile_expr(fs, c->a);
        emit(fs, OP_SEQ);
        jumps[i] = emit_jump(fs, OP_JT);
    }
    int jdef = emit_jump(fs, OP_JMP);
    ctl_push(fs, CTL_SWITCH);
    for (uint32_t i = 0; i < n->list.n; i++) {
        Node *c = n->list.items[i];
        if ((int)i == def) patch(fs, jdef);
        else patch(fs, jumps[i]);
        compile_stmts(fs, &c->list);
    }
    if (def < 0) patch(fs, jdef);
    ctl_pop_patch(fs, 0);
    free(jumps);
    leave_scope(fs, n->scope);
}

static void compile_return(FS *fs, Node *n) {
    bool async_gen = (fs->fi->flags & (FN_ASYNC | FN_GENERATOR)) == (FN_ASYNC | FN_GENERATOR);
    if (n->a) {
        compile_expr(fs, n->a);
        if (async_gen) emit(fs, OP_AWAIT);
    } else
        emit(fs, OP_UNDEF);
    if (fs->is_derived) {
        emit_this(fs);
    }
    bool has_finally = false;
    for (int i = 0; i < fs->nctl; i++)
        if ((fs->ctl[i].kind == CTL_TRY && fs->ctl[i].finally) || (fs->ctl[i].kind == CTL_LOOP && fs->ctl[i].iter_slot >= 0))
            has_finally = true;
    if (has_finally) {
        int tmp = new_slot(fs), tmp2 = -1;
        if (fs->is_derived) {
            tmp2 = new_slot(fs);
            emit_u(fs, OP_PUT_LOC, tmp2);
        }
        emit_u(fs, OP_PUT_LOC, tmp);
        emit_unwind(fs, -1, false);
        emit_u(fs, OP_GET_LOC, tmp);
        if (tmp2 >= 0) emit_u(fs, OP_GET_LOC, tmp2);
    } else {
        // handlers of this frame are dropped by the return itself
    }
    emit(fs, fs->is_derived ? OP_CTOR_RET : OP_RETURN);
}

static void compile_stmts(FS *fs, NodeList *l) {
    for (uint32_t i = 0; i < l->n; i++) compile_stmt(fs, l->items[i]);
}

static void compile_block_body(FS *fs, NodeList *stmts, Scope *s) {
    enter_scope(fs, s);
    compile_stmts(fs, stmts);
    leave_scope(fs, s);
}

static void compile_stmt(FS *fs, Node *n) {
    if (!n) return;
    set_line(fs, n);
    switch (n->type) {
    case N_EMPTY: case N_DEBUGGER: case N_FUNC_DECL: break;
    case N_EXPR: compile_expr_discard(fs, n->a); break;
    case N_VAR: compile_var(fs, n); break;
    case N_BLOCK: compile_block_body(fs, &n->list, n->scope); break;
    case N_CLASS_DECL:
        compile_class(fs, n);
        store_name(fs, n->str, false, true);
        break;
    case N_IF: {
        compile_expr(fs, n->a);
        int j = emit_jump(fs, OP_JF);
        compile_stmt(fs, n->b);
        if (n->c) {
            int j2 = emit_jump(fs, OP_JMP);
            patch(fs, j);
            compile_stmt(fs, n->c);
            patch(fs, j2);
        } else
            patch(fs, j);
        break;
    }
    case N_WHILE: {
        int top = fs->n;
        compile_expr(fs, n->a);
        int jend = emit_jump(fs, OP_JF);
        ctl_push(fs, CTL_LOOP);
        compile_stmt(fs, n->b);
        emit_jump_to(fs, OP_JMP, top);
        patch(fs, jend);
        ctl_pop_patch(fs, top);
        break;
    }
    case N_DOWHILE: {
        int top = fs->n;
        ctl_push(fs, CTL_LOOP);
        compile_stmt(fs, n->b);
        int cont = fs->n;
        set_line(fs, n->a);
        compile_expr(fs, n->a);
        emit_jump_to(fs, OP_JT, top);
        ctl_pop_patch(fs, cont);
        break;
    }
    case N_FOR: compile_for(fs, n); break;
    case N_FORIN: case N_FOROF: compile_for_in_of(fs, n); break;
    case N_RETURN: compile_return(fs, n); break;
    case N_BREAK: case N_CONTINUE: {
        bool cont = n->type == N_CONTINUE;
        int idx;
        Ctl *c = find_target(fs, n->str, cont, &idx);
        if (!c) {
            if (n->str) {
                size_t len;
                char *u = str_utf8(n->str, &len);
                char msg[160];
                snprintf(msg, sizeof(msg), "Undefined label '%s'", u);
                free(u);
                lex_error_at(&fs->Rs->P->L, n->line, n->col, "%s", msg);
            }
            lex_error_at(&fs->Rs->P->L, n->line, n->col, cont ? "Illegal continue statement" : "Illegal break statement");
        }
        emit_unwind(fs, idx, !cont);
        int j = emit_jump(fs, OP_JMP);
        c = &fs->ctl[idx];
        if (cont) ctl_add(&c->conts, &c->nconts, j);
        else ctl_add(&c->breaks, &c->nbreaks, j);
        break;
    }
    case N_THROW:
        compile_expr(fs, n->a);
        set_line(fs, n);
        emit(fs, OP_THROW);
        break;
    case N_TRY: compile_try(fs, n); break;
    case N_SWITCH: compile_switch(fs, n); break;
    case N_LABEL: {
        if (fs->npending == fs->cappending) {
            fs->cappending = fs->cappending ? fs->cappending * 2 : 4;
            fs->pending_labels = xrealloc(fs->pending_labels, fs->cappending * sizeof(Str *));
        }
        fs->pending_labels[fs->npending++] = n->str;
        Node *a = n->a;
        while (a->type == N_LABEL) {
            if (fs->npending == fs->cappending) {
                fs->cappending *= 2;
                fs->pending_labels = xrealloc(fs->pending_labels, fs->cappending * sizeof(Str *));
            }
            fs->pending_labels[fs->npending++] = a->str;
            a = a->a;
        }
        if (a->type == N_FOR || a->type == N_FORIN || a->type == N_FOROF || a->type == N_WHILE || a->type == N_DOWHILE) {
            compile_stmt(fs, a);
        } else {
            ctl_push(fs, CTL_LABEL);
            compile_stmt(fs, a);
            ctl_pop_patch(fs, 0);
        }
        break;
    }
    default:
        lex_error_at(&fs->Rs->P->L, n->line, n->col, "unsupported statement");
    }
    // labels only apply to the statement right after them
    if (n->type != N_LABEL && fs->npending) {
        free(fs->pending_labels);
        fs->pending_labels = NULL;
        fs->npending = fs->cappending = 0;
    }
}

// --- functions ---

static uint16_t param_length(FuncInfo *fi) {
    uint16_t n = 0;
    for (uint32_t i = 0; i < fi->params.n; i++) {
        int t = fi->params.items[i]->type;
        if (t == N_ASSIGN_PAT || t == N_REST) break;
        n++;
    }
    return n;
}

static void compile_fields_body(FS *fs, FuncInfo *fi) {
    for (uint32_t i = 0; i < fi->body.n; i++) {
        Node *m = fi->body.items[i];
        emit_this(fs);
        if (m->flags & NF_COMPUTED) {
            compile_expr(fs, m->a);
            emit(fs, OP_TOKEY);
        }
        if (m->b) {
            compile_expr(fs, m->b);
            if (!(m->flags & NF_COMPUTED)) name_anonymous(fs, m->b, m->a->str);
        } else
            emit(fs, OP_UNDEF);
        if (m->flags & NF_COMPUTED) emit(fs, OP_DEF_ELEM);
        else emit_U(fs, OP_DEF_FIELD, name_const(fs, m->a->str));
        emit(fs, OP_POP);
    }
    emit(fs, OP_RETURN_UNDEF);
}

static Func *finish_func(FS *fs) {
    Func *f = gc_alloc(sizeof(Func), GC_FUNC);
    f->code = fs->code;
    f->ncode = fs->n;
    f->consts = fs->consts;
    f->nconsts = fs->nconsts;
    f->funcs = fs->funcs;
    f->nfuncs = fs->nfuncs;
    f->lines = fs->lines;
    f->nlines = fs->nlines;
    f->calls = fs->calls;
    f->ncalls = fs->ncalls;
    f->nslots = fs->nslots;
    free(fs->ctl);
    free(fs->opt_patches);
    free(fs->pending_labels);
    return f;
}

static uint32_t add_func(FS *fs, Func *f) {
    if (fs->nfuncs == fs->capfuncs) {
        fs->capfuncs = fs->capfuncs ? fs->capfuncs * 2 : 8;
        fs->funcs = xrealloc(fs->funcs, fs->capfuncs * sizeof(Func *));
    }
    fs->funcs[fs->nfuncs] = f;
    return fs->nfuncs++;
}

static Func *compile_func_into(FS *fs, FuncInfo *fi, Node *klass) {
    if (fi->body.n && fi->body.items[0]->type == N_EXPR && fi->body.items[0]->a->type == N_STR &&
        !(fi->body.items[0]->a->flags & NF_PAREN) && str_eq(fi->body.items[0]->a->str, intern_c("use strict")))
        fs->strict = true;
    Scope *s = fi->scope;
    fs->fi = fi;
    fs->is_derived = (fi->flags & FN_DERIVED) != 0;
    // parameters take the first slots
    uint32_t np = fi->params.n;
    fs->nslots = np;
    for (uint32_t i = 0; i < np; i++) {
        Node *p = fi->params.items[i];
        if (p->type == N_IDENT) {
            Var *v = scope_find(s, p->str);
            if (v && !v->captured && v->slot < 0 && v->kind == V_PARAM) v->slot = i;
        }
    }
    fs->scope = s->parent;
    scope_alloc(fs, s);
    fs->scope = s;
    if (s->needs_env) emit_u(fs, OP_PUSH_ENV, s->env_size);
    Str *s_this = fs->Rs->s_this;
    Var *tv = scope_find(s, s_this);
    if (tv) {
        if (fs->is_derived) emit(fs, OP_EMPTY);
        else emit(fs, OP_THIS);
        Ref r = resolve_ref(fs, s_this);
        if (tv->captured || fs->is_derived) emit_store(fs, &r, false, true);
        else emit(fs, OP_POP);
    }
    for (int i = 0; i < s->nvars; i++) {
        Var *v = s->vars[i];
        if (v->kind == V_ARGS) {
            emit(fs, OP_ARGUMENTS);
            Ref r = resolve_ref(fs, v->name);
            emit_store(fs, &r, false, true);
        } else if (v->kind == V_CALLEE) {
            emit(fs, OP_CALLEE);
            Ref r = resolve_ref(fs, v->name);
            emit_store(fs, &r, false, true);
        }
    }
    if ((fi->flags & FN_CTOR) && !fs->is_derived && klass && klass->d) emit(fs, OP_INIT_FIELDS);
    // parameters
    for (uint32_t i = 0; i < np; i++) {
        Node *p = fi->params.items[i];
        if (p->type == N_IDENT) {
            Var *v = scope_find(s, p->str);
            if (v && v->captured) {
                emit_u(fs, OP_GET_LOC, i);
                Ref r = resolve_ref(fs, p->str);
                emit_store(fs, &r, false, true);
            }
            continue;
        }
        if (p->type == N_REST) {
            emit_u(fs, OP_REST, i);
            bind_pattern(fs, p->a, true);
            continue;
        }
        emit_u(fs, OP_GET_LOC, i);
        bind_pattern(fs, p, true);
    }
    // lexical declarations start uninitialized
    for (int i = 0; i < s->nvars; i++) {
        Var *v = s->vars[i];
        if ((v->kind == V_LET || v->kind == V_CONST || v->kind == V_CLASS) && !v->global) {
            emit(fs, OP_EMPTY);
            Ref r = resolve_ref(fs, v->name);
            emit_store(fs, &r, false, true);
        }
    }
    for (uint32_t i = 0; i < s->fdecls.n; i++) {
        Node *f = s->fdecls.items[i];
        uint32_t idx = compile_function(fs, f->fn, NULL);
        emit_U(fs, OP_CLOSURE, idx);
        store_name(fs, f->fn->name, false, true);
    }
    if (fi->flags & FN_FIELDS) {
        compile_fields_body(fs, fi);
    } else if (fi->is_class_ctor && !klass->c && fs->is_derived) {
        // constructor(...args) { super(...args); }
        emit_u(fs, OP_REST, 0);
        emit(fs, OP_SUPER_CALL_ARR);
        emit(fs, OP_RETURN);
    } else if (fi->expr_body) {
        set_line(fs, fi->expr_body);
        compile_expr(fs, fi->expr_body);
        emit(fs, OP_RETURN);
    } else if (fs->Rs->repl && fi->scope && fi->scope->is_program && fi->body.n &&
               fi->body.items[fi->body.n - 1]->type == N_EXPR) {
        // the REPL and -p: the program's value is its last expression's
        Node *last = fi->body.items[fi->body.n - 1];
        for (uint32_t i = 0; i + 1 < fi->body.n; i++) compile_stmt(fs, fi->body.items[i]);
        set_line(fs, last);
        compile_expr(fs, last->a);
        emit(fs, OP_RETURN);
    } else {
        compile_stmts(fs, &fi->body);
        if (fs->is_derived) {
            emit_this(fs);
            emit(fs, OP_RETURN);
        } else
            emit(fs, OP_RETURN_UNDEF);
    }
    Func *f = finish_func(fs);
    f->nparams = np;
    f->length = param_length(fi);
    f->flags = fi->flags;
    if (fs->strict) f->flags |= FN_STRICT;
    f->name = fi->name ? fi->name : intern_c("");
    f->start = fi->start;
    f->end = fi->end;
    f->source = fs->Rs->P->source;
    f->file = str_c(fs->Rs->P->L.file);
    return f;
}

static uint32_t compile_function(FS *parent, FuncInfo *fi, Node *klass) {
    FS fs = {0};
    fs.parent = parent;
    fs.Rs = parent->Rs;
    fs.strict = parent->strict || klass || fi->klass || (fi->flags & FN_CLASS);
    Func *f = compile_func_into(&fs, fi, klass ? klass : fi->klass);
    return add_func(parent, f);
}

// --- disassembler (js --dump) ---

static void dump_func(Func *f, int depth) {
    char *name = str_utf8(f->name, NULL);
    printf("%*sfunction %s (params %u, slots %u, %u bytes)\n", depth * 2, "", *name ? name : "<anonymous>",
           f->nparams, f->nslots, f->ncode);
    free(name);
    uint32_t pc = 0, li = 0;
    while (pc < f->ncode) {
        while (li + 1 < f->nlines && f->lines[li] <= pc) {
            printf("%*s  ; line %u\n", depth * 2, "", f->lines[li + 1]);
            li += 2;
        }
        int op = f->code[pc];
        printf("%*s  %5u  %-16s", depth * 2, "", pc, op < OP__COUNT ? op_names[op] : "?");
        pc++;
        for (const char *o = op_operands(op); *o; o++) {
            if (*o == 'b') {
                printf(" %u", f->code[pc]);
                pc++;
            } else if (*o == 'u') {
                printf(" %u", f->code[pc] | f->code[pc + 1] << 8);
                pc += 2;
            } else if (*o == 'U') {
                uint32_t v;
                memcpy(&v, f->code + pc, 4);
                pc += 4;
                if ((op == OP_CONST || op == OP_GET_GLOBAL || op == OP_SET_GLOBAL || op == OP_GET_PROP ||
                     op == OP_GET_PROP2 || op == OP_SET_PROP || op == OP_DEF_FIELD || op == OP_TYPEOF_GLOBAL ||
                     op == OP_GET_SUPER || op == OP_DEF_GLOBAL) &&
                    v < f->nconsts) {
                    Value c = f->consts[v];
                    if (c.tag == T_STR) {
                        char *u = str_utf8(c.s, NULL);
                        printf(" \"%s\"", u);
                        free(u);
                    } else if (c.tag == T_NUM) {
                        char b[40];
                        num_format(c.n, b);
                        printf(" %s", b);
                    }
                } else
                    printf(" %u", v);
            } else if (*o == 'i') {
                int32_t v;
                memcpy(&v, f->code + pc, 4);
                pc += 4;
                if (op == OP_INT) printf(" %d", v);
                else printf(" -> %u", (unsigned)(pc + v));
            }
        }
        printf("\n");
    }
    for (uint32_t i = 0; i < f->nfuncs; i++) dump_func(f->funcs[i], depth + 1);
}

// Compiles a whole script. On a syntax error returns NULL and fills err.
static Func *compile_script(const char *src, size_t len, const char *file, bool repl, char *err, size_t errsz,
                            uint32_t *eline, uint32_t *ecol) {
    jmp_buf fail;
    Parser *P = xcalloc(1, sizeof(Parser));
    Resolver Rs = {0};
    Rs.P = P;
    Rs.repl = repl;
    Rs.s_this = intern_c("this");
    Rs.s_arguments = intern_c("arguments");
    Func *result = NULL;
    lex_init(&P->L, src, (uint32_t)len, file, &fail);
    P->source = str_from_utf8(src, len);
    if (setjmp(fail) == 0) {
        FuncInfo *fi;
        parse_program(P, &fi);
        if (P->top_await) fi->flags |= FN_ASYNC;
        // the program is a function too (async if it uses top-level await)
        Scope *s = xcalloc(1, sizeof(Scope));
        s->is_func = true;
        s->is_program = true;
        s->fscope = s;
        s->fi = fi;
        s->next_alloc = Rs.all;
        Rs.all = s;
        fi->scope = s;
        Rs.cur = s;
        for (uint32_t i = 0; i < fi->body.n; i++) hoist_vars(&Rs, fi->body.items[i], s);
        declare_lexical(&Rs, s, &fi->body);
        resolve_list(&Rs, &fi->body);
        // top-level await makes the program async
        FS fs = {0};
        fs.Rs = &Rs;
        fi->name = intern_c("");
        result = compile_func_into(&fs, fi, NULL);
    } else {
        snprintf(err, errsz, "%s", P->L.err);
        if (eline) *eline = P->L.err_line;
        if (ecol) *ecol = P->L.err_col;
    }
    scopes_free(Rs.all);
    parser_free(P);
    free(P);
    return result;
}
