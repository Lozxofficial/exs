// exs Lua: a from-scratch implementation of Lua 5.4 for exs.
//
// Source is compiled (lex.c, parse.c) into bytecode for a stack machine
// (vm.c); luac writes that bytecode to a file (dump.c) and lua runs either
// form. Objects are collected by a mark-and-sweep garbage collector (obj.c).
// The standard library lives in lib_*.c.
//
// This header is internal: everything shares it.
#ifndef EXS_LUA_H
#define EXS_LUA_H

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define LUA_VERSION "Lua 5.4"
#define LUA_RELEASE "Lua 5.4 (exs)"

typedef int64_t lua_Integer;
typedef uint64_t lua_Unsigned;
typedef double lua_Number;

// --- values ---------------------------------------------------------------------------------

enum {
    T_NIL, T_BOOL, T_INT, T_FLT, T_STR, T_TABLE, T_LFUNC, T_CFUNC, T_UDATA, T_THREAD,
    // internal objects, never seen as values
    T_PROTO, T_UPVAL,
};

typedef struct GCObj GCObj;
typedef struct Value {
    union {
        GCObj *gc;
        lua_Integer i;
        lua_Number n;
        int b;
    } u;
    uint8_t t;
} Value;

#define GCHEADER GCObj *gcnext; uint8_t gctype; uint8_t marked
struct GCObj { GCHEADER; };

typedef struct String {
    GCHEADER;
    uint8_t reserved; // a keyword's number (1-based), 0 otherwise
    uint32_t hash;
    size_t len;
    struct String *hnext;
    char s[];
} String;

typedef struct Node {
    Value key, val;
} Node;

typedef struct Table {
    GCHEADER;
    uint8_t flags; // cached absence of metamethods (bit per TM_ below TM_EQ+1)
    uint32_t asize;
    Value *arr;
    uint32_t hcap; // power of two, or 0
    uint32_t hused; // nodes with a key (including ones whose value became nil)
    Node *node;
    struct Table *meta;
} Table;

typedef struct lua_State lua_State;
typedef int (*lua_CFunction)(lua_State *L);

typedef struct LocVar {
    struct String *name;
    int startpc, endpc;
} LocVar;

typedef struct Proto {
    GCHEADER;
    uint8_t nparams, vararg, nup;
    int maxstack;
    int ncode, nk, np, nloc;
    uint32_t *code;
    int *lines;
    int32_t *names; // per instruction: what the object/function used is called, or -1
    Value *k;
    struct Proto **p;
    uint8_t *upv_instack, *upv_idx;
    String **upv_names;
    LocVar *locs;
    String *source;
    int linedefined, lastline;
} Proto;

typedef struct UpVal {
    GCHEADER;
    uint8_t open;
    int idx; // stack slot while open
    lua_State *th;
    Value closed;
    struct UpVal *opennext;
} UpVal;

typedef struct LClosure {
    GCHEADER;
    uint8_t nup;
    Proto *p;
    UpVal *up[];
} LClosure;

typedef struct CClosure {
    GCHEADER;
    uint8_t nup;
    uint8_t special; // SP_ below: functions the VM runs itself
    lua_CFunction fn;
    const char *name;
    Value up[];
} CClosure;

enum { SP_NONE, SP_PCALL, SP_XPCALL, SP_YIELD };

typedef struct Udata {
    GCHEADER;
    Table *meta;
    void (*fin)(void *data); // run when collected
    size_t size;
    char data[];
} Udata;

// --- threads ---------------------------------------------------------------------------------

enum {
    CI_LUA = 1,     // a Lua function
    CI_PCALL = 2,   // the frame of pcall/xpcall: its callee runs protected
    CI_XPCALL = 4,  // with the message handler in its function slot
    CI_FRESH = 8,   // entered from C: returning from it leaves the VM loop
    CI_TAIL = 16,   // was tail called
};

typedef struct CallInfo {
    int func;     // stack slot of the function
    int base;     // first fixed parameter (Lua functions)
    int pc;       // next instruction (Lua functions)
    int nresults; // wanted, or -1 for all
    int nvarargs;
    int flags;
    int savedtop; // C functions: where results go back from yield
} CallInfo;

enum { CO_RUNNING, CO_SUSPENDED, CO_NORMAL, CO_DEAD };

struct lua_State {
    GCHEADER;
    uint8_t costatus;
    struct Global *G;
    Value *stack;
    int stacksize, top;
    CallInfo *ci;   // ci[0..nci)
    int nci, cicap;
    UpVal *openupval; // sorted by slot, highest first
    int *tbc;         // to-be-closed slots
    int ntbc, tbccap;
    int nentries;     // VM loops running on this thread
    int ncalls;       // C stack depth guard
    struct ErrJmp *errjmp;
    int is_coroutine;
    int started;
    lua_State *resumer;
    int yfunc, ynres; // a yield from the VM: its function slot and wanted results
};

