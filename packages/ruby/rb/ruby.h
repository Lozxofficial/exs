// exs Ruby: a Ruby compiler and virtual machine written for exs.
//
// Source is lexed and parsed into a tree (parse.c), compiled to bytecode
// (compile.c) and run by a stack VM (vm.c). Objects live in a mark and sweep
// heap that also scans the C stack conservatively (gc.c). The core classes are
// in C (object.c, numeric.c, string.c, array.c, hash.c, ...), and much of the
// rest of the library is Ruby, in /usr/lib/ruby/prelude.rb.
#pragma once
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define RUBY_VERSION "3.4.0"
#define EXS_RUBY_VERSION "1.0"

typedef uintptr_t VALUE;
typedef uint32_t ID;

// --- immediates ---
// fixnums have bit 0 set, symbols end in 010, false/nil/true/undef are small
// constants, and anything else with the low 3 bits clear points to an object.
#define Qfalse ((VALUE)0)
#define Qnil ((VALUE)8)
#define Qtrue ((VALUE)16)
#define Qundef ((VALUE)24)
#define RTEST(v) (((v) & ~(VALUE)8) != 0)
#define NIL_P(v) ((v) == Qnil)
#define FIXNUM_P(v) (((v) & 1) != 0)
#define FIX_MAX ((intptr_t)(((uintptr_t)1 << 61) - 1))
#define FIX_MIN (-FIX_MAX - 1)
#define FIXABLE(n) ((n) >= FIX_MIN && (n) <= FIX_MAX)
#define INT2FIX(n) ((VALUE)(((uintptr_t)(intptr_t)(n) << 1) | 1))
#define FIX2LONG(v) ((intptr_t)(v) >> 1)
#define SYMBOL_P(v) (((v) & 7) == 2)
#define ID2SYM(id) ((VALUE)(((uintptr_t)(id) << 3) | 2))
#define SYM2ID(v) ((ID)((v) >> 3))
#define HEAP_P(v) ((((v) & 7) == 0) && (v) > Qundef)
#define BOOL(c) ((c) ? Qtrue : Qfalse)

// --- objects ---
enum {
    T_NONE, T_OBJECT, T_CLASS, T_FLOAT, T_STRING, T_ARRAY, T_HASH, T_RANGE, T_PROC, T_ENV,
    T_BIGNUM, T_METHOD, T_REGEXP, T_MATCH, T_DATA,
};

#define FL_FROZEN 1
#define FL_LAMBDA 2
#define FL_SINGLETON 4
#define FL_MODULE 8
#define FL_EXCL 16      // a Range without its end
#define FL_FROMMETHOD 32 // a lambda made from a Method

typedef struct RBasic {
    uint8_t type, mark, flags, pad;
    uint32_t aux;
    VALUE klass;
} RBasic;

typedef struct Iseq Iseq;
typedef struct Method Method;
typedef struct CRef CRef;

typedef struct { RBasic b; double d; } RFloat;
typedef struct { RBasic b; char *ptr; long len, cap; } RString;
typedef struct { RBasic b; VALUE *ptr; long len, cap; } RArray;
typedef struct HTab HTab;
typedef struct { RBasic b; HTab *t; VALUE ifnone, defproc; } RHash;
typedef struct { RBasic b; VALUE beg, end; } RRange;
typedef struct {
    RBasic b;
    Iseq *iseq;     // NULL: a Symbol#to_proc or Method#to_proc (in self)
    VALUE env, self, blk;
    CRef *cref;
    Method *me;
    uint64_t home, brk;
} RProc;
#define ENV_INLINE 5
typedef struct { RBasic b; VALUE parent; VALUE *slots; long n; VALUE inl[ENV_INLINE]; } REnv;
typedef struct { RBasic b; VALUE *iv; long n, cap; } RObject;
typedef struct { RBasic b; uint32_t *d; long n; int neg; } RBignum;
typedef struct { RBasic b; VALUE recv; Method *me; ID name; VALUE owner; } RMethod;
typedef struct Regex Regex;
typedef struct { RBasic b; Regex *re; VALUE src; int opts; } RRegexp;
typedef struct { RBasic b; VALUE str, re; long *caps; int n; } RMatch;
typedef struct { RBasic b; void *ptr; void (*mark)(void *); void (*free)(void *); } RData;

