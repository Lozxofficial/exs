// The compiler: a syntax tree to bytecode.
//
// First a pass over the whole tree finds each scope's names (symtable):
// which are local, global, captured by a nested function (cells) or taken
// from an enclosing one (free). Then each module, function, class body,
// lambda and comprehension is compiled to its own code object.
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include "ast.h"
#include "ops.h"

// --- scopes ---

enum { SC_MODULE, SC_FUNCTION, SC_CLASS };
enum { F_LOCAL = 1, F_PARAM = 2, F_GLOBAL = 4, F_NONLOCAL = 8, F_USE = 16, F_CELL = 32, F_FREE = 64 };

typedef struct { Obj *name; int flags; } Sym;
typedef struct Scope {
    int kind;
    struct Scope *parent;
    Obj *name;
    Sym *syms;
    int nsyms, cap;
    int generator, comprehension, lambda, has_annotations;
    struct Scope **kids;
    int nkids, kidcap;
} Scope;

static jmp_buf cjb;
static Obj *cerr;
static const char *cfile;
static const char *csrc;

__attribute__((noreturn)) static void cerror(int line, const char *fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    Obj *e = new_exception(SyntaxError, new_strz(msg));
    Obj *d = ((InstanceObj *)e)->dict;
    dict_set_str(d, "lineno", new_int(line));
    dict_set_str(d, "filename", new_strz(cfile));
    dict_set_str(d, "msg", new_strz(msg));
    const char *s = csrc;
    for (int l = 1; l < line && *s; s++)
        if (*s == '\n') l++;
    const char *e2 = strchr(s, '\n');
    dict_set_str(d, "text", new_str(s, e2 ? e2 - s : (int64_t)strlen(s)));
    cerr = e;
    longjmp(cjb, 1);
}

static Scope *new_scope(int kind, Scope *parent, Obj *name) {
    Scope *s = arena_alloc(sizeof(Scope));
    s->kind = kind;
    s->parent = parent;
    s->name = name;
    if (parent) {
        if (parent->nkids == parent->kidcap) {
            int cap = parent->kidcap ? parent->kidcap * 2 : 4;
            Scope **k = arena_alloc(cap * sizeof(Scope *));
            if (parent->nkids) memcpy(k, parent->kids, parent->nkids * sizeof(Scope *));
            parent->kids = k;
            parent->kidcap = cap;
        }
        parent->kids[parent->nkids++] = s;
    }
    return s;
}

static Sym *lookup(Scope *s, Obj *name) {
    for (int i = 0; i < s->nsyms; i++)
        if (s->syms[i].name == name || str_eq(s->syms[i].name, name)) return &s->syms[i];
    return NULL;
}

static Sym *add_sym(Scope *s, Obj *name, int flags) {
    Sym *y = lookup(s, name);
    if (y) {
        y->flags |= flags;
        return y;
    }
    if (s->nsyms == s->cap) {
        int cap = s->cap ? s->cap * 2 : 8;
        Sym *n = arena_alloc(cap * sizeof(Sym));
        if (s->nsyms) memcpy(n, s->syms, s->nsyms * sizeof(Sym));
        s->syms = n;
        s->cap = cap;
    }
    y = &s->syms[s->nsyms++];
    y->name = intern_str(name);
    y->flags = flags;
    return y;
}

static void sym_def(Scope *s, Obj *name, int line) {
    Sym *y = lookup(s, name);
    if (y && (y->flags & F_GLOBAL)) return;
    if (y && (y->flags & F_NONLOCAL)) return;
    add_sym(s, name, F_LOCAL);
    (void)line;
}

static void sym_use(Scope *s, Obj *name) { add_sym(s, name, F_USE); }

static void scan_expr(Scope *s, Node *n);
static void scan_stmts(Scope *s, NodeList *l);

static void scan_target(Scope *s, Node *t) {
    if (!t) return;
    switch (t->kind) {
    case E_NAME: sym_def(s, t->v, t->line); break;
    case E_TUPLE: case E_LIST:
        for (int i = 0; i < t->list.n; i++) scan_target(s, t->list.xs[i]);
        break;
    case E_STARRED: scan_target(s, t->a); break;
    case E_ATTR: scan_expr(s, t->a); break;
    case E_SUBSCR: scan_expr(s, t->a); scan_expr(s, t->b); break;
    default: scan_expr(s, t);
    }
}

static void scan_args_defaults(Scope *s, Args *a) {
    for (int i = 0; i < a->args.n; i++) scan_expr(s, a->args.xs[i]->a);
    for (int i = 0; i < a->kwonly.n; i++) scan_expr(s, a->kwonly.xs[i]->a);
}

static void scan_params(Scope *f, Args *a) {
    for (int i = 0; i < a->args.n; i++) add_sym(f, a->args.xs[i]->v, F_LOCAL | F_PARAM);
    for (int i = 0; i < a->kwonly.n; i++) add_sym(f, a->kwonly.xs[i]->v, F_LOCAL | F_PARAM);
    if (a->vararg) add_sym(f, a->vararg, F_LOCAL | F_PARAM);
    if (a->kwarg) add_sym(f, a->kwarg, F_LOCAL | F_PARAM);
}

static void scan_comprehension(Scope *s, Node *n) {
    // the first iterable is evaluated outside, the rest inside the comprehension's scope
    Node *g0 = n->list.xs[0];
    scan_expr(s, g0->b);
    Scope *c = new_scope(SC_FUNCTION, s, intern(n->kind == E_GENEXP ? "<genexpr>" : n->kind == E_LISTCOMP ? "<listcomp>"
                                                  : n->kind == E_SETCOMP ? "<setcomp>" : "<dictcomp>"));
    c->comprehension = 1;
    c->generator = n->kind == E_GENEXP;
    n->scope = c;
    add_sym(c, intern(".0"), F_LOCAL | F_PARAM);
    for (int i = 0; i < n->list.n; i++) {
        Node *g = n->list.xs[i];
        if (i) scan_expr(c, g->b);
        scan_target(c, g->a);
        for (int j = 0; j < g->list.n; j++) scan_expr(c, g->list.xs[j]);
    }
    scan_expr(c, n->a);
    if (n->b) scan_expr(c, n->b);
}

static void scan_pattern(Scope *s, Node *p) {
    if (!p) return;
    switch (p->kind) {
    case PAT_VALUE: scan_expr(s, p->a); break;
    case PAT_CAPTURE: case PAT_STAR: if (p->v) sym_def(s, p->v, p->line); break;
    case PAT_WILDCARD: break;
    case PAT_SEQUENCE: case PAT_OR:
        for (int i = 0; i < p->list.n; i++) scan_pattern(s, p->list.xs[i]);
        break;
    case PAT_MAPPING:
        for (int i = 0; i < p->list.n; i++) {
            scan_expr(s, p->list.xs[i]);
            scan_pattern(s, p->list2.xs[i]);
        }
        if (p->v) sym_def(s, p->v, p->line);
        break;
    case PAT_CLASS:
        scan_expr(s, p->a);
        for (int i = 0; i < p->list.n; i++) scan_pattern(s, p->list.xs[i]);
        for (int i = 0; i < p->final.n; i++) scan_pattern(s, p->final.xs[i]);
        break;
    case PAT_AS:
        scan_pattern(s, p->a);
        sym_def(s, p->v, p->line);
        break;
    }
}

static void scan_expr(Scope *s, Node *n) {
    if (!n) return;
    switch (n->kind) {
    case E_NAME:
        sym_use(s, n->v);
        if (s->kind == SC_FUNCTION && s->parent && (str_eqz(n->v, "super") || str_eqz(n->v, "__class__"))) {
            // a method using super() gets __class__ from the class
            Scope *p = s->parent;
            if (p->kind == SC_CLASS) {
                add_sym(s, intern("__class__"), F_USE);
                add_sym(p, intern("__class__"), F_LOCAL);
            }
        }
        break;
    case E_CONST: break;
    case E_JOINEDSTR:
        for (int i = 0; i < n->list.n; i++) scan_expr(s, n->list.xs[i]);
        break;
    case E_FORMATTED: scan_expr(s, n->a); scan_expr(s, n->b); break;
    case E_TUPLE: case E_LIST: case E_SET: case E_BOOLOP:
        for (int i = 0; i < n->list.n; i++) scan_expr(s, n->list.xs[i]);
        break;
    case E_DICT:
        for (int i = 0; i < n->list.n; i++) {
            scan_expr(s, n->list.xs[i]);
            scan_expr(s, n->list2.xs[i]);
        }
        break;
    case E_STARRED: case E_ATTR: case E_UNARY: case E_KEYWORD: case E_AWAIT: scan_expr(s, n->a); break;
    case E_SUBSCR: case E_BINOP: scan_expr(s, n->a); scan_expr(s, n->b); break;
    case E_SLICE: scan_expr(s, n->a); scan_expr(s, n->b); scan_expr(s, n->c); break;
    case E_CALL:
        scan_expr(s, n->a);
        for (int i = 0; i < n->list.n; i++) scan_expr(s, n->list.xs[i]);
        for (int i = 0; i < n->list2.n; i++) scan_expr(s, n->list2.xs[i]);
        break;
    case E_COMPARE:
        scan_expr(s, n->a);
        for (int i = 0; i < n->list2.n; i++) scan_expr(s, n->list2.xs[i]);
        break;
    case E_IFEXP: scan_expr(s, n->a); scan_expr(s, n->b); scan_expr(s, n->c); break;
    case E_LAMBDA: {
        scan_args_defaults(s, n->args);
        Scope *f = new_scope(SC_FUNCTION, s, intern("<lambda>"));
        f->lambda = 1;
        n->scope = f;
        scan_params(f, n->args);
        scan_expr(f, n->a);
        break;
    }
    case E_LISTCOMP: case E_SETCOMP: case E_DICTCOMP: case E_GENEXP:
        scan_comprehension(s, n);
        break;
    case E_YIELD: case E_YIELDFROM:
        if (s->kind != SC_FUNCTION || s->lambda) {
            if (s->kind == SC_FUNCTION && s->lambda) s->generator = 1;
            else cerror(n->line, "'yield' outside function");
        }
        if (s->comprehension && !s->generator) cerror(n->line, "'yield' inside list comprehension");
        s->generator = 1;
        scan_expr(s, n->a);
        break;
    case E_NAMEDEXPR: {
        // binds in the nearest scope that isn't a comprehension
        Scope *t = s;
        while (t->comprehension) t = t->parent;
        if (t->kind == SC_CLASS && s != t)
            cerror(n->line, "assignment expression within a comprehension cannot be used in a class body");
        sym_def(t, n->a->v, n->line);
        if (t != s) sym_use(s, n->a->v);
        scan_expr(s, n->b);
        break;
    }
    default: break;
    }
}

