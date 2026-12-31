// The syntax tree that parse.c builds and compile.c turns into bytecode.
#pragma once
#include "ruby.h"

enum {
    N_NIL, N_TRUE, N_FALSE, N_SELF, N_INT, N_FLOAT, N_STR, N_DSTR, N_XSTR, N_SYM, N_DSYM, N_REGEX, N_DREGEX,
    N_ARRAY, N_HASH, N_RANGE, N_LVAR, N_IVAR, N_CVAR, N_GVAR, N_NTHREF, N_CONST, N_ASGN, N_OPASGN, N_MASGN,
    N_MLHS, N_CALL, N_SUPER, N_YIELD, N_NOT, N_AND, N_OR, N_DEFINED, N_IF, N_WHILE, N_FOR, N_CASE, N_WHEN,
    N_BEGIN, N_RESBODY, N_BLOCK, N_RETURN, N_BREAK, N_NEXT, N_REDO, N_RETRY, N_DEF, N_CLASS, N_MODULE,
    N_SCLASS, N_ITER, N_BLOCKPASS, N_SPLAT, N_DSPLAT, N_ALIAS, N_UNDEF, N_PARAM, N_FILE, N_LINE, N_ENCODING,
    N_CASE_IN, N_IN, N_PAT_ARRAY, N_PAT_HASH, N_PAT_FIND, N_PAT_BIND, N_PAT_ALT, N_PAT_PIN, N_PAT_VAL,
    N_FLIPFLOP, N_MATCH_ASGN,
};

// N_CALL flags
#define NF_FCALL 1   // no receiver: private methods may be called
#define NF_VCALL 2   // a bare identifier: could have been a variable
#define NF_SAFE 4    // &.
#define NF_PARENS 8
#define NF_ATTRASGN 16
// other flags
#define NF_EXCL 1    // ranges: ...
#define NF_UNTIL 1   // while
#define NF_DOWHILE 2
#define NF_LAMBDA 1  // N_ITER
#define NF_FOR 2
#define NF_TOP 1     // N_CONST ::X
#define NF_ZSUPER 1
#define NF_BRACELESS 2 // N_HASH from foo(a: 1)

// parameter kinds
enum { P_REQ, P_OPT, P_REST, P_POST, P_KW, P_KWREST, P_BLOCK, P_NOKW };

typedef struct Scope Scope;
typedef struct Node Node;
struct Node {
    int type, line;
    Node *a, *b, *c, *d;
    Node **list;
    int n, cap;
    ID id;
    VALUE lit;
    long ival;
    int flags;
    int idx, depth;
    Scope *scope;
};

enum { S_TOP, S_DEF, S_CLASS, S_BLOCK, S_FOR };
struct Scope {
    int kind;
    Scope *parent;
    ID *names;
    int n, cap;
    int implicit; // block parameters it / _1.._9: 1 = it, n+1 = _n
    Node *params; // N_BLOCK of N_PARAM, for zsuper
};

Node *parse_program(const char *src, long len, const char *file, int line, Scope **top, char *err, int errlen);
