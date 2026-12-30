// exs R: a compiler and virtual machine for the R language.
//
// Source text is parsed into R language objects (calls, symbols, constants),
// which R code can see and build (quote, substitute, body, eval). Function
// bodies and top-level expressions are compiled to bytecode for a stack VM;
// arguments to closures are compiled to small code objects run lazily as
// promises, as R requires. Memory is managed by a mark-and-sweep collector
// that runs only at safe points of the VM loop.
#ifndef EXS_R_H
#define EXS_R_H

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef enum {
    T_NULL, T_LGL, T_INT, T_DBL, T_STR, T_LIST, T_CHAR, T_SYM, T_LANG,
    T_CLOS, T_BUILTIN, T_ENV, T_PROM, T_CODE, T_DOTS, T_EXTPTR
} Type;

typedef struct Obj Obj;
typedef Obj *(*BuiltinFn)(Obj *call, int argc, Obj **argv, Obj **names, Obj *env);

struct Obj {
    uint8_t type, mark, named, flags;
    int32_t aux;   // CHAR: hash; SYM: builtin slot; CLOS: call count
    Obj *attr;     // T_LIST of tag/value pairs (tags are symbols), or NULL
    Obj *gcnext;
    union {
        struct { int64_t len, cap; void *data; Obj **tags; } v; // vectors, LANG, DOTS
        struct { int64_t len; char *s; } c;                    // CHAR
        struct { char *name; Obj *value; } sym;                // SYM (value: base binding)
        struct { Obj *formals, *body, *env, *code, *src; } clo;
        struct { BuiltinFn fn; const char *name; int kind; } bi;
        struct { Obj *parent; Obj **keys, **vals; int n, cap; } env;
        struct { Obj *code, *expr, *env, *value; } prom;
        struct { int32_t *ins; int n; Obj *consts; Obj *src; } code;
    };
};

// flags
#define F_ISSUE 1       // a promise for a default argument (missing() stays TRUE)
#define F_PERM 2        // never collected
#define F_FORCING 4     // a promise being forced (to catch recursion)
#define F_LOCKED 8

// builtin kinds
enum { BI_EAGER, BI_SPECIAL };

#define NA_INT INT32_MIN
#define NA_LGL INT32_MIN
extern double R_NaReal;
int r_isna(double x); // NA (not NaN)

#define LEN(o) ((o)->v.len)
#define INTS(o) ((int32_t *)(o)->v.data)
#define LGLS(o) ((int32_t *)(o)->v.data)
#define DBLS(o) ((double *)(o)->v.data)
#define OBJS(o) ((Obj **)(o)->v.data)
#define CS(o) ((o)->c.s)

extern Obj *R_Nil, *R_True, *R_False, *R_Missing, *R_NaString, *R_BlankString;
extern Obj *R_Global, *R_Base, *R_Empty;
extern Obj *S_names, *S_dim, *S_dimnames, *S_class, *S_levels, *S_dots, *S_value, *S_tmp,
    *S_function, *S_brace, *S_paren, *S_if, *S_for, *S_while, *S_repeat, *S_assign,
    *S_assign2, *S_eqassign, *S_bracket, *S_bracket2, *S_dollar, *S_at, *S_srcref,
    *S_break, *S_next, *S_return, *S_rowNames, *S_tsp, *S_Generic, *S_Class, *S_GenericCallEnv,
    *S_GenericDefEnv, *S_Method, *S_comment, *S_call, *S_message, *S_minus, *S_plus,
    *S_tilde, *S_dotsym, *S_quote;

// --- memory (mem.c) ---
Obj *alloc_obj(Type t);
Obj *alloc_vec(Type t, int64_t n);
void vec_reserve(Obj *v, int64_t n);
void vec_setlen(Obj *v, int64_t n);
Obj *mk_char(const char *s);
Obj *mk_charn(const char *s, int64_t n);
Obj *mk_str(const char *s);          // character(1)
Obj *mk_strobj(Obj *ch);             // character(1) from a CHAR
Obj *mk_int(int v);
Obj *mk_dbl(double v);
Obj *mk_lgl(int v);
Obj *mk_sym(const char *name);
Obj *mk_lang(Obj *fn, int n);        // args set by caller
Obj *mk_env(Obj *parent);
Obj *mk_list(int64_t n);
Obj *mk_builtin(const char *name, BuiltinFn fn, int kind);
Obj *mk_prom(Obj *expr, Obj *code, Obj *env);
Obj *lang2(Obj *f, Obj *a);
Obj *lang3(Obj *f, Obj *a, Obj *b);
Obj *shallow_dup(Obj *o);
Obj *deep_dup(Obj *o);
void protect(Obj *o);
void unprotect(int n);
int protect_height(void);
void protect_reset(int h);
void gc_maybe(void);
void gc_collect(void);
extern int gc_pending;
void mem_init(void);
void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);