static void scan_stmt(Scope *s, Node *n) {
    switch (n->kind) {
    case S_EXPR: scan_expr(s, n->a); break;
    case S_ASSIGN:
        scan_expr(s, n->a);
        for (int i = 0; i < n->list.n; i++) scan_target(s, n->list.xs[i]);
        break;
    case S_AUGASSIGN:
        scan_expr(s, n->b);
        scan_target(s, n->a);
        if (n->a->kind == E_NAME) sym_use(s, n->a->v);
        break;
    case S_ANNASSIGN:
        if (n->c) scan_expr(s, n->c);
        if (n->a->kind == E_NAME) {
            if (n->c || s->kind != SC_FUNCTION) sym_def(s, n->a->v, n->line);
            else sym_def(s, n->a->v, n->line);   // "x: int" makes x local in a function
            if (s->kind != SC_FUNCTION) {
                s->has_annotations = 1;
                scan_expr(s, n->b);
            }
        } else scan_target(s, n->a);
        break;
    case S_IF: case S_WHILE:
        scan_expr(s, n->a);
        scan_stmts(s, &n->body);
        scan_stmts(s, &n->orelse);
        break;
    case S_FOR:
        scan_expr(s, n->b);
        scan_target(s, n->a);
        scan_stmts(s, &n->body);
        scan_stmts(s, &n->orelse);
        break;
    case S_RETURN:
        if (s->kind != SC_FUNCTION) cerror(n->line, "'return' outside function");
        scan_expr(s, n->a);
        break;
    case S_RAISE: scan_expr(s, n->a); scan_expr(s, n->b); break;
    case S_DEL:
        for (int i = 0; i < n->list.n; i++) scan_target(s, n->list.xs[i]);
        break;
    case S_GLOBAL: case S_NONLOCAL:
        for (int i = 0; i < n->list.n; i++) {
            Obj *name = n->list.xs[i]->v;
            Sym *y = lookup(s, name);
            if (n->kind == S_NONLOCAL && s->kind == SC_MODULE)
                cerror(n->line, "nonlocal declaration not allowed at module level");
            if (y && (y->flags & F_PARAM))
                cerror(n->line, "name '%s' is parameter and %s", S(name)->s, n->kind == S_GLOBAL ? "global" : "nonlocal");
            if (y && (y->flags & (F_LOCAL | F_USE)) && !(y->flags & (F_GLOBAL | F_NONLOCAL)))
                cerror(n->line, "name '%s' is %s prior to %s declaration", S(name)->s,
                       (y->flags & F_LOCAL) ? "assigned to" : "used", n->kind == S_GLOBAL ? "global" : "nonlocal");
            if (s->kind != SC_MODULE) add_sym(s, name, n->kind == S_GLOBAL ? F_GLOBAL : F_NONLOCAL);
        }
        break;
    case S_ASSERT: scan_expr(s, n->a); scan_expr(s, n->b); break;
    case S_IMPORT:
        for (int i = 0; i < n->list.n; i++) {
            Node *a = n->list.xs[i];
            if (a->v2) sym_def(s, a->v2, n->line);
            else {
                const char *full = S(a->v)->s, *dot = strchr(full, '.');
                sym_def(s, dot ? new_str(full, dot - full) : a->v, n->line);
            }
        }
        break;
    case S_IMPORTFROM:
        if (n->v2) {
            if (s->kind != SC_MODULE) cerror(n->line, "import * only allowed at module level");
            break;
        }
        for (int i = 0; i < n->list.n; i++) {
            Node *a = n->list.xs[i];
            sym_def(s, a->v2 ? a->v2 : a->v, n->line);
        }
        break;
    case S_FUNCDEF: {
        for (int i = 0; i < n->list.n; i++) scan_expr(s, n->list.xs[i]);
        scan_args_defaults(s, n->args);
        sym_def(s, n->v, n->line);
        Scope *f = new_scope(SC_FUNCTION, s, n->v);
        n->scope = f;
        scan_params(f, n->args);
        scan_stmts(f, &n->body);
        break;
    }
    case S_CLASSDEF: {
        for (int i = 0; i < n->list.n; i++) scan_expr(s, n->list.xs[i]);
        for (int i = 0; i < n->list2.n; i++) scan_expr(s, n->list2.xs[i]);
        for (int i = 0; i < n->orelse.n; i++) scan_expr(s, n->orelse.xs[i]->a);
        sym_def(s, n->v, n->line);
        Scope *c = new_scope(SC_CLASS, s, n->v);
        n->scope = c;
        scan_stmts(c, &n->body);
        break;
    }
    case S_TRY:
        scan_stmts(s, &n->body);
        for (int i = 0; i < n->list.n; i++) {
            Node *h = n->list.xs[i];
            scan_expr(s, h->a);
            if (h->v) sym_def(s, h->v, h->line);
            scan_stmts(s, &h->body);
        }
        scan_stmts(s, &n->orelse);
        scan_stmts(s, &n->final);
        break;
    case S_WITH:
        for (int i = 0; i < n->list.n; i++) {
            scan_expr(s, n->list.xs[i]->a);
            scan_target(s, n->list.xs[i]->b);
        }
        scan_stmts(s, &n->body);
        break;
    case S_MATCH:
        scan_expr(s, n->a);
        for (int i = 0; i < n->list.n; i++) {
            Node *c = n->list.xs[i];
            scan_pattern(s, c->a);
            scan_expr(s, c->b);
            scan_stmts(s, &c->body);
        }
        break;
    default: break;
    }
}

static void scan_stmts(Scope *s, NodeList *l) {
    for (int i = 0; i < l->n; i++) scan_stmt(s, l->xs[i]);
}

// finds the function scope a free name comes from and marks the path
static int resolve_free(Scope *s, Obj *name) {
    int is_class_cell = str_eqz(name, "__class__");
    Scope *def = NULL;
    for (Scope *p = s->parent; p; p = p->parent) {
        if (p->kind == SC_MODULE) return 0;
        if (p->kind == SC_CLASS && !is_class_cell) continue;
        Sym *y = lookup(p, name);
        if (!y) continue;
        if (y->flags & F_GLOBAL) return 0;
        if (y->flags & F_NONLOCAL) continue;
        if (y->flags & (F_LOCAL | F_PARAM)) {
            def = p;
            break;
        }
    }
    if (!def) return 0;
    add_sym(def, name, F_CELL);
    for (Scope *p = s; p != def; p = p->parent) add_sym(p, name, F_FREE);
    return 1;
}

static void resolve(Scope *s) {
    if (s->kind != SC_MODULE) {
        for (int i = 0; i < s->nsyms; i++) {
            Sym *y = &s->syms[i];
            Obj *name = y->name;
            if (y->flags & F_NONLOCAL) {
                if (!resolve_free(s, name)) cerror(1, "no binding for nonlocal '%s' found", S(name)->s);
                s->syms[i].flags = (s->syms[i].flags & ~F_LOCAL) | F_FREE;
                continue;
            }
            if (s->kind == SC_CLASS && str_eqz(name, "__class__")) continue;
            if ((y->flags & F_USE) && !(y->flags & (F_LOCAL | F_PARAM | F_GLOBAL)))
                resolve_free(s, name);
        }
    }
    for (int i = 0; i < s->nkids; i++) resolve(s->kids[i]);
}

// --- code generation ---

typedef struct { int kind, l1, l2; Node *n; } FBlock;
enum { FB_WHILE, FB_FOR, FB_TRY, FB_FINALLY, FB_HANDLER, FB_WITH, FB_HANDLER_NAMED };

typedef struct Unit {
    Scope *scope;
    uint32_t *ops;
    int *lines;
    int nops, cap;
    Obj *consts, *names, *namemap, *varnames, *varmap;
    Obj *cellvars, *freevars;
    int *labels;
    int nlabels, labcap;
    FBlock fb[64];
    int nfb;
    int line, firstline;
    Obj *qualname;
    int tmp;
    struct Unit *prev;
} Unit;