typedef struct Table Table;
typedef struct ClassExt {
    VALUE name;    // String or nil
    VALUE super;   // the superclass (not modules)
    VALUE incs;    // Array of included modules, oldest first
    VALUE prepends;
    Table *mtab;   // ID -> Method*
    Table *consts; // ID -> VALUE
    VALUE *iv; ID *ivn; long niv, civ; // the class's own instance variables and @@class variables
    VALUE meta;    // the singleton class
    VALUE attached;// for a singleton class: its object
    VALUE lexparent;
    VALUE anc;     // cached ancestors (Array), with anc_serial
    uint64_t anc_serial;
    int itype;     // what new instances are (T_OBJECT, T_ARRAY, ...)
} ClassExt;
typedef struct { RBasic b; ClassExt *x; } RClass;

#define RBASIC(v) ((RBasic *)(v))
#define TYPE_OF(v) (RBASIC(v)->type)
#define RFLOAT(v) ((RFloat *)(v))
#define RSTR(v) ((RString *)(v))
#define RARY(v) ((RArray *)(v))
#define RHASH(v) ((RHash *)(v))
#define RRANGE(v) ((RRange *)(v))
#define RPROC(v) ((RProc *)(v))
#define RENV(v) ((REnv *)(v))
#define ROBJ(v) ((RObject *)(v))
#define RBIG(v) ((RBignum *)(v))
#define RCLASS(v) ((RClass *)(v))
#define CX(v) (RCLASS(v)->x)
#define RMETH(v) ((RMethod *)(v))
#define RREGEXP(v) ((RRegexp *)(v))
#define RMATCH(v) ((RMatch *)(v))
#define RDATA(v) ((RData *)(v))
#define IS_T(v, t) (HEAP_P(v) && TYPE_OF(v) == (t))
#define FLOAT_P(v) IS_T(v, T_FLOAT)
#define STRING_P(v) IS_T(v, T_STRING)
#define ARRAY_P(v) IS_T(v, T_ARRAY)
#define HASH_P(v) IS_T(v, T_HASH)
#define BIGNUM_P(v) IS_T(v, T_BIGNUM)
#define PROC_P(v) IS_T(v, T_PROC)
#define CLASS_P(v) IS_T(v, T_CLASS)
#define RANGE_P(v) IS_T(v, T_RANGE)
#define INTEGER_P(v) (FIXNUM_P(v) || BIGNUM_P(v))
#define FROZEN_P(v) (!HEAP_P(v) || (RBASIC(v)->flags & FL_FROZEN))

// --- tables (ID or pointer keys) ---
struct Table { uintptr_t *keys; uintptr_t *vals; long cap, n; };
Table *tbl_new(void);
bool tbl_get(Table *t, uintptr_t k, uintptr_t *v);
void tbl_set(Table *t, uintptr_t k, uintptr_t v);
bool tbl_del(Table *t, uintptr_t k);

// --- hashes ---
typedef struct { VALUE k, v; uint64_t h; } HEnt;
struct HTab { HEnt *e; long len, cap, count; int32_t *idx; long icap; bool ident; };

// --- bytecode ---
typedef struct Handler { int start, end, pc, sp, kind, slot; } Handler;
enum { H_RESCUE, H_ENSURE };
enum { IS_TOP, IS_METHOD, IS_BLOCK, IS_CLASS, IS_EVAL };
struct Iseq {
    int32_t *code; int len, cap;
    int32_t *lines;
    VALUE *lits; int nlits, clits;
    Iseq **kids; int nkids, ckids;
    Handler *h; int nh, ch;
    ID name; const char *file;
    int type, nlocals; ID *lnames;
    // parameters (indices of locals)
    int npos, req, opt, post; int *pos; // req, then opt, then post
    int rest, kwrest, block;            // -1 if none
    int nkw; ID *kwn; int *kwidx; bool *kwreq;
    bool auto_splat, has_kw;
    int first_line;
};

struct CRef { VALUE klass; CRef *next; int visi; };

enum { VIS_PUBLIC, VIS_PRIVATE, VIS_PROTECTED, VIS_MODFUNC };
enum { M_ISEQ, M_CFUNC, M_ATTR_R, M_ATTR_W, M_BMETHOD, M_UNDEF };
typedef VALUE (*CFunc)(VALUE self, int argc, VALUE *argv, VALUE blk);
struct Method {
    int kind, visi;
    ID name;
    VALUE owner;
    Iseq *iseq; CRef *cref;
    CFunc fn; int min, max;
    ID ivar;
    VALUE proc;
};

