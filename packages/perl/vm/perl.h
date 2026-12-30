// perl: Perl 5 for exs. The source is compiled to bytecode for a stack
// machine, which then runs it. Everything is built from src/perl.c, which
// includes the files of this directory (one translation unit).
//
//   core.c      values: scalars, arrays, hashes, code, file handles
//   lex.c       the tokenizer (Perl's grammar depends on what came before)
//   parse.c     tokens -> syntax tree
//   compile.c   syntax tree -> bytecode, with lexical scopes and closures
//   regex.c     a backtracking regular-expression engine (Perl syntax)
//   run.c       the virtual machine
//   builtins.c  print, split, sprintf, sort, open, ...
//   modules.c   List::Util, Scalar::Util, POSIX, Data::Dumper, Exporter, ...
#ifndef PERL_H
#define PERL_H

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PERL_VERSION "5.36.0"
#define PERL_VERSION_NUM 5.036000

// --- memory and buffers ------------------------------------------------------

static void *xmalloc(size_t n);
static void *xrealloc(void *p, size_t n);
static void *xcalloc(size_t n, size_t m);
static char *xstrndup(const char *s, size_t n);
static char *xstrdup(const char *s);

typedef struct Buf {
    char *p;
    size_t len, cap;
} Buf;

static void buf_add(Buf *b, const char *s, size_t n);
static void buf_addc(Buf *b, char c);
static void buf_adds(Buf *b, const char *s);
static void buf_addf(Buf *b, const char *fmt, ...);
static char *buf_cstr(Buf *b); // NUL-terminates, keeps ownership in b

// --- values ------------------------------------------------------------------

enum { K_SV, K_AV, K_HV, K_CV, K_IO, K_ITER };

#define OBJ_HEAD \
    int rc;      \
    uint8_t kind; \
    const char *blessed; // interned package name, or NULL

typedef struct Obj {
    OBJ_HEAD
} Obj;

// scalar flags
#define F_IOK 1  // iv is valid
#define F_NOK 2  // nv is valid
#define F_POK 4  // pv is valid
#define F_ROK 8  // rv is a reference
#define F_RO 16  // read-only (a constant)
#define F_NUMSTR 32 // pv is just the string form of iv/nv (a cache)

typedef struct SV {
    OBJ_HEAD
    uint8_t f;
    int pos; // where the last m//g matched, -1 if none
    int64_t iv;
    double nv;
    char *pv;
    size_t len, cap;
    Obj *rv;
} SV;

typedef struct AV {
    OBJ_HEAD
    SV **a; // a[off .. off+len-1]; an entry may be NULL (not yet made)
    size_t off, len, cap;
} AV;

typedef struct HEnt {
    char *k;
    size_t klen;
    uint32_t h;
    SV *v; // NULL: deleted
} HEnt;

typedef struct HV {
    OBJ_HEAD
    HEnt *e;      // entries in insertion order
    size_t n, ne, cap; // live entries, used entries (with holes), capacity
    int32_t *idx; // open addressing: index into e, -1 empty
    size_t isz;   // size of idx (power of two)
    size_t iter;  // for each()
} HV;

struct Proto;
struct VM;
typedef void (*BuiltinFn)(struct VM *vm, Obj **args, int n, int ctx);

typedef struct CV {
    OBJ_HEAD
    struct Proto *p;   // compiled Perl code, or NULL
    BuiltinFn fn;      // a function written in C
    Obj **caps;        // captured containers (closures)
    int ncaps;
    const char *name;  // "Pkg::name" or "__ANON__"
    const char *pkg;
    SV *constval;      // `use constant`: the values (an array ref) or NULL
    bool is_const_list;
    bool block_proto; // takes a block first: first { ... } @list
} CV;

typedef struct IO {
    OBJ_HEAD
    FILE *f;
    DIR *dir;
    char *name;
    bool out, in, is_std, eof_seen, is_pipe;
    pid_t pid;
    int64_t lines; // $.
    // reading from a string (open my $fh, '<', \$s)
    char *mem;
    size_t memlen, mempos;
    SV *memsv; // writing to a string
} IO;