static Unit *u;
static Unit *print_unit;    // the interactive prompt's code: expression statements print
static Obj *keepalive;     // a list holding what the compiler made, so nothing is collected

static int emit(int op, int arg) {
    if (u->nops == u->cap) {
        u->cap = u->cap ? u->cap * 2 : 64;
        u->ops = xrealloc(u->ops, u->cap * sizeof(uint32_t));
        u->lines = xrealloc(u->lines, u->cap * sizeof(int));
    }
    if (arg < 0 || arg >= (1 << 24)) cerror(u->line, "too many names or constants");
    u->ops[u->nops] = (uint32_t)op | ((uint32_t)arg << 8);
    u->lines[u->nops] = u->line;
    return u->nops++;
}
#define emit0(op) emit(op, 0)

static int new_label(void) {
    if (u->nlabels == u->labcap) {
        u->labcap = u->labcap ? u->labcap * 2 : 16;
        u->labels = xrealloc(u->labels, u->labcap * sizeof(int));
    }
    u->labels[u->nlabels] = -1;
    return u->nlabels++;
}
static void place(int l) { u->labels[l] = u->nops; }

static int add_const(Obj *v) {
    ListObj *c = L(u->consts);
    for (int64_t i = 0; i < c->n; i++) {
        Obj *x = c->items[i];
        if (x == v) return (int)i;
        // the same str or int value (but not 1 vs True vs 1.0)
        if (TYPE(x) == TYPE(v) && (IS(v, str) || IS(v, int)) && eq(x, v) == 1) return (int)i;
    }
    list_append(u->consts, v);
    return (int)(c->n - 1);
}

static int index_in(Obj *list, Obj *map, Obj *name) {
    Obj *i = dict_get(map, name);
    if (i) return (int)I(i)->v;
    list_append(list, name);
    dict_set(map, name, new_int(L(list)->n - 1));
    return (int)(L(list)->n - 1);
}
static int add_name(Obj *name) { return index_in(u->names, u->namemap, name); }

static int list_index(Obj *list, Obj *name) {
    for (int64_t i = 0; i < L(list)->n; i++)
        if (str_eq(L(list)->items[i], name)) return (int)i;
    return -1;
}

static void load_const(Obj *v) { emit(LOAD_CONST, add_const(v)); }

static void unit_push(Scope *s, Obj *qualname, int line) {
    Unit *n = xcalloc(1, sizeof(Unit));
    n->scope = s;
    n->prev = u;
    n->consts = new_list(0);
    n->names = new_list(0);
    n->namemap = new_dict();
    n->varnames = new_list(0);
    n->varmap = new_dict();
    n->cellvars = new_list(0);
    n->freevars = new_list(0);
    n->qualname = qualname;
    n->line = n->firstline = line;
    list_append(keepalive, n->consts);
    list_append(keepalive, n->names);
    list_append(keepalive, n->namemap);
    list_append(keepalive, n->varnames);
    list_append(keepalive, n->varmap);
    list_append(keepalive, n->cellvars);
    list_append(keepalive, n->freevars);
    if (qualname) list_append(keepalive, qualname);
    u = n;
    for (int i = 0; i < s->nsyms; i++) {
        Sym *y = &s->syms[i];
        if (y->flags & F_CELL) list_append(n->cellvars, y->name);
        if ((y->flags & F_FREE) && !(y->flags & F_CELL)) list_append(n->freevars, y->name);
    }
}

static int fast_index(Obj *name) { return index_in(u->varnames, u->varmap, name); }

static int deref_index(Obj *name) {
    int i = list_index(u->cellvars, name);
    if (i >= 0) return i;
    i = list_index(u->freevars, name);
    if (i >= 0) return (int)L(u->cellvars)->n + i;
    cerror(u->line, "internal error: no cell for '%s'", S(name)->s);
    return 0;
}

enum { CTX_LOAD, CTX_STORE, CTX_DEL };

static void name_op(Obj *name, int ctx) {
    Scope *s = u->scope;
    Sym *y = lookup(s, name);
    int f = y ? y->flags : 0;
    if (s->kind == SC_FUNCTION) {
        if (f & F_GLOBAL) goto global;
        if (f & (F_CELL | F_FREE)) {
            emit(ctx == CTX_LOAD ? LOAD_DEREF : ctx == CTX_STORE ? STORE_DEREF : DELETE_DEREF, deref_index(name));
            return;
        }
        if (f & (F_LOCAL | F_PARAM)) {
            emit(ctx == CTX_LOAD ? LOAD_FAST : ctx == CTX_STORE ? STORE_FAST : DELETE_FAST, fast_index(name));
            return;
        }
        goto global;
    }
    if (s->kind == SC_CLASS) {
        if (f & F_GLOBAL) goto global;
        if ((f & F_FREE) && !(f & F_LOCAL)) {
            if (ctx == CTX_LOAD) emit(LOAD_CLASSDEREF, deref_index(name));
            else emit(ctx == CTX_STORE ? STORE_DEREF : DELETE_DEREF, deref_index(name));
            return;
        }
    }
    emit(ctx == CTX_LOAD ? LOAD_NAME : ctx == CTX_STORE ? STORE_NAME : DELETE_NAME, add_name(name));
    return;
global:
    emit(ctx == CTX_LOAD ? LOAD_GLOBAL : ctx == CTX_STORE ? STORE_GLOBAL : DELETE_GLOBAL, add_name(name));
}

// a hidden variable (for match statements)
static Obj *new_tmp(void) {
    char buf[32];
    snprintf(buf, sizeof buf, ".t%d", u->tmp++);
    Obj *name = intern(buf);
    add_sym(u->scope, name, F_LOCAL);
    return name;
}

static void expr(Node *n);
static void stmts(NodeList *l);
static void stmt(Node *n);
static Code *finish_unit(int argcount, int posonly, int kwonly, int flags);

static void set_line(Node *n) {
    if (n && n->line) u->line = n->line;
}

static int stack_effect(int op, int arg, int jump) {
    switch (op) {
    case NOP: case ROT_TWO: case ROT_THREE: case ROT_FOUR: return 0;
    case POP_TOP: return -1;
    case DUP_TOP: return 1;
    case DUP_TOP_TWO: return 2;
    case LOAD_CONST: case LOAD_FAST: case LOAD_DEREF: case LOAD_CLASSDEREF: case LOAD_CLOSURE:
    case LOAD_GLOBAL: case LOAD_NAME: case LOAD_ASSERTION_ERROR: case LOAD_BUILTIN: return 1;
    case STORE_FAST: case STORE_DEREF: case STORE_GLOBAL: case STORE_NAME: return -1;
    case DELETE_FAST: case DELETE_DEREF: case DELETE_GLOBAL: case DELETE_NAME: return 0;
    case LOAD_ATTR: return 0;
    case STORE_ATTR: return -2;
    case DELETE_ATTR: return -1;
    case LOAD_METHOD: return 1;
    case CALL_METHOD: return -arg - 1;
    case BINARY_SUBSCR: return -1;
    case STORE_SUBSCR: return -3;
    case DELETE_SUBSCR: return -2;
    case BUILD_SLICE: return 1 - arg;
    case BINARY_OP: case INPLACE_OP: case COMPARE_OP: return -1;
    case UNARY_OP: return 0;
    case JUMP: return 0;
    case POP_JUMP_IF_FALSE: case POP_JUMP_IF_TRUE: return -1;
    case JUMP_IF_FALSE_OR_POP: case JUMP_IF_TRUE_OR_POP: return jump ? 0 : -1;
    case GET_ITER: return 0;
    case FOR_ITER: return jump ? -1 : 1;
    case BUILD_TUPLE: case BUILD_LIST: case BUILD_SET: case BUILD_STRING: return 1 - arg;
    case BUILD_MAP: return 1 - 2 * arg;
    case LIST_APPEND: case SET_ADD: case LIST_EXTEND: case SET_UPDATE: case DICT_UPDATE: case DICT_MERGE: return -1;
    case MAP_ADD: return -2;
    case LIST_TO_TUPLE: return 0;
    case UNPACK_SEQUENCE: return arg - 1;
    case UNPACK_EX: return (arg & 0xff) + (arg >> 8);
    case CALL: return -arg;
    case CALL_KW: return -arg - 1;
    case CALL_EX: return -1 - (arg & 1);
    case MAKE_FUNCTION: return -1 - ((arg & 1) != 0) - ((arg & 2) != 0) - ((arg & 4) != 0) - ((arg & 8) != 0);
    case RETURN_VALUE: return -1;
    case YIELD_VALUE: return 0;
    case YIELD_FROM: return -1;
    case GET_YIELD_FROM_ITER: return 0;
    case SETUP_TRY: return jump ? 1 : 0;
    case SETUP_WITH: return 1;
    case POP_BLOCK: case POP_EXCEPT: return 0;
    case RAISE: return -arg;
    case RERAISE: return -1;
    case JUMP_IF_NOT_EXC_MATCH: return -1;
    case WITH_EXCEPT: return -2;
    case IMPORT_NAME: return -1;
    case IMPORT_FROM: return 1;
    case IMPORT_STAR: return -1;
    case BUILD_CLASS: return -3;
    case FORMAT_VALUE: return (arg & 4) ? -1 : 0;
    case PRINT_EXPR: return -1;
    case SETUP_ANNOTATIONS: return 0;
    case MATCH_SEQUENCE: case MATCH_MAPPING: case GET_LEN: return 0;
    case MATCH_CLASS: return -2;
    }
    return 0;
}