// --- the VM ---
#define F_ENTRY 1
#define F_LAMBDA 2
#define F_BLOCK 4
#define F_CLASS 8
typedef struct Frame {
    Iseq *iseq;
    const int32_t *pc;
    VALUE self, env, block, proc;
    VALUE *bp;
    Method *me;
    CRef *cref;
    uint64_t id, home, brk;
    int flags;
} Frame;

enum { U_NONE, U_RAISE, U_BREAK, U_NEXT, U_RETURN, U_THROW };
typedef struct { int kind; VALUE val; uint64_t tag; VALUE ttag; } Unwind;
extern Unwind unw;
#define UNWINDING (unw.kind != U_NONE)
// keeps v visibly alive (on the stack) up to this point, for the conservative GC
#define GC_GUARD(v) __asm__ volatile("" : : "m"(v) : "memory")
#define GC_GUARD_PTR(p) __asm__ volatile("" : : "r"(p) : "memory")
#define CK(x) do { if ((x) == Qundef) return Qundef; } while (0)

extern Frame *cf, *frames;
extern VALUE *vsp, *vstack;

// --- classes ---
extern VALUE cBasicObject, cObject, cModule, cClass, mKernel, mComparable, mEnumerable, cNilClass,
    cTrueClass, cFalseClass, cNumeric, cInteger, cFloat, cString, cSymbol, cArray, cHash, cRange, cProc,
    cMethod, cRegexp, cMatchData, cException, cStandardError, cRuntimeError, cArgumentError, cTypeError,
    cNameError, cNoMethodError, cZeroDivisionError, cIndexError, cKeyError, cStopIteration, cRangeError,
    cFrozenError, cNotImplementedError, cIOError, cLocalJumpError, cFloatDomainError, cSystemExit,
    cScriptError, cLoadError, cSyntaxError, cSystemStackError, cEncodingError, cIO, cFile, mMath, cTime,
    cEnumerator, cRandom, cErrno, cSecurityError, cInterrupt, cSignalException, cUncaughtThrowError,
    cNoMatchingPatternError, cFiberError, cThreadError, cEOFError, cRegexpError;
extern VALUE main_obj, v_stdout, v_stderr, v_stdin, g_argv, last_match;
extern Table *globals;

// --- symbols ---
ID intern(const char *s);
ID intern2(const char *s, long n);
const char *id_name(ID id);
long id_len(ID id);
#define SYM(s) ID2SYM(intern(s))

// common IDs, filled in by ids_init()
extern ID id_each, id_call, id_to_s, id_inspect, id_eq, id_eqq, id_eql, id_hash, id_cmp, id_plus, id_minus,
    id_mul, id_div, id_mod, id_lt, id_le, id_gt, id_ge, id_aref, id_aset, id_initialize, id_method_missing,
    id_to_ary, id_to_a, id_to_str, id_to_proc, id_coerce, id_respond_to, id_new, id_message, id_succ,
    id_to_i, id_to_f, id_pow, id_ltlt, id_neq, id_not, id_and, id_or, id_xor, id_uminus, id_inherited,
    id_included, id_extended, id_to_h, id_backtrace, id_exception, id_size, id_length, id_lambda,
    id_initialize_copy, id_match, id_respond_to_missing, id_method_added, id_const_missing, id_to_sym;

// --- gc.c ---
VALUE obj_alloc(int type, VALUE klass);
void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
void *xcalloc(size_t n, size_t m);
void gc_init(void *stack_top);
void gc_collect(void);
void gc_register(VALUE *slot);
void gc_mark_value(VALUE v);
extern int gc_disabled;
void gc_add_iseq(Iseq *is);
extern uint64_t gc_count;