typedef struct ErrJmp {
    struct ErrJmp *prev;
    jmp_buf b;
    int status;
} ErrJmp;

// metamethod names
enum {
    TM_INDEX, TM_NEWINDEX, TM_GC, TM_MODE, TM_LEN, TM_EQ,
    TM_ADD, TM_SUB, TM_MUL, TM_MOD, TM_POW, TM_DIV, TM_IDIV,
    TM_BAND, TM_BOR, TM_BXOR, TM_SHL, TM_SHR, TM_UNM, TM_BNOT,
    TM_LT, TM_LE, TM_CONCAT, TM_CALL, TM_CLOSE, TM_TOSTRING, TM_NAME,
    TM_N
};

typedef struct Global {
    String **strt; // interned strings
    uint32_t strsize, strcount;
    GCObj *allgc;
    size_t totalbytes, threshold;
    int gcstopped, gcrunning;
    lua_State *mainthread;
    lua_State *running;
    Table *registry; // holds _G, _LOADED and friends
    Table *globals;
    Table *strmeta;
    String *tmname[TM_N];
    String *memerr;
    GCObj **gray;
    size_t ngray, graycap;
    uint64_t seed[2]; // math.random
} Global;

// --- helpers ---------------------------------------------------------------------------------

#define setnil(v) ((v)->t = T_NIL)
#define setbool(v, x) do { Value *v_ = (v); v_->u.b = (x) != 0; v_->t = T_BOOL; } while (0)
#define setint(v, x) do { Value *v_ = (v); v_->u.i = (x); v_->t = T_INT; } while (0)
#define setflt(v, x) do { Value *v_ = (v); v_->u.n = (x); v_->t = T_FLT; } while (0)
#define setgc(v, tt, x) do { Value *v_ = (v); v_->u.gc = (GCObj *)(x); v_->t = (tt); } while (0)
#define setstr(v, x) setgc(v, T_STR, x)
#define settab(v, x) setgc(v, T_TABLE, x)
#define isfalse(v) ((v)->t == T_NIL || ((v)->t == T_BOOL && !(v)->u.b))
#define isnum(v) ((v)->t == T_INT || (v)->t == T_FLT)
#define strv(v) ((String *)(v)->u.gc)
#define tabv(v) ((Table *)(v)->u.gc)
#define lclv(v) ((LClosure *)(v)->u.gc)
#define cclv(v) ((CClosure *)(v)->u.gc)
#define udv(v) ((Udata *)(v)->u.gc)
#define thv(v) ((lua_State *)(v)->u.gc)
#define iscollectable(v) ((v)->t >= T_STR)
#define upval(uv) ((uv)->open ? &(uv)->th->stack[(uv)->idx] : &(uv)->closed)
#define S(i) (L->stack[i])

// obj.c
void *lmalloc(lua_State *L, size_t n);
void *lrealloc(lua_State *L, void *p, size_t old, size_t n);
void lfree(lua_State *L, void *p, size_t n);
String *str_new(lua_State *L, const char *s, size_t len);
String *str_newz(lua_State *L, const char *s);
Table *tab_new(lua_State *L, int narr, int nhash);
const Value *tab_get(Table *t, const Value *k);
const Value *tab_getint(Table *t, lua_Integer k);
const Value *tab_getstr(Table *t, String *k);
void tab_set(lua_State *L, Table *t, const Value *k, const Value *v);
void tab_setint(lua_State *L, Table *t, lua_Integer k, const Value *v);
void tab_setstr(lua_State *L, Table *t, String *k, const Value *v);
lua_Integer tab_len(Table *t);
int tab_next(lua_State *L, Table *t, Value *key, Value *val); // key in/out
void tab_resize_array(lua_State *L, Table *t, uint32_t n);
Proto *proto_new(lua_State *L);
LClosure *lclosure_new(lua_State *L, Proto *p);
CClosure *cclosure_new(lua_State *L, lua_CFunction fn, const char *name, int nup);
UpVal *upval_new(lua_State *L);
Udata *udata_new(lua_State *L, size_t size);
lua_State *thread_new(lua_State *L);
void gc_collect(lua_State *L);
void gc_check(lua_State *L);
void state_free(lua_State *L);
lua_State *state_new(void);
int str_eq(String *a, String *b);
void stack_ensure(lua_State *L, int n);
void ci_push(lua_State *L);