static int compute_stack(uint32_t *ops, int n) {
    int *depth = xmalloc(n * sizeof(int));
    for (int i = 0; i < n; i++) depth[i] = -1;
    int *work = xmalloc((n + 1) * sizeof(int)), nw = 0, max = 0;
    depth[0] = 0;
    work[nw++] = 0;
    while (nw) {
        int i = work[--nw];
        int d = depth[i];
        while (i < n) {
            int op = ops[i] & 0xff, arg = ops[i] >> 8;
            if (op_is_jump(op)) {
                int t = arg, td = d + stack_effect(op, arg, 1);
                if (td > max) max = td;
                if (t < n && depth[t] < td) {
                    depth[t] = td;
                    work[nw++] = t;
                }
            }
            d += stack_effect(op, arg, 0);
            if (d > max) max = d;
            if (op == JUMP || op == RETURN_VALUE || op == RAISE || op == RERAISE) break;
            i++;
            if (i < n) {
                if (depth[i] >= d) break;
                depth[i] = d;
            }
        }
    }
    free(depth);
    free(work);
    return max + 2;
}

static Code *finish_unit(int argcount, int posonly, int kwonly, int flags) {
    // resolve the labels
    for (int i = 0; i < u->nops; i++) {
        int op = u->ops[i] & 0xff;
        if (op_is_jump(op)) {
            int l = u->ops[i] >> 8;
            u->ops[i] = (uint32_t)op | ((uint32_t)u->labels[l] << 8);
        }
    }
    Code *c = gc_alloc(&code_type, sizeof(Code));
    c->ops = u->ops;
    c->lines = u->lines;
    c->nops = u->nops;
    c->consts = u->consts;
    c->names = tuple_from_list(u->names);
    c->varnames = tuple_from_list(u->varnames);
    c->cellvars = tuple_from_list(u->cellvars);
    c->freevars = tuple_from_list(u->freevars);
    c->ncells = (int)T(c->cellvars)->n;
    c->nfrees = (int)T(c->freevars)->n;
    c->nlocals = (int)T(c->varnames)->n;
    c->cell2arg = xmalloc((c->ncells + 1) * sizeof(int));
    int nargs = argcount + kwonly + !!(flags & CO_VARARGS) + !!(flags & CO_VARKW);
    for (int i = 0; i < c->ncells; i++) {
        c->cell2arg[i] = -1;
        for (int j = 0; j < nargs && j < c->nlocals; j++)
            if (str_eq(T(c->varnames)->items[j], T(c->cellvars)->items[i])) c->cell2arg[i] = j;
    }
    c->argcount = argcount;
    c->posonlycount = posonly;
    c->kwonlycount = kwonly;
    c->flags = flags;
    c->firstline = u->firstline;
    c->name = u->scope->name ? u->scope->name : intern("<module>");
    c->qualname = u->qualname ? u->qualname : c->name;
    c->filename = new_strz(cfile);
    c->stacksize = u->nops ? compute_stack(c->ops, c->nops) : 2;
    list_append(keepalive, (Obj *)c);
    Unit *prev = u->prev;
    free(u->labels);
    free(u);
    u = prev;
    return c;
}

// --- expressions ---

static void call_expr(Node *n);
static void comprehension(Node *n);
static void make_closure(Code *c, int flags, Obj *qualname);
static void function_code(Node *n, Scope *f, Obj *name, Args *args, NodeList *body, Node *lambda_body);

static void sequence_build(NodeList *l, int kind) {
    // a display with starred items: built as a list, then converted
    int has_star = 0;
    for (int i = 0; i < l->n; i++)
        if (l->xs[i]->kind == E_STARRED) has_star = 1;
    if (!has_star) {
        for (int i = 0; i < l->n; i++) expr(l->xs[i]);
        emit(kind == E_TUPLE ? BUILD_TUPLE : kind == E_LIST ? BUILD_LIST : BUILD_SET, l->n);
        return;
    }
    emit(kind == E_SET ? BUILD_SET : BUILD_LIST, 0);
    for (int i = 0; i < l->n; i++) {
        Node *x = l->xs[i];
        if (x->kind == E_STARRED) {
            expr(x->a);
            emit(kind == E_SET ? SET_UPDATE : LIST_EXTEND, 1);
        } else {
            expr(x);
            emit(kind == E_SET ? SET_ADD : LIST_APPEND, 1);
        }
    }
    if (kind == E_TUPLE) emit0(LIST_TO_TUPLE);
}

static void compare_expr(Node *n) {
    expr(n->a);
    int nc = n->list.n;
    if (nc == 1) {
        expr(n->list2.xs[0]);
        emit(COMPARE_OP, n->list.xs[0]->op);
        return;
    }
    int cleanup = new_label(), end = new_label();
    for (int i = 0; i < nc; i++) {
        expr(n->list2.xs[i]);
        if (i < nc - 1) {
            emit0(DUP_TOP);
            emit0(ROT_THREE);
            emit(COMPARE_OP, n->list.xs[i]->op);
            emit(JUMP_IF_FALSE_OR_POP, cleanup);
        } else {
            emit(COMPARE_OP, n->list.xs[i]->op);
        }
    }
    emit(JUMP, end);
    place(cleanup);
    emit0(ROT_TWO);
    emit0(POP_TOP);
    place(end);
}

static void expr(Node *n) {
    int saved = u->line;
    set_line(n);
    switch (n->kind) {
    case E_NAME: name_op(n->v, CTX_LOAD); break;
    case E_CONST: load_const(n->v); break;
    case E_JOINEDSTR:
        for (int i = 0; i < n->list.n; i++) expr(n->list.xs[i]);
        if (n->list.n != 1 || n->list.xs[0]->kind != E_CONST) emit(BUILD_STRING, n->list.n);
        break;
    case E_FORMATTED: {
        expr(n->a);
        int flags = n->op == 's' ? 1 : n->op == 'r' ? 2 : n->op == 'a' ? 3 : 0;
        if (n->b) {
            expr(n->b);
            flags |= 4;
        }
        emit(FORMAT_VALUE, flags);
        break;
    }
    case E_TUPLE: {
        int allconst = n->list.n > 0;
        for (int i = 0; i < n->list.n; i++)
            if (n->list.xs[i]->kind != E_CONST) allconst = 0;
        if (allconst) {
            Obj *t = new_tuple(n->list.n);
            for (int i = 0; i < n->list.n; i++) T(t)->items[i] = n->list.xs[i]->v;
            load_const(t);
            break;
        }
        sequence_build(&n->list, E_TUPLE);
        break;
    }
    case E_LIST: case E_SET: sequence_build(&n->list, n->kind); break;
    case E_DICT: {
        int has_unpack = 0;
        for (int i = 0; i < n->list.n; i++)
            if (!n->list.xs[i]) has_unpack = 1;
        if (!has_unpack && n->list.n < 256) {
            for (int i = 0; i < n->list.n; i++) {
                expr(n->list.xs[i]);
                expr(n->list2.xs[i]);
            }
            emit(BUILD_MAP, n->list.n);
            break;
        }
        emit(BUILD_MAP, 0);
        for (int i = 0; i < n->list.n; i++) {
            if (!n->list.xs[i]) {
                expr(n->list2.xs[i]);
                emit(DICT_UPDATE, 1);
            } else {
                expr(n->list.xs[i]);
                expr(n->list2.xs[i]);
                emit(MAP_ADD, 1);
            }
        }
        break;
    }
    case E_STARRED: cerror(n->line, "can't use starred expression here");
    case E_ATTR:
        expr(n->a);
        set_line(n);
        emit(LOAD_ATTR, add_name(n->v));
        break;
    case E_SUBSCR:
        expr(n->a);
        expr(n->b);
        set_line(n);
        emit0(BINARY_SUBSCR);
        break;
    case E_SLICE:
        if (n->a) expr(n->a); else load_const(None);
        if (n->b) expr(n->b); else load_const(None);
        if (n->c) {
            expr(n->c);
            emit(BUILD_SLICE, 3);
        } else emit(BUILD_SLICE, 2);
        break;
    case E_CALL: call_expr(n); break;
    case E_BINOP:
        expr(n->a);
        expr(n->b);
        set_line(n);
        emit(BINARY_OP, n->op);
        break;
    case E_UNARY:
        expr(n->a);
        emit(UNARY_OP, n->op);
        break;
    case E_BOOLOP: {
        int end = new_label();
        for (int i = 0; i < n->list.n; i++) {
            expr(n->list.xs[i]);
            if (i < n->list.n - 1) emit(n->op ? JUMP_IF_TRUE_OR_POP : JUMP_IF_FALSE_OR_POP, end);
        }
        place(end);
        break;
    }
    case E_COMPARE: compare_expr(n); break;
    case E_IFEXP: {
        int els = new_label(), end = new_label();
        expr(n->a);
        emit(POP_JUMP_IF_FALSE, els);
        expr(n->b);
        emit(JUMP, end);
        place(els);
        expr(n->c);
        place(end);
        break;
    }
    case E_LAMBDA:
        function_code(n, n->scope, intern("<lambda>"), n->args, NULL, n->a);
        break;
    case E_LISTCOMP: case E_SETCOMP: case E_DICTCOMP: case E_GENEXP:
        comprehension(n);
        break;
    case E_YIELD:
        if (n->a) expr(n->a);
        else load_const(None);
        emit0(YIELD_VALUE);
        break;
    case E_YIELDFROM:
        expr(n->a);
        emit0(GET_YIELD_FROM_ITER);
        load_const(None);
        emit0(YIELD_FROM);
        break;
    case E_NAMEDEXPR:
        expr(n->b);
        emit0(DUP_TOP);
        {
            // the target lives in the nearest scope that isn't a comprehension
            Scope *s = u->scope;
            if (s->comprehension) {
                Sym *y = lookup(s, n->a->v);
                if (y && (y->flags & F_FREE)) emit(STORE_DEREF, deref_index(n->a->v));
                else emit(STORE_GLOBAL, add_name(n->a->v));
            } else name_op(n->a->v, CTX_STORE);
        }
        break;
    case E_AWAIT: cerror(n->line, "'await' is not supported by exs Python");
    default: cerror(n->line, "can't compile this expression");
    }
    u->line = saved;
}