// attributes
Obj *getattr(Obj *o, Obj *sym);
void setattr(Obj *o, Obj *sym, Obj *val);
void copy_attrs(Obj *dst, Obj *src);
void copy_most_attrs(Obj *dst, Obj *src); // all but names, dim, dimnames
Obj *get_names(Obj *o);
Obj *get_class(Obj *o);
int inherits(Obj *o, const char *cls);
Obj *implicit_class(Obj *o);

// environments
Obj *env_get(Obj *env, Obj *sym);          // this frame only, or NULL
Obj *env_lookup(Obj *env, Obj *sym, Obj **where);
void env_set(Obj *env, Obj *sym, Obj *val);
int env_remove(Obj *env, Obj *sym);
void env_define(const char *name, Obj *val);

// --- parser (parse.c) ---
Obj *parse_text(const char *src, const char *filename, int *incomplete);  // a T_LIST of expressions
extern char parse_error_msg[512];

// --- compiler (compile.c) ---
Obj *compile_expr(Obj *expr, Obj *src);
Obj *compile_fun(Obj *body);

// --- VM (vm.c) ---
typedef struct Ctx Ctx;
struct Ctx {
    Ctx *prev;
    int kind;            // CTX_TOP, CTX_FUN, CTX_TRY, CTX_BROWSER...
    Obj *call, *fn, *env, *callenv, *promargs, *onexit, *sysparent;
    jmp_buf jb;
    int sp, ph;          // stack and protect heights to restore
    Obj *retval;
    int handler_depth;
    int visible;
    int busy_onexit;
};
enum { CTX_TOP = 1, CTX_FUN = 2, CTX_CATCH = 4, CTX_LOOP = 8 };
extern Ctx *ctx_top;
extern int R_Visible;
extern Obj **vm_stack;
extern int vm_sp;

Obj *eval(Obj *expr, Obj *env);
Obj *eval_code(Obj *code, Obj *env);
Obj *force(Obj *p);
Obj *apply_fn(Obj *fn, Obj *call, int argc, Obj **argv, Obj **names, Obj *env); // values (forced)
Obj *apply_closure(Obj *call, Obj *fn, Obj *args, Obj *callenv, Obj *suppliedvars); // args: DOTS of promises/values
Obj *call_fn(Obj *fn, int argc, Obj **argv, Obj **names); // values, call from the global env
Obj *call_fn1(Obj *fn, Obj *a);
Obj *call_fn2(Obj *fn, Obj *a, Obj *b);
Obj *find_fun(Obj *sym, Obj *env);
Obj *find_fun_opt(Obj *sym, Obj *env);
Obj *get_var(Obj *sym, Obj *env);
Obj *dispatch_or_null(const char *generic, Obj *obj, Obj *call, int argc, Obj **argv, Obj **names, Obj *env);
Obj *dispatch_ops(const char *op, Obj *call, int argc, Obj **argv, Obj *env, int *done);
Ctx *fun_ctx(Obj *env);
void vm_init(void);
int is_function(Obj *o);
extern int in_assign;   // replacement functions may modify their first argument in place

// conditions (cond.c)
_Noreturn void rerror(Obj *call, const char *fmt, ...);
_Noreturn void rerrorc(const char *fmt, ...);   // call = the current builtin call
void rwarning(Obj *call, const char *fmt, ...);
void rwarningc(const char *fmt, ...);
_Noreturn void signal_error_cond(Obj *cond, Obj *call);
void signal_cond(Obj *cond, int is_message);
void print_warnings(void);
Obj *mk_cond(const char *msg, Obj *call, const char *cls1, const char *cls2);
extern Obj *cur_call;
_Noreturn void jump_to_ctx(Ctx *c, Obj *val);
extern int R_Interactive;
void cond_init(void);
typedef struct Handler Handler;
struct Handler {
    Handler *prev;
    Obj *cls;      // CHAR class name
    Obj *fn;       // handler function
    Ctx *target;   // exiting: the tryCatch context; calling: NULL
    Handler *stack_at_setup; // calling handlers run with the stack below them
    int id;
};
extern Handler *handler_top;

// --- values and coercion (coerce.c) ---
Obj *coerce_vec(Obj *x, Type t);
Obj *as_char_vec(Obj *x);
int as_int1(Obj *x);       // NA_INT if not possible
double as_dbl1(Obj *x);
int as_lgl1(Obj *x);       // NA_LGL possible
const char *as_cstr1(Obj *x);
int truthy(Obj *x, Obj *call);  // for if/while
int is_vector_type(Type t);
int is_atomic(Obj *o);
int is_numeric(Obj *o);
const char *type_name(Obj *o);
Obj *dbl_to_char(double x, int digits);
void fmt_dbl(char *buf, double x, int digits);   // like as.character / paste
Obj *elt_as_char(Obj *x, int64_t i);
Obj *vec_elt(Obj *x, int64_t i);       // element i as a length-1 vector (list: the element)
int64_t r_length(Obj *x);
Obj *unlist_obj(Obj *x, int use_names);
int r_identical(Obj *a, Obj *b);
Obj *mk_named_list(int n, const char **names, Obj **vals);
Obj *list_get(Obj *list, const char *name);
Type higher_type(Type a, Type b);