// --- object.c ---
VALUE class_of(VALUE v);       // with singleton classes
VALUE obj_class(VALUE v);      // the real class
VALUE class_new(VALUE super, const char *name, VALUE under);
VALUE module_new(const char *name, VALUE under);
VALUE singleton_class(VALUE obj);
VALUE class_name(VALUE klass); // a String
const char *cname(VALUE klass);
const char *obj_cname(VALUE v);
void defm(VALUE klass, const char *name, CFunc fn, int min, int max);
void defs(VALUE obj, const char *name, CFunc fn, int min, int max);
void defpriv(VALUE klass, const char *name, CFunc fn, int min, int max);
void defconst(VALUE klass, const char *name, VALUE v);
void const_set(VALUE klass, ID id, VALUE v);
bool const_get_at(VALUE klass, ID id, VALUE *out);
VALUE const_lookup(VALUE klass, ID id, bool inherit);
Method *method_lookup(VALUE klass, ID id);
Method *method_lookup_super(VALUE klass, VALUE owner, ID id);
Method *method_entry_new(int kind, ID name, VALUE owner);
void method_add(VALUE klass, ID id, Method *m);
VALUE ancestors(VALUE klass);
bool obj_is_kind_of(VALUE obj, VALUE klass);
bool class_inherits(VALUE klass, VALUE sup);
void include_module(VALUE klass, VALUE mod);
VALUE ivar_get(VALUE obj, ID id);
VALUE ivar_set(VALUE obj, ID id, VALUE v);
bool ivar_defined(VALUE obj, ID id);
VALUE cvar_get(VALUE klass, ID id);
void cvar_set(VALUE klass, ID id, VALUE v);
bool respond_to(VALUE obj, ID id, bool priv);
VALUE obj_inspect_default(VALUE obj);
VALUE rb_obj_alloc(VALUE klass);
extern uint64_t method_serial;
void init_object(void);
VALUE check_frozen(VALUE obj);

// --- vm.c ---
void vm_init(void);
VALUE vm_run_iseq(Iseq *is, VALUE self, CRef *cref);
VALUE funcall(VALUE recv, ID mid, int argc, ...);
VALUE funcallv(VALUE recv, ID mid, int argc, VALUE *argv, VALUE blk);
VALUE funcallv_pub(VALUE recv, ID mid, int argc, VALUE *argv, VALUE blk);
VALUE call_method(VALUE recv, Method *m, ID mid, int argc, VALUE *argv, VALUE blk);
VALUE yield(VALUE blk, int argc, VALUE *argv);
VALUE yield1(VALUE blk, VALUE v);
VALUE proc_call_self(VALUE proc, VALUE self, int argc, VALUE *argv, VALUE blk, CRef *cref);
VALUE rb_raise(VALUE klass, const char *fmt, ...);
VALUE raise_exc(VALUE exc);
VALUE exc_new(VALUE klass, const char *fmt, ...);
VALUE exc_new_str(VALUE klass, VALUE msg);
VALUE make_proc(Iseq *is, bool lambda);
VALUE sym_to_proc(VALUE sym);
VALUE to_proc(VALUE v);
VALUE current_backtrace(int skip);
VALUE caller_block(void);
uint64_t new_id(void);
void error_print(VALUE exc);
VALUE make_lambda_from_method(VALUE m);
VALUE no_method_error(VALUE recv, ID mid, bool vcall, bool priv);
VALUE arity_error(int argc, int min, int max);
extern CRef *top_cref;
extern bool vm_dump;
VALUE load_file(const char *path, bool wrap);
VALUE eval_string(const char *src, long len, const char *file, int line, VALUE self, CRef *cref);
int vm_depth(void);

// --- parse.c / compile.c ---
Iseq *compile_program(const char *src, long len, const char *file, int line, VALUE *err);
void iseq_dump(Iseq *is, FILE *out);

// --- numeric.c ---
VALUE flo_new(double d);
VALUE int_new(int64_t n);
double num_to_dbl(VALUE v);
VALUE num_to_s(VALUE v, int base);
VALUE flo_to_s(double d);
bool num_coerce_dbl(VALUE v, double *out);
VALUE int_plus(VALUE a, VALUE b);
VALUE int_minus(VALUE a, VALUE b);
VALUE int_mul(VALUE a, VALUE b);
VALUE int_cmp(VALUE a, VALUE b);
VALUE num_binop(VALUE a, VALUE b, int op);
void init_numeric(void);
bool to_long(VALUE v, long *out); // raises TypeError (returns false) if not an Integer
VALUE big_from_ll(int64_t n);
VALUE big_norm(VALUE b);
VALUE big_to_s(VALUE b, int base);
VALUE big_parse(const char *s, long n, int base);
double big_to_dbl(VALUE b);
int big_cmp(VALUE a, VALUE b);
VALUE big_add(VALUE a, VALUE b);
VALUE big_sub(VALUE a, VALUE b);
VALUE big_mul(VALUE a, VALUE b);
VALUE big_divmod(VALUE a, VALUE b, VALUE *mod);
VALUE to_big(VALUE v);
VALUE dbl_to_int(double d);
uint64_t num_hash(VALUE v);