static void call_expr(Node *n) {
    int has_star = 0, has_kw = n->list2.n > 0;
    for (int i = 0; i < n->list.n; i++)
        if (n->list.xs[i]->kind == E_STARRED) has_star = 1;
    for (int i = 0; i < n->list2.n; i++)
        if (!n->list2.xs[i]->v) has_star = 1;
    if (!has_star && !has_kw && n->a->kind == E_ATTR) {
        expr(n->a->a);
        set_line(n);
        emit(LOAD_METHOD, add_name(n->a->v));
        for (int i = 0; i < n->list.n; i++) expr(n->list.xs[i]);
        set_line(n);
        emit(CALL_METHOD, n->list.n);
        return;
    }
    expr(n->a);
    if (!has_star) {
        for (int i = 0; i < n->list.n; i++) expr(n->list.xs[i]);
        if (!has_kw) {
            set_line(n);
            emit(CALL, n->list.n);
            return;
        }
        Obj *names = new_tuple(n->list2.n);
        for (int i = 0; i < n->list2.n; i++) {
            expr(n->list2.xs[i]->a);
            T(names)->items[i] = n->list2.xs[i]->v;
        }
        load_const(names);
        set_line(n);
        emit(CALL_KW, n->list.n + n->list2.n);
        return;
    }
    // f(*a, **k): the positional arguments as a tuple, the keywords as a dict
    emit(BUILD_LIST, 0);
    for (int i = 0; i < n->list.n; i++) {
        Node *x = n->list.xs[i];
        if (x->kind == E_STARRED) {
            expr(x->a);
            emit(LIST_EXTEND, 1);
        } else {
            expr(x);
            emit(LIST_APPEND, 1);
        }
    }
    emit0(LIST_TO_TUPLE);
    if (has_kw) {
        emit(BUILD_MAP, 0);
        for (int i = 0; i < n->list2.n; i++) {
            Node *k = n->list2.xs[i];
            if (k->v) {
                load_const(k->v);
                expr(k->a);
                emit(BUILD_MAP, 1);
                emit(DICT_MERGE, 1);
            } else {
                expr(k->a);
                emit(DICT_MERGE, 1);
            }
        }
    }
    set_line(n);
    emit(CALL_EX, has_kw);
}

static void store_target(Node *t);

static void unpack_into(Node *t) {
    int star = -1;
    for (int i = 0; i < t->list.n; i++)
        if (t->list.xs[i]->kind == E_STARRED) star = i;
    if (star < 0) emit(UNPACK_SEQUENCE, t->list.n);
    else {
        int after = t->list.n - star - 1;
        if (star > 255 || after > 255) cerror(t->line, "too many expressions in star-unpacking assignment");
        emit(UNPACK_EX, star | (after << 8));
    }
    for (int i = 0; i < t->list.n; i++) {
        Node *x = t->list.xs[i];
        store_target(x->kind == E_STARRED ? x->a : x);
    }
}

static void store_target(Node *t) {
    set_line(t);
    switch (t->kind) {
    case E_NAME: name_op(t->v, CTX_STORE); break;
    case E_ATTR:
        expr(t->a);
        emit(STORE_ATTR, add_name(t->v));
        break;
    case E_SUBSCR:
        expr(t->a);
        expr(t->b);
        emit0(STORE_SUBSCR);
        break;
    case E_TUPLE: case E_LIST: unpack_into(t); break;
    default: cerror(t->line, "cannot assign to expression");
    }
}

static void delete_target(Node *t) {
    switch (t->kind) {
    case E_NAME: name_op(t->v, CTX_DEL); break;
    case E_ATTR:
        expr(t->a);
        emit(DELETE_ATTR, add_name(t->v));
        break;
    case E_SUBSCR:
        expr(t->a);
        expr(t->b);
        emit0(DELETE_SUBSCR);
        break;
    case E_TUPLE: case E_LIST:
        for (int i = 0; i < t->list.n; i++) delete_target(t->list.xs[i]);
        break;
    default: cerror(t->line, "cannot delete expression");
    }
}

// pushes the function for code c (closure and defaults already on the stack per flags)
static void make_closure(Code *c, int flags, Obj *qualname) {
    if (c->nfrees) {
        for (int i = 0; i < c->nfrees; i++) {
            Obj *name = T(c->freevars)->items[i];
            // the enclosing unit's cell or free variable of that name
            int idx = list_index(u->cellvars, name);
            if (idx < 0) {
                idx = list_index(u->freevars, name);
                if (idx < 0) cerror(u->line, "internal error: no closure for '%s'", S(name)->s);
                idx += (int)L(u->cellvars)->n;
            }
            emit(LOAD_CLOSURE, idx);
        }
        emit(BUILD_TUPLE, c->nfrees);
        flags |= MF_CLOSURE;
    }
    load_const((Obj *)c);
    load_const(qualname);
    emit(MAKE_FUNCTION, flags);
}

static Obj *qualname_for(Obj *name) {
    if (!u || u->scope->kind == SC_MODULE) return name;
    Obj *q = u->qualname ? u->qualname : u->scope->name;
    if (u->scope->kind == SC_FUNCTION) return new_strf("%s.<locals>.%s", S(q)->s, S(name)->s);
    return new_strf("%s.%s", S(q)->s, S(name)->s);
}

static int is_docstring(NodeList *body) {
    return body && body->n && body->xs[0]->kind == S_EXPR && body->xs[0]->a->kind == E_CONST &&
           IS(body->xs[0]->a->v, str);
}

static void function_code(Node *n, Scope *f, Obj *name, Args *args, NodeList *body, Node *lambda_body) {
    // defaults, evaluated where the function is defined
    int flags = 0;
    int ndef = 0;
    for (int i = 0; i < args->args.n; i++)
        if (args->args.xs[i]->a) {
            expr(args->args.xs[i]->a);
            ndef++;
        }
    if (ndef) {
        emit(BUILD_TUPLE, ndef);
        flags |= MF_DEFAULTS;
    }
    int nkwdef = 0;
    for (int i = 0; i < args->kwonly.n; i++)
        if (args->kwonly.xs[i]->a) {
            load_const(args->kwonly.xs[i]->v);
            expr(args->kwonly.xs[i]->a);
            nkwdef++;
        }
    if (nkwdef) {
        emit(BUILD_MAP, nkwdef);
        flags |= MF_KWDEFAULTS;
    }
    if (!lambda_body) {
        int nann = 0;
        NodeList *lists[2] = {&args->args, &args->kwonly};
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < lists[k]->n; i++)
                if (lists[k]->xs[i]->b) {
                    load_const(lists[k]->xs[i]->v);
                    expr(lists[k]->xs[i]->b);
                    nann++;
                }
        if (n->kind == S_FUNCDEF && n->c) {
            load_const(intern("return"));
            expr(n->c);
            nann++;
        }
        if (nann) {
            emit(BUILD_MAP, nann);
            flags |= MF_ANNOTATIONS;
        }
    }
    Obj *qual = qualname_for(name);
    unit_push(f, qual, n->line);
    // the arguments are the first locals, in order
    for (int i = 0; i < args->args.n; i++) fast_index(args->args.xs[i]->v);
    for (int i = 0; i < args->kwonly.n; i++) fast_index(args->kwonly.xs[i]->v);
    if (args->vararg) fast_index(args->vararg);
    if (args->kwarg) fast_index(args->kwarg);
    // consts[0] is the docstring
    if (body && is_docstring(body)) add_const(body->xs[0]->a->v);
    else add_const(None);
    if (lambda_body) {
        expr(lambda_body);
        emit0(f->generator ? POP_TOP : RETURN_VALUE);
        if (f->generator) {
            load_const(None);
            emit0(RETURN_VALUE);
        }
    } else {
        for (int i = is_docstring(body) ? 1 : 0; i < body->n; i++) stmt(body->xs[i]);
        load_const(None);
        emit0(RETURN_VALUE);
    }
    int cf = CO_NESTED;
    if (args->vararg) cf |= CO_VARARGS;
    if (args->kwarg) cf |= CO_VARKW;
    if (f->generator) cf |= CO_GENERATOR;
    Code *c = finish_unit(args->args.n, args->posonly, args->kwonly.n, cf);
    make_closure(c, flags, qual);
}