// --- printing (print.c) ---
typedef struct { char *s; size_t n, cap; } Buf;
void buf_add(Buf *b, const char *s, size_t n);
void buf_puts(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...);
void buf_free(Buf *b);
void print_value(Obj *x, Obj *env);       // auto-print (dispatches)
void print_default(Obj *x, Obj *env);
void deparse_to(Buf *b, Obj *e, int indent);
char *deparse_str(Obj *e);
Obj *deparse_lines(Obj *e);
void format_real(double *x, int64_t n, int digits, int nsmall, int *w, int *d, int *e);
void encode_real(char *buf, double x, int w, int d, int e, const char *dec);
Obj *format_vec(Obj *x, int trim, int digits, int nsmall, int width, int justify, int na_encode, int quote);
void out_str(const char *s);
void out_flush(void);
int print_digits(void);
extern int opt_digits, opt_scipen, opt_width, opt_warn;
const char *quote_string(Obj *ch, int quote, char *tmp, size_t tmpsz, char **heap);
int display_width(const char *s);
void out_err(const char *s);
int valid_name(const char *s);

// --- builtins ---
void builtins_init(void);
void arith_init(void);
void str_init(void);
void stats_init(void);
void print_init(void);
void cond_builtins_init(void);
void def_builtin(const char *name, BuiltinFn fn, int kind);
int match_args(Obj *call, int argc, Obj **argv, Obj **names, const char **formals, int nf, Obj **out);
#define BI(name) static Obj *name(Obj *call, int argc, Obj **argv, Obj **names, Obj *env)
#define MATCH(f, a) match_args(call, argc, argv, names, f, ARRLEN(f), a)
double r_gammafn(double x);
double r_lgammafn(double x);
Obj *arith_op(int op, Obj *x, Obj *y, Obj *call);
Obj *compare_op(int op, Obj *x, Obj *y, Obj *call);
Obj *subset(Obj *x, int nidx, Obj **idx, int drop, Obj *call);
Obj *subset2(Obj *x, int nidx, Obj **idx, int exact, Obj *call);
Obj *subassign(Obj *x, int nidx, Obj **idx, Obj *val, Obj *call);
Obj *subassign2(Obj *x, int nidx, Obj **idx, Obj *val, Obj *call);
Obj *dollar_get(Obj *x, const char *name, Obj *call);
Obj *dollar_set(Obj *x, const char *name, Obj *val, Obj *call);
Obj *do_c(int argc, Obj **argv, Obj **names, Obj *call);
Obj *seq_colon(Obj *a, Obj *b, Obj *call);
Obj *maybe_dup(Obj *x);
int64_t resolve_index(Obj *x, Obj *idx, int64_t n, int64_t **out, Obj *call, int allow_grow, Obj **newnames);
Obj *r_sort(Obj *x, int decreasing);
Obj *do_order(int nkeys, Obj **keys, int decreasing, Obj *call);
Obj *sapply_simplify(Obj *list);
Obj *as_matrix(Obj *x);
int nrows(Obj *x);
int ncols(Obj *x);

// regex (regex.c)
typedef struct Regex Regex;
Regex *regex_compile(const char *pat, int icase, int fixed, int perl, char *err, size_t errsz);
int regex_exec(Regex *re, const char *s, size_t len, size_t start, size_t *ms, size_t *me, size_t *gs, size_t *ge, int ngroups);
int regex_ngroups(Regex *re);
void regex_free(Regex *re);

// rng (stats.c)
double unif_rand(void);
double norm_rand(void);

// misc
extern const char *prog_name;
extern Obj *R_Srcfile;
char *read_file(const char *path, size_t *len);
Obj *eval_toplevel_text(const char *text, const char *filename, int echo);
int r_main(int argc, char **argv);
double r_round(double x, int digits);
double r_signif(double x, int digits);
int utf8_len(const char *s, int64_t n);
int utf8_decode(const char *s, int *cp);
int utf8_encode(int cp, char *out);
Obj *mk_env_from_list(Obj *list, Obj *parent);
#define ARRLEN(a) ((int)(sizeof(a) / sizeof((a)[0])))

double r_expm1(double), r_sin(double), r_cos(double), r_tan(double), r_sinh(double), r_cosh(double), r_tanh(double);

// exactly rounded number formatting (fmt.c), the same on exs as on glibc
int r_snprintf(char *buf, size_t n, const char *fmt, ...);
int r_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
#ifndef R_FMT_IMPL
#define snprintf r_snprintf
#define vsnprintf r_vsnprintf
#endif

#endif