// vm.c
_Noreturn void lua_throw(lua_State *L, int status);
_Noreturn void rt_error(lua_State *L, const char *fmt, ...);
_Noreturn void rt_typeerror(lua_State *L, const Value *v, const char *op);
const char *typename_of(int t);
const char *objtypename(lua_State *L, const Value *v);
int tonumber_v(const Value *v, Value *out); // strings convert too
int tointeger_v(const Value *v, lua_Integer *out); // exact floats and strings
int flt_to_int(lua_Number n, lua_Integer *out);
int str2number(const char *s, size_t len, Value *out);
int num2str(const Value *v, char *buf); // returns length
String *tostring_basic(lua_State *L, const Value *v); // numbers only (or the string)
const Value *get_tm(lua_State *L, const Value *o, int ev);
void vm_gettable(lua_State *L, const Value *t, const Value *k, Value *out);
void vm_settable(lua_State *L, const Value *t, const Value *k, const Value *v);
int vm_equal(lua_State *L, const Value *a, const Value *b);
int vm_rawequal(const Value *a, const Value *b);
int vm_lessthan(lua_State *L, const Value *a, const Value *b);
int vm_lessequal(lua_State *L, const Value *a, const Value *b);
void vm_arith(lua_State *L, int op, const Value *a, const Value *b, Value *out);
void vm_concat(lua_State *L, int n); // the n values on top
void vm_len(lua_State *L, const Value *v, Value *out);
void vm_call(lua_State *L, int func, int nresults); // unprotected
int vm_pcall(lua_State *L, int func, int nresults); // returns status, error value on top
int vm_pcallh(lua_State *L, int func, int nres, const Value *handler);
void vm_close_upvals(lua_State *L, int level);
int vm_resume(lua_State *L, lua_State *co, int nargs); // returns status
int current_line(lua_State *L, CallInfo *ci);
void push_where(lua_State *L, int level, char *buf, size_t n);
void vm_traceback(lua_State *L, lua_State *L1, const char *msg, int level);

enum { ST_OK, ST_YIELD, ST_ERRRUN, ST_ERRSYNTAX, ST_ERRMEM, ST_ERRERR };

// compile.c
void chunk_id(char *out, const char *source, size_t n);
Proto *lua_compile(lua_State *L, const char *src, size_t len, const char *chunkname);
// dump.c
int is_bytecode(const char *s, size_t len);
Proto *lua_undump(lua_State *L, const char *s, size_t len, const char *chunkname);
void lua_dump(lua_State *L, Proto *p, int strip, void (*w)(const void *, size_t, void *), void *ud);
void proto_list(Proto *p, FILE *out, int full);

struct LReg {
    const char *name;
    lua_CFunction fn;
};

// api.c: a small stack API for the libraries
void lua_pushvalue_v(lua_State *L, const Value *v);
void lua_pushnil(lua_State *L);
void lua_pushbool(lua_State *L, int b);
void lua_pushint(lua_State *L, lua_Integer i);
void lua_pushnum(lua_State *L, lua_Number n);
String *lua_pushlstr(lua_State *L, const char *s, size_t len);
String *lua_pushstr(lua_State *L, const char *s);
String *lua_pushfstr(lua_State *L, const char *fmt, ...);
void lua_pushcfn(lua_State *L, lua_CFunction fn, const char *name, int nup);
int lua_gettop(lua_State *L);
void lua_settop(lua_State *L, int n);
Value *lua_arg(lua_State *L, int i); // 1-based, NULL past the arguments
int lua_type(lua_State *L, int i);
Value *lua_upv(lua_State *L, int i);

_Noreturn void lib_error(lua_State *L, const char *fmt, ...);
_Noreturn void arg_error(lua_State *L, int arg, const char *extra);
_Noreturn void type_error(lua_State *L, int arg, const char *tname);
lua_Integer check_int(lua_State *L, int arg);
lua_Integer opt_int(lua_State *L, int arg, lua_Integer def);
lua_Number check_num(lua_State *L, int arg);
lua_Number opt_num(lua_State *L, int arg, lua_Number def);
String *check_str(lua_State *L, int arg); // numbers convert in place
const char *check_lstr(lua_State *L, int arg, size_t *len);
const char *opt_lstr(lua_State *L, int arg, const char *def, size_t *len);
Table *check_tab(lua_State *L, int arg);
void check_any(lua_State *L, int arg);
int check_option(lua_State *L, int arg, const char *def, const char *const list[]);
String *tostring_meta(lua_State *L, const Value *v); // __tostring/__name aware, pushes nothing
void set_funcs(lua_State *L, Table *t, const struct LReg *r);
Table *new_lib(lua_State *L, const char *name, const struct LReg *r);
void set_field(lua_State *L, Table *t, const char *k, const Value *v);
void call_value(lua_State *L, int nargs, int nres); // function and args on top


// growable string buffer (C memory)
typedef struct Buf {
    char *s;
    size_t n, cap;
} Buf;
void buf_add(Buf *b, const char *s, size_t n);
void buf_addc(Buf *b, char c);
void buf_addstr(Buf *b, const char *s);
void buf_free(Buf *b);