static void comprehension(Node *n) {
    Scope *c = n->scope;
    Obj *name = c->name;
    Obj *qual = qualname_for(name);
    unit_push(c, qual, n->line);
    fast_index(intern(".0"));
    add_const(None);
    int ngen = n->list.n;
    if (n->kind == E_LISTCOMP) emit(BUILD_LIST, 0);
    else if (n->kind == E_SETCOMP) emit(BUILD_SET, 0);
    else if (n->kind == E_DICTCOMP) emit(BUILD_MAP, 0);
    int starts[64], ends[64];
    if (ngen > 64) cerror(n->line, "too many nested comprehension loops");
    for (int i = 0; i < ngen; i++) {
        Node *g = n->list.xs[i];
        if (i == 0) emit(LOAD_FAST, fast_index(intern(".0")));
        else {
            expr(g->b);
            emit0(GET_ITER);
        }
        starts[i] = new_label();
        ends[i] = new_label();
        place(starts[i]);
        emit(FOR_ITER, ends[i]);
        store_target(g->a);
        for (int j = 0; j < g->list.n; j++) {
            expr(g->list.xs[j]);
            emit(POP_JUMP_IF_FALSE, starts[i]);
        }
    }
    switch (n->kind) {
    case E_LISTCOMP: expr(n->a); emit(LIST_APPEND, ngen + 1); break;
    case E_SETCOMP: expr(n->a); emit(SET_ADD, ngen + 1); break;
    case E_DICTCOMP: expr(n->a); expr(n->b); emit(MAP_ADD, ngen + 1); break;
    case E_GENEXP: expr(n->a); emit0(YIELD_VALUE); emit0(POP_TOP); break;
    }
    for (int i = ngen - 1; i >= 0; i--) {
        emit(JUMP, starts[i]);
        place(ends[i]);
    }
    if (n->kind == E_GENEXP) load_const(None);
    emit0(RETURN_VALUE);
    Code *code = finish_unit(1, 0, 0, CO_NESTED | CO_COMPREHENSION | (n->kind == E_GENEXP ? CO_GENERATOR : 0));
    make_closure(code, 0, qual);
    expr(n->list.xs[0]->b);
    emit0(GET_ITER);
    emit(CALL, 1);
}

// --- statements ---

static void push_fb(int kind, int l1, int l2, Node *n) {
    if (u->nfb >= 64) cerror(u->line, "too many statically nested blocks");
    u->fb[u->nfb++] = (FBlock){kind, l1, l2, n};
}

// leaves the blocks up to (not including) block 'upto', as return/break/continue do;
// 'preserve' when a return value is on top of the stack
static void unwind_blocks(int upto, int preserve) {
    for (int i = u->nfb - 1; i > upto; i--) {
        FBlock *b = &u->fb[i];
        switch (b->kind) {
        case FB_WHILE: break;
        case FB_FOR:
            if (preserve) emit0(ROT_TWO);
            emit0(POP_TOP);
            break;
        case FB_TRY: emit0(POP_BLOCK); break;
        case FB_HANDLER: emit0(POP_EXCEPT); break;
        case FB_HANDLER_NAMED:
            emit0(POP_EXCEPT);
            load_const(None);
            name_op(b->n->v, CTX_STORE);
            name_op(b->n->v, CTX_DEL);
            break;
        case FB_WITH:
            emit0(POP_BLOCK);
            if (preserve) emit0(ROT_TWO);
            load_const(None);
            emit0(DUP_TOP);
            emit0(DUP_TOP);
            emit(CALL, 3);
            emit0(POP_TOP);
            break;
        case FB_FINALLY: {
            emit0(POP_BLOCK);
            // the finally body runs here, outside its own block
            FBlock saved[64];
            int n = u->nfb;
            memcpy(saved, u->fb, sizeof(FBlock) * n);
            u->nfb = i;
            if (preserve) {
                // keep the return value safe in a hidden variable while the body runs
                Obj *tmp = new_tmp();
                name_op(tmp, CTX_STORE);
                stmts(&b->n->final);
                name_op(tmp, CTX_LOAD);
            } else stmts(&b->n->final);
            memcpy(u->fb, saved, sizeof(FBlock) * n);
            u->nfb = n;
            break;
        }
        }
    }
}

static int find_loop(void) {
    for (int i = u->nfb - 1; i >= 0; i--)
        if (u->fb[i].kind == FB_WHILE || u->fb[i].kind == FB_FOR) return i;
    return -1;
}

static void try_stmt(Node *n) {
    if (n->final.n) {
        // try: <try/except> finally: ...
        int handler = new_label(), end = new_label();
        emit(SETUP_TRY, handler);
        push_fb(FB_FINALLY, handler, end, n);
        if (n->list.n) {
            Node inner = *n;
            inner.final.n = 0;
            try_stmt(&inner);
        } else stmts(&n->body);
        u->nfb--;
        emit0(POP_BLOCK);
        stmts(&n->final);
        emit(JUMP, end);
        place(handler);
        // the exception is on the stack: run the body and raise it again
        push_fb(FB_HANDLER, 0, 0, NULL);
        stmts(&n->final);
        u->nfb--;
        emit0(RERAISE);
        place(end);
        return;
    }
    int handler = new_label(), els = new_label(), end = new_label();
    emit(SETUP_TRY, handler);
    push_fb(FB_TRY, 0, 0, n);
    stmts(&n->body);
    u->nfb--;
    emit0(POP_BLOCK);
    emit(JUMP, els);
    place(handler);
    for (int i = 0; i < n->list.n; i++) {
        Node *h = n->list.xs[i];
        set_line(h);
        int next = new_label();
        if (h->a) {
            expr(h->a);
            emit(JUMP_IF_NOT_EXC_MATCH, next);
        }
        if (h->v) {
            name_op(h->v, CTX_STORE);
            // the handler's body, in a block that clears the name however it ends
            int cleanup = new_label(), done = new_label();
            emit(SETUP_TRY, cleanup);
            // return/break inside pop this cleanup block, then end the handler
            push_fb(FB_HANDLER_NAMED, 0, 0, h);
            push_fb(FB_TRY, 0, 0, NULL);
            stmts(&h->body);
            u->nfb -= 2;
            emit0(POP_BLOCK);
            emit0(POP_EXCEPT);
            load_const(None);
            name_op(h->v, CTX_STORE);
            name_op(h->v, CTX_DEL);
            emit(JUMP, end);
            place(cleanup);
            // an exception in the handler: clear the name and let it go on
            load_const(None);
            name_op(h->v, CTX_STORE);
            name_op(h->v, CTX_DEL);
            emit0(RERAISE);
            (void)done;
        } else {
            emit0(POP_TOP);
            push_fb(FB_HANDLER, 0, 0, NULL);
            stmts(&h->body);
            u->nfb--;
            emit0(POP_EXCEPT);
            emit(JUMP, end);
        }
        place(next);
    }
    // no handler matched
    emit0(RERAISE);
    place(els);
    stmts(&n->orelse);
    place(end);
}

static void with_items(Node *n, int i) {
    if (i >= n->list.n) {
        stmts(&n->body);
        return;
    }
    Node *w = n->list.xs[i];
    set_line(w);
    int handler = new_label(), end = new_label();
    expr(w->a);
    emit(SETUP_WITH, handler);
    if (w->b) store_target(w->b);
    else emit0(POP_TOP);
    push_fb(FB_WITH, 0, 0, w);
    with_items(n, i + 1);
    u->nfb--;
    emit0(POP_BLOCK);
    load_const(None);
    emit0(DUP_TOP);
    emit0(DUP_TOP);
    emit(CALL, 3);
    emit0(POP_TOP);
    emit(JUMP, end);
    place(handler);
    emit0(WITH_EXCEPT);
    place(end);
}

static void class_def(Node *n) {
    for (int i = 0; i < n->list.n; i++) expr(n->list.xs[i]);
    Scope *c = n->scope;
    Obj *qual = qualname_for(n->v);
    unit_push(c, qual, n->line);
    add_const(None);
    // __module__ and __qualname__
    emit(LOAD_GLOBAL, add_name(intern("__name__")));
    emit(STORE_NAME, add_name(intern("__module__")));
    load_const(qual);
    emit(STORE_NAME, add_name(intern("__qualname__")));
    if (c->has_annotations) emit0(SETUP_ANNOTATIONS);
    int start = 0;
    if (is_docstring(&n->body)) {
        load_const(n->body.xs[0]->a->v);
        emit(STORE_NAME, add_name(intern("__doc__")));
        start = 1;
    }
    for (int i = start; i < n->body.n; i++) stmt(n->body.xs[i]);
    int cell = list_index(u->cellvars, intern("__class__"));
    if (cell >= 0) {
        emit(LOAD_CLOSURE, cell);
        emit0(RETURN_VALUE);
    } else {
        load_const(None);
        emit0(RETURN_VALUE);
    }
    Code *code = finish_unit(0, 0, 0, CO_CLASS);
    make_closure(code, 0, qual);
    load_const(n->v);
    // bases
    int star = 0;
    for (int i = 0; i < n->list2.n; i++)
        if (n->list2.xs[i]->kind == E_STARRED) star = 1;
    if (star) sequence_build(&n->list2, E_TUPLE);
    else {
        for (int i = 0; i < n->list2.n; i++) expr(n->list2.xs[i]);
        emit(BUILD_TUPLE, n->list2.n);
    }
    // keywords (metaclass=...)
    emit(BUILD_MAP, 0);
    for (int i = 0; i < n->orelse.n; i++) {
        Node *k = n->orelse.xs[i];
        if (k->v) {
            load_const(k->v);
            expr(k->a);
            emit(BUILD_MAP, 1);
            emit(DICT_MERGE, 1);
        } else {
            expr(k->a);
            emit(DICT_MERGE, 1);
        }
    }
    set_line(n);
    emit0(BUILD_CLASS);
    for (int i = 0; i < n->list.n; i++) emit(CALL, 1);
    name_op(n->v, CTX_STORE);
}