// an iterator for foreach, map and grep (lives in a pad slot)
typedef struct Iter {
    OBJ_HEAD
    AV *list; // the elements (aliases)
    size_t i;
    bool range;     // counting from..to without a list
    int64_t from, to;
    bool reverse;
    AV *acc;        // map/grep results
    void *ext;      // s/// state
    void (*ext_free)(void *);
} Iter;

// --- the symbol table --------------------------------------------------------

typedef struct GV {
    const char *name; // "main::x" (interned)
    const char *pkg;  // "main"
    const char *base; // "x"
    SV *sv;
    AV *av;
    HV *hv;
    CV *cv;
    IO *io;
    bool declared; // `sub foo;` or seen while parsing: a known sub
    bool block_proto; // prototype (&...): foo { ... } LIST
} GV;

// --- syntax tree -------------------------------------------------------------

typedef struct Node Node;
struct Node {
    int t;    // N_*
    int line;
    int op;   // operator / builtin id
    int flags;
    Node *a, *b, *c, *d;
    Node **k; // children
    int nk, capk;
    char *s;  // name / string (may hold NUL bytes)
    size_t slen;
    double n;
    int64_t i;
    // filled by the compiler
    int slot;
    struct Proto *proto;
    void *x;
};

enum {
    N_NUM, N_STR, N_INTERP, N_SVAR, N_AVAR, N_HVAR, N_FUNCVAR, N_ARYLEN, N_ARGS,
    N_MY, N_LOCAL, N_ELEM, N_HELEM, N_SLICE, N_HSLICE, N_KVSLICE, N_DEREF_SV, N_DEREF_AV,
    N_DEREF_HV, N_DEREF_CALL, N_ANONARRAY, N_ANONHASH, N_ANONSUB, N_REFGEN, N_BINOP,
    N_LOGAND, N_LOGOR, N_DOR, N_NOT, N_NEG, N_BITNOT, N_TERNARY, N_ASSIGN, N_PREINC,
    N_PREDEC, N_POSTINC, N_POSTDEC, N_RANGE, N_LIST, N_MATCH, N_SUBST, N_TRANS, N_CALL,
    N_METHOD, N_FUNC, N_FILETEST, N_BACKTICK, N_READLINE, N_GLOBPAT, N_WANTARRAY, N_DO_BLOCK,
    N_EVAL_BLOCK, N_EVAL_STR, N_DO_FILE, N_SORT, N_MAP, N_GREP, N_PRINT, N_STRINGIFY,
    N_FH, N_UNDEF, N_SPRINTF, N_LOCALTIME, N_STUB, N_GLOBREF, N_FLIPFLOP,
    // statements
    N_BLOCK, N_IF, N_WHILE, N_FOR_C, N_FOREACH, N_LAST, N_NEXT, N_REDO, N_RETURN,
    N_SUBDEF, N_PACKAGE, N_USE, N_NOP, N_EXPR, N_DO_WHILE, N_CONST_DEF, N_GOTO_SUB,
};

// N_MY flags
#define MY_MY 1
#define MY_OUR 2
#define MY_STATE 4

// --- bytecode ----------------------------------------------------------------

enum { CTX_VOID = 0, CTX_SCALAR = 1, CTX_LIST = 2 };

typedef struct CapDesc {
    bool from_pad; // from the enclosing function's pad, else from its captures
    int idx;
    char kind; // '$' '@' '%'
} CapDesc;

typedef struct Proto {
    int32_t *code;
    int ncode, capcode;
    int *lines; // line of each code word
    SV **consts;
    int nconst, capconst;
    int npad;
    char *padkind; // '$' '@' '%' or 0 (a temporary)
    CapDesc *caps;
    int ncaps;
    struct Proto **subs; // anonymous and named subs defined inside
    int nsubs;
    const char *name;
    const char *file;
    const char *pkg;
    struct Regex **regexes;
    int nregex;
    struct Proto *outer;
    bool is_main;
    void **ptrs; // GV*, Regex*, Proto*, translation tables
    int nptrs, capptrs;
    SV **statics; // `state` variables
    char *static_init;
    int nstatics;
    struct CV **binds; // named subs to bind to this (main) frame's pad
    int nbinds;
} Proto;

#endif