// libraries
void open_base(lua_State *L);
void open_string(lua_State *L);
void open_table(lua_State *L);
void open_math(lua_State *L);
void open_io(lua_State *L);
void open_os(lua_State *L);
void open_coroutine(lua_State *L);
void open_utf8(lua_State *L);
void open_debug(lua_State *L);
void open_package(lua_State *L);
void open_libs(lua_State *L);
int load_chunk(lua_State *L, const char *s, size_t len, const char *chunkname, const char *mode);
int load_file(lua_State *L, const char *path, const char *mode);
int base_tostring(lua_State *L);

// opcodes ------------------------------------------------------------------------------------
// Instructions are 32 bits: op in the low 8, then A (24 bits) or A and B (12 bits each).
// sJ is A - JOFF. "push"/"pop" are of the value stack above the locals.

#define OP(i) ((i) & 0xff)
#define ARG_A(i) ((i) >> 8)
#define ARG_A12(i) (((i) >> 8) & 0xfff)
#define ARG_B12(i) ((i) >> 20)
#define ARG_SJ(i) ((int)((i) >> 8) - JOFF)
#define JOFF 0x800000
#define MAXA 0xffffff
#define MAX12 0xfff
#define MK_A(op, a) ((uint32_t)(op) | ((uint32_t)(a) << 8))
#define MK_AB(op, a, b) ((uint32_t)(op) | ((uint32_t)(a) << 8) | ((uint32_t)(b) << 20))

#define OPCODES(X) \
    X(NOP) \
    X(LOADNIL)    /* A: push A nils */ \
    X(LOADTRUE) X(LOADFALSE) \
    X(LOADK)      /* A: push K[A] */ \
    X(LOADI)      /* sJ: push an integer */ \
    X(GETLOCAL)   /* A: push slot A */ \
    X(SETLOCAL)   /* A: pop into slot A */ \
    X(GETUPVAL) X(SETUPVAL) \
    X(GETTABUP)   /* A12 upvalue, B12 constant: push up[A][K[B]] */ \
    X(SETTABUP)   /* pop into up[A][K[B]] */ \
    X(GETTABLE)   /* t k -> t[k] */ \
    X(GETFIELD)   /* t -> t[K[A]] */ \
    X(SETTABLE)   /* t k v -> */ \
    X(SETFIELD)   /* t v -> ; t[K[A]] = v */ \
    X(SETTABLEAT) /* v -> ; slot A is t, A+1 the key */ \
    X(SETINDEXT)  /* k v -> ; slot A is t */ \
    X(NEWTABLE)   /* A12 array size, B12 hash size */ \
    X(SETLIST)    /* A: count (0: to top) above the table; next word: first index */ \
    X(SELF)       /* o -> o[K[A]] o */ \
    X(ADD) X(SUB) X(MUL) X(MOD) X(POW) X(DIV) X(IDIV) \
    X(BAND) X(BOR) X(BXOR) X(SHL) X(SHR) \
    X(UNM) X(BNOT) X(NOT) X(LEN) \
    X(CONCAT)     /* A values -> 1 */ \
    X(EQ) X(NE) X(LT) X(LE) X(GT) X(GE) \
    X(JMP)        /* sJ */ \
    X(JMPF)       /* pop; jump if false */ \
    X(JMPT) \
    X(JMPFK)      /* jump if false keeping it, else pop */ \
    X(JMPTK) \
    X(CALL)       /* A12 function slot, B12 results + 1 (0: all) */ \
    X(TAILCALL)   /* A12 function slot */ \
    X(RETURN)     /* A: first result slot; results run to the top */ \
    X(CLOSURE)    /* A: push a closure of P[A] */ \
    X(VARARG)     /* A: count + 1 (0: all) */ \
    X(CLOSETOP)   /* A: close upvalues and to-be-closed at or above slot A, top = A */ \
    X(POP)        /* A */ \
    X(TBC)        /* A: slot A is to be closed */ \
    X(FORPREP)    /* A12 base slot, next word sJ to after the loop */ \
    X(FORLOOP)    /* A12 base slot, next word sJ back to the body */ \
    X(TFORCALL)   /* A12 base slot, B12 variable count */ \
    X(TFORLOOP)   /* A12 base slot, next word sJ back to TFORCALL's body */ \
    X(EXTRAARG)

enum {
#define X(n) OP_##n,
    OPCODES(X)
#undef X
    NUM_OPCODES
};
extern const char *const opnames[];

// name info for error messages: kind in the top byte, constant index below
enum { NK_GLOBAL = 1, NK_LOCAL, NK_FIELD, NK_METHOD, NK_UPVAL, NK_CONST };
#define NAMEINFO(kind, k) ((int32_t)(((uint32_t)(kind) << 24) | (uint32_t)(k)))

#define LUAI_MAXCCALLS 200
#define MAXSTACK 1000000

#endif