static void import_stmt(Node *n) {
    for (int i = 0; i < n->list.n; i++) {
        Node *a = n->list.xs[i];
        load_const(new_int(0));
        load_const(a->v2 && strchr(S(a->v)->s, '.') ? new_tuple(0) : None);
        emit(IMPORT_NAME, add_name(a->v));
        if (a->v2) name_op(a->v2, CTX_STORE);
        else {
            const char *full = S(a->v)->s, *dot = strchr(full, '.');
            name_op(dot ? intern_str(new_str(full, dot - full)) : a->v, CTX_STORE);
        }
    }
}

static void importfrom_stmt(Node *n) {
    load_const(new_int(n->op));
    Obj *from;
    if (n->v2) {
        from = new_tuple(1);
        T(from)->items[0] = n->v2;
    } else {
        from = new_tuple(n->list.n);
        for (int i = 0; i < n->list.n; i++) T(from)->items[i] = n->list.xs[i]->v;
    }
    load_const(from);
    emit(IMPORT_NAME, add_name(n->v ? n->v : intern("")));
    if (n->v2) {
        emit0(IMPORT_STAR);
        return;
    }
    for (int i = 0; i < n->list.n; i++) {
        Node *a = n->list.xs[i];
        emit(IMPORT_FROM, add_name(a->v));
        name_op(a->v2 ? a->v2 : a->v, CTX_STORE);
    }
    emit0(POP_TOP);
}

// --- match statements: the subject and its parts go in hidden variables ---

static void pattern(Node *p, Obj *subj, int fail);

static void load_tmp(Obj *t) { name_op(t, CTX_LOAD); }
static void store_tmp(Obj *t) { name_op(t, CTX_STORE); }

static void pattern(Node *p, Obj *subj, int fail) {
    set_line(p);
    switch (p->kind) {
    case PAT_WILDCARD: break;
    case PAT_CAPTURE:
        load_tmp(subj);
        name_op(p->v, CTX_STORE);
        break;
    case PAT_VALUE:
        load_tmp(subj);
        expr(p->a);
        if (p->a->kind == E_CONST && (p->a->v == None || p->a->v == True || p->a->v == False))
            emit(COMPARE_OP, CMP_IS);
        else emit(COMPARE_OP, CMP_EQ);
        emit(POP_JUMP_IF_FALSE, fail);
        break;
    case PAT_AS:
        pattern(p->a, subj, fail);
        load_tmp(subj);
        name_op(p->v, CTX_STORE);
        break;
    case PAT_OR: {
        int ok = new_label();
        for (int i = 0; i < p->list.n; i++) {
            int next = i < p->list.n - 1 ? new_label() : fail;
            pattern(p->list.xs[i], subj, next);
            emit(JUMP, ok);
            if (i < p->list.n - 1) place(next);
        }
        place(ok);
        break;
    }
    case PAT_SEQUENCE: {
        int star = -1, n = p->list.n;
        for (int i = 0; i < n; i++)
            if (p->list.xs[i]->kind == PAT_STAR) star = i;
        load_tmp(subj);
        emit0(MATCH_SEQUENCE);
        emit(POP_JUMP_IF_FALSE, fail);
        load_tmp(subj);
        emit0(GET_LEN);
        load_const(new_int(star >= 0 ? n - 1 : n));
        emit(COMPARE_OP, star >= 0 ? CMP_GE : CMP_EQ);
        emit(POP_JUMP_IF_FALSE, fail);
        for (int i = 0; i < n; i++) {
            Node *x = p->list.xs[i];
            if (x->kind == PAT_WILDCARD) continue;
            Obj *t = new_tmp();
            load_tmp(subj);
            if (i == star) {
                // subject[star:len-after] as a list
                load_const(new_int(i));
                int after = n - 1 - i;
                if (after) load_const(new_int(-after));
                else load_const(None);
                emit(BUILD_SLICE, 2);
                emit0(BINARY_SUBSCR);
                emit(LOAD_BUILTIN, add_name(intern("list")));
                emit0(ROT_TWO);
                emit(CALL, 1);
                store_tmp(t);
                if (x->v) {
                    load_tmp(t);
                    name_op(x->v, CTX_STORE);
                }
                continue;
            }
            load_const(new_int(star >= 0 && i > star ? i - n : i));
            emit0(BINARY_SUBSCR);
            store_tmp(t);
            pattern(x, t, fail);
        }
        break;
    }
    case PAT_MAPPING: {
        load_tmp(subj);
        emit0(MATCH_MAPPING);
        emit(POP_JUMP_IF_FALSE, fail);
        for (int i = 0; i < p->list.n; i++) {
            expr(p->list.xs[i]);
            load_tmp(subj);
            emit(COMPARE_OP, CMP_IN);
            emit(POP_JUMP_IF_FALSE, fail);
            Obj *t = new_tmp();
            load_tmp(subj);
            expr(p->list.xs[i]);
            emit0(BINARY_SUBSCR);
            store_tmp(t);
            pattern(p->list2.xs[i], t, fail);
        }
        if (p->v) {
            // **rest: a copy without the matched keys
            emit(LOAD_BUILTIN, add_name(intern("dict")));
            load_tmp(subj);
            emit(CALL, 1);
            Obj *t = new_tmp();
            store_tmp(t);
            for (int i = 0; i < p->list.n; i++) {
                load_tmp(t);
                expr(p->list.xs[i]);
                emit0(DELETE_SUBSCR);
            }
            load_tmp(t);
            name_op(p->v, CTX_STORE);
        }
        break;
    }
    case PAT_CLASS: {
        load_tmp(subj);
        expr(p->a);
        Obj *names = new_tuple(p->list2.n);
        for (int i = 0; i < p->list2.n; i++) T(names)->items[i] = p->list2.xs[i]->v;
        load_const(names);
        emit(MATCH_CLASS, p->list.n);
        Obj *t = new_tmp();
        store_tmp(t);
        load_tmp(t);
        load_const(None);
        emit(COMPARE_OP, CMP_ISNOT);
        emit(POP_JUMP_IF_FALSE, fail);
        int total = p->list.n + p->list2.n;
        for (int i = 0; i < total; i++) {
            Node *x = i < p->list.n ? p->list.xs[i] : p->final.xs[i - p->list.n];
            if (x->kind == PAT_WILDCARD) continue;
            Obj *e = new_tmp();
            load_tmp(t);
            load_const(new_int(i));
            emit0(BINARY_SUBSCR);
            store_tmp(e);
            pattern(x, e, fail);
        }
        break;
    }
    default: cerror(p->line, "invalid pattern");
    }
}

static void match_stmt(Node *n) {
    Obj *subj = new_tmp();
    expr(n->a);
    store_tmp(subj);
    int end = new_label();
    for (int i = 0; i < n->list.n; i++) {
        Node *c = n->list.xs[i];
        int next = new_label();
        pattern(c->a, subj, next);
        if (c->b) {
            expr(c->b);
            emit(POP_JUMP_IF_FALSE, next);
        }
        stmts(&c->body);
        emit(JUMP, end);
        place(next);
    }
    place(end);
}