// --- string.c ---
VALUE str_new(const char *p, long n);
VALUE str_cstr(const char *s);
VALUE str_buf(long cap);
VALUE str_fmt(const char *fmt, ...);
void str_cat(VALUE s, const char *p, long n);
void str_cats(VALUE s, const char *p);
void str_append(VALUE s, VALUE t);
VALUE str_dup(VALUE s);
char *str_cz(VALUE s); // NUL-terminated contents (kept terminated)
uint64_t str_hash(VALUE s);
bool str_eq(VALUE a, VALUE b);
VALUE obj_to_s(VALUE v);   // calls to_s, returns a String or Qundef
VALUE obj_inspect(VALUE v);
VALUE str_inspect(VALUE s);
VALUE sym_inspect(ID id);
VALUE to_str(VALUE v);     // implicit conversion: String or Qundef (raised)
long utf8_len(const char *p, long n);
long utf8_offset(const char *p, long n, long ci); // byte offset of character ci, or -1
VALUE str_format(int argc, VALUE *argv);
void init_string(void);
bool sym_has_name_chars(const char *s, long n);
VALUE str_succ(VALUE s);

// --- array.c ---
VALUE ary_new(void);
VALUE ary_new_cap(long cap);
VALUE ary_from(long n, const VALUE *p);
VALUE ary_new2(VALUE a, VALUE b);
void ary_push(VALUE a, VALUE v);
VALUE ary_entry(VALUE a, long i);
void ary_store(VALUE a, long i, VALUE v);
VALUE ary_dup(VALUE a);
VALUE ary_join(VALUE a, VALUE sep);
VALUE ary_inspect(VALUE a);
VALUE to_ary(VALUE v);        // Array, or Qnil if not convertible (or Qundef on error)
VALUE splat_to_ary(VALUE v);  // for *v
VALUE ary_concat(VALUE a, VALUE b);
VALUE rb_equal(VALUE a, VALUE b); // Qtrue/Qfalse/Qundef
VALUE rb_eql(VALUE a, VALUE b);
VALUE rb_cmp(VALUE a, VALUE b, int *out); // Qundef on error, Qnil not comparable
void init_array(void);

// --- hash.c ---
VALUE hash_new(void);
VALUE hash_aref(VALUE h, VALUE k);           // with default
bool hash_lookup(VALUE h, VALUE k, VALUE *v); // Qundef-safe: returns false on error too (check UNWINDING)
VALUE hash_aset(VALUE h, VALUE k, VALUE v);
VALUE hash_delete(VALUE h, VALUE k);
uint64_t obj_hash(VALUE v);
VALUE hash_inspect(VALUE h);
void htab_free(HTab *t);
void htab_mark(HTab *t);
void init_hash(void);

// --- range.c, proc, misc (core.c) ---
VALUE range_new(VALUE b, VALUE e, bool excl);
bool range_bounds(VALUE r, long len, long *beg, long *cnt); // for slicing; false if out of range
void init_core(void);
void init_io(void);
VALUE io_write_str(VALUE io, VALUE s);
void flush_stdout(void);
VALUE enum_for(VALUE obj, const char *meth, int argc, VALUE *argv);
VALUE get_gvar_c(const char *name);
VALUE set_gvar_c(const char *name, VALUE v);
VALUE ary_sort_bang(VALUE a, VALUE blk);
void init_exceptions(void);
void ids_init(void);
void run_at_exit(void);
Iseq *compile_program(const char *src, long len, const char *file, int line, VALUE *err);

// --- regex.c ---
Regex *regex_compile(const char *src, long n, int opts, char *err, int errlen);
void regex_free(Regex *re);
int regex_ngroups(Regex *re);
bool regex_search(Regex *re, const char *s, long n, long start, long *caps);
VALUE regexp_new(VALUE src, int opts);
VALUE reg_match_at(VALUE re, VALUE str, long pos, bool set_last); // MatchData or nil
VALUE match_group(VALUE m, int i);
VALUE regexp_escape(VALUE s);
long regex_names(Regex *re, ID *names, int max);
int regex_name_index(Regex *re, const char *name, long n);
void init_regexp(void);
#define RE_IGNORECASE 1
#define RE_EXTENDED 2
#define RE_MULTILINE 4

// --- helpers ---
static inline double FLOATV(VALUE v) { return RFLOAT(v)->d; }
static inline VALUE LONG2NUM(int64_t n) { return FIXABLE(n) ? INT2FIX(n) : big_from_ll(n); }