static void stmt(Node *n) {
    set_line(n);
    switch (n->kind) {
    case S_EXPR:
        if (n->a->kind == E_CONST && u->scope->kind != SC_MODULE) break;
        expr(n->a);
        emit0(u == print_unit ? PRINT_EXPR : POP_TOP);
        break;
    case S_ASSIGN:
        expr(n->a);
        for (int i = 0; i < n->list.n; i++) {
            if (i < n->list.n - 1) emit0(DUP_TOP);
            store_target(n->list.xs[i]);
        }
        break;
    case S_AUGASSIGN: {
        Node *t = n->a;
        if (t->kind == E_NAME) {
            name_op(t->v, CTX_LOAD);
            expr(n->b);
            set_line(n);
            emit(INPLACE_OP, n->op);
            name_op(t->v, CTX_STORE);
        } else if (t->kind == E_ATTR) {
            expr(t->a);
            emit0(DUP_TOP);
            emit(LOAD_ATTR, add_name(t->v));
            expr(n->b);
            set_line(n);
            emit(INPLACE_OP, n->op);
            emit0(ROT_TWO);
            emit(STORE_ATTR, add_name(t->v));
        } else {
            expr(t->a);
            expr(t->b);
            emit0(DUP_TOP_TWO);
            emit0(BINARY_SUBSCR);
            expr(n->b);
            set_line(n);
            emit(INPLACE_OP, n->op);
            emit0(ROT_THREE);
            emit0(STORE_SUBSCR);
        }
        break;
    }
    case S_ANNASSIGN:
        if (n->c) {
            expr(n->c);
            store_target(n->a);
        }
        if (n->a->kind == E_NAME && u->scope->kind != SC_FUNCTION) {
            // __annotations__[name] = annotation
            expr(n->b);
            name_op(intern("__annotations__"), CTX_LOAD);
            load_const(n->a->v);
            emit0(STORE_SUBSCR);
        }
        break;
    case S_IF: {
        int els = new_label(), end = new_label();
        expr(n->a);
        emit(POP_JUMP_IF_FALSE, els);
        stmts(&n->body);
        if (n->orelse.n) emit(JUMP, end);
        place(els);
        stmts(&n->orelse);
        place(end);
        break;
    }
    case S_WHILE: {
        int start = new_label(), els = new_label(), end = new_label();
        place(start);
        expr(n->a);
        emit(POP_JUMP_IF_FALSE, els);
        push_fb(FB_WHILE, start, end, n);
        stmts(&n->body);
        u->nfb--;
        emit(JUMP, start);
        place(els);
        stmts(&n->orelse);
        place(end);
        break;
    }
    case S_FOR: {
        int start = new_label(), els = new_label(), end = new_label();
        expr(n->b);
        emit0(GET_ITER);
        place(start);
        set_line(n);
        emit(FOR_ITER, els);
        store_target(n->a);
        push_fb(FB_FOR, start, end, n);
        stmts(&n->body);
        u->nfb--;
        emit(JUMP, start);
        place(els);
        stmts(&n->orelse);
        place(end);
        break;
    }
    case S_BREAK: case S_CONTINUE: {
        int loop = find_loop();
        if (loop < 0) cerror(n->line, n->kind == S_BREAK ? "'break' outside loop" : "'continue' not properly in loop");
        unwind_blocks(loop, 0);
        if (n->kind == S_BREAK) {
            if (u->fb[loop].kind == FB_FOR) emit0(POP_TOP);
            emit(JUMP, u->fb[loop].l2);
        } else emit(JUMP, u->fb[loop].l1);
        break;
    }
    case S_PASS: break;
    case S_RETURN:
        if (u->scope->generator && n->a && 0) cerror(n->line, "'return' with value in async generator");
        if (n->a) expr(n->a);
        else load_const(None);
        unwind_blocks(-1, 1);
        emit0(RETURN_VALUE);
        break;
    case S_RAISE:
        if (n->a) expr(n->a);
        if (n->b) expr(n->b);
        emit(RAISE, n->a ? (n->b ? 2 : 1) : 0);
        break;
    case S_DEL:
        for (int i = 0; i < n->list.n; i++) delete_target(n->list.xs[i]);
        break;
    case S_GLOBAL: case S_NONLOCAL: break;
    case S_ASSERT: {
        int ok = new_label();
        expr(n->a);
        emit(POP_JUMP_IF_TRUE, ok);
        emit0(LOAD_ASSERTION_ERROR);
        if (n->b) {
            expr(n->b);
            emit(CALL, 1);
        }
        emit(RAISE, 1);
        place(ok);
        break;
    }
    case S_IMPORT: import_stmt(n); break;
    case S_IMPORTFROM: importfrom_stmt(n); break;
    case S_FUNCDEF:
        for (int i = 0; i < n->list.n; i++) expr(n->list.xs[i]);
        function_code(n, n->scope, n->v, n->args, &n->body, NULL);
        for (int i = 0; i < n->list.n; i++) emit(CALL, 1);
        name_op(n->v, CTX_STORE);
        break;
    case S_CLASSDEF: class_def(n); break;
    case S_TRY: try_stmt(n); break;
    case S_WITH: with_items(n, 0); break;
    case S_MATCH: match_stmt(n); break;
    default: cerror(n->line, "can't compile this statement");
    }
}

static void stmts(NodeList *l) {
    for (int i = 0; i < l->n; i++) stmt(l->xs[i]);
}

Code *compile_source(const char *src, const char *filename, int mode) {
    Obj *err;
    Node *mod = parse_source(src, filename, mode, &err);
    if (!mod) {
        arena_free_all();
        raise_obj(err);
        return NULL;
    }
    cfile = filename;
    csrc = src;
    Unit *saved_u = u;
    Obj *saved_keep = keepalive;
    keepalive = new_list(0);
    gc_root(&keepalive);
    u = NULL;
    if (setjmp(cjb)) {
        while (u) {
            Unit *p = u->prev;
            free(u->ops);
            free(u->lines);
            free(u->labels);
            free(u);
            u = p;
        }
        arena_free_all();
        u = saved_u;
        keepalive = saved_keep;
        print_unit = NULL;
        raise_obj(cerr);
        return NULL;
    }
    Scope *top = new_scope(SC_MODULE, NULL, intern("<module>"));
    for (int i = 0; i < mod->body.n; i++) {
        Node *s = mod->body.xs[i];
        if (s->kind == S_ANNASSIGN) top->has_annotations = 1;
        scan_stmt(top, s);
    }
    resolve(top);
    unit_push(top, NULL, 1);
    Unit *saved_print = print_unit;
    print_unit = mode == MODE_SINGLE ? u : NULL;
    if (top->has_annotations) emit0(SETUP_ANNOTATIONS);
    if (mode == MODE_EVAL) {
        expr(mod->body.xs[0]->a);
        emit0(RETURN_VALUE);
    } else {
        int start = 0;
        if (mode == MODE_EXEC && is_docstring(&mod->body)) {
            load_const(mod->body.xs[0]->a->v);
            emit(STORE_NAME, add_name(intern("__doc__")));
            start = 1;
        }
        for (int i = start; i < mod->body.n; i++) stmt(mod->body.xs[i]);
        load_const(None);
        emit0(RETURN_VALUE);
    }
    Code *c = finish_unit(0, 0, 0, CO_MODULE);
    print_unit = saved_print;
    arena_free_all();
    u = saved_u;
    keepalive = saved_keep;
    return c;
}

// --- the disassembler (python --dis) ---

#define X_NAME(n) #n,
const char *opnames[] = {OPS(X_NAME)};
#undef X_NAME

static void dis_code(Code *c, FILE *out, int depth) {
    fprintf(out, "%sDisassembly of <code %s, line %d>:\n", depth ? "\n" : "", S(c->qualname)->s, c->firstline);
    int last = -1;
    for (int i = 0; i < c->nops; i++) {
        int op = c->ops[i] & 0xff, arg = c->ops[i] >> 8;
        if (c->lines[i] != last) {
            fprintf(out, "%s%4d", i ? "\n" : "", c->lines[i]);
            last = c->lines[i];
        } else fprintf(out, "    ");
        fprintf(out, " %6d %-22s", i, op < NUM_OPCODES ? opnames[op] : "?");
        switch (op) {
        case LOAD_CONST: {
            fprintf(out, " %d (", arg);
            Obj *v = L(c->consts)->items[arg];
            if (IS(v, code)) fprintf(out, "<code %s>", S(((Code *)v)->qualname)->s);
            else {
                Obj *r = repr(v);
                if (r) fputs(S(r)->s, out);
                else clear_exc();
            }
            fputc(')', out);
            break;
        }
        case LOAD_FAST: case STORE_FAST: case DELETE_FAST:
            fprintf(out, " %d (%s)", arg, S(T(c->varnames)->items[arg])->s);
            break;
        case LOAD_DEREF: case STORE_DEREF: case DELETE_DEREF: case LOAD_CLOSURE: case LOAD_CLASSDEREF:
            fprintf(out, " %d (%s)", arg, S(arg < c->ncells ? T(c->cellvars)->items[arg] : T(c->freevars)->items[arg - c->ncells])->s);
            break;
        case LOAD_GLOBAL: case STORE_GLOBAL: case DELETE_GLOBAL: case LOAD_NAME: case STORE_NAME: case DELETE_NAME:
        case LOAD_ATTR: case STORE_ATTR: case DELETE_ATTR: case LOAD_METHOD: case IMPORT_NAME: case IMPORT_FROM:
        case LOAD_BUILTIN:
            fprintf(out, " %d (%s)", arg, S(T(c->names)->items[arg])->s);
            break;
        case BINARY_OP: case INPLACE_OP: {
            static const char *n[] = {"+", "-", "*", "@", "/", "//", "%", "**", "<<", ">>", "&", "^", "|"};
            fprintf(out, " %d (%s%s)", arg, n[arg], op == INPLACE_OP ? "=" : "");
            break;
        }
        case COMPARE_OP: {
            static const char *n[] = {"<", "<=", "==", "!=", ">", ">=", "in", "not in", "is", "is not"};
            fprintf(out, " %d (%s)", arg, n[arg]);
            break;
        }
        default:
            if (op_is_jump(op)) fprintf(out, " to %d", arg);
            else if (arg) fprintf(out, " %d", arg);
        }
        fputc('\n', out);
    }
    for (int64_t i = 0; i < L(c->consts)->n; i++)
        if (IS(L(c->consts)->items[i], code)) dis_code((Code *)L(c->consts)->items[i], out, depth + 1);
}

void disassemble(Code *c, FILE *out) { dis_code(c, out, 0); }
