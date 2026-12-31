// exs C and C++ compiler: shared declarations.
//
// The pipeline: tokenize.c reads a file into tokens, preprocess.c expands
// macros and includes, parse.c builds a typed syntax tree (C, and C++ when
// compiling C++), gen_x86.c turns it into x86-64 machine code in an Object
// (obj.h: sections, symbols, relocations), and link.c links objects and
// archives into a static ELF program. obj.c and link.c know nothing about
// the C language, so other compilers can share them.
#pragma once
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "obj.h"

#define MAX(x, y) ((x) < (y) ? (y) : (x))
#define MIN(x, y) ((x) < (y) ? (x) : (y))

typedef struct Type Type;
typedef struct Node Node;
typedef struct Member Member;
typedef struct Token Token;
typedef struct Obj Obj;
typedef struct Hideset Hideset;
typedef struct Class Class;
typedef struct Scope Scope;
typedef struct Template Template;

// --- utilities (main.c) ---

typedef struct {
    char **data;
    int capacity;
    int len;
} StringArray;

void strarray_push(StringArray *arr, char *s);
char *format(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void *xcalloc(size_t n, size_t size);
char *xstrndup(const char *s, size_t n);

typedef struct {
    char *buf;
    size_t len, cap;
} Str;
void str_add(Str *s, const char *p, size_t n);
void str_puts(Str *s, const char *p);
void str_printf(Str *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// Hash map from strings to pointers.
typedef struct {
    char *key;
    int keylen;
    void *val;
} HashEntry;
typedef struct {
    HashEntry *buckets;
    int capacity;
    int used;
} HashMap;
void *hashmap_get(HashMap *map, const char *key);
void *hashmap_get2(HashMap *map, const char *key, int keylen);
void hashmap_put(HashMap *map, const char *key, void *val);
void hashmap_put2(HashMap *map, const char *key, int keylen, void *val);
void hashmap_delete(HashMap *map, const char *key);
void hashmap_delete2(HashMap *map, const char *key, int keylen);

// --- tokens (tokenize.c) ---

typedef enum {
    TK_IDENT,
    TK_PUNCT,
    TK_KEYWORD,
    TK_STR,
    TK_NUM,
    TK_PP_NUM,
    TK_EOF,
} TokenKind;

typedef struct {
    char *name;
    int file_no;
    char *contents;
    bool is_system; // under a system include directory: C declarations in C++
    // #line
    char *display_name;
    int line_delta;
} File;

struct Token {
    TokenKind kind;
    Token *next;
    int64_t val;
    double fval;
    char *loc;
    int len;
    Type *ty;  // TK_NUM or TK_STR
    char *str; // string literal contents with the terminator
    File *file;
    char *filename;
    int line_no;
    int line_delta;
    bool at_bol;
    bool has_space;
    Hideset *hideset;
    Token *origin; // the macro use this token was expanded from
};

_Noreturn void error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
_Noreturn void error_at(char *loc, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
_Noreturn void error_tok(Token *tok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void warn_tok(Token *tok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
bool equal(Token *tok, const char *op);
Token *skip(Token *tok, const char *op);
bool consume(Token **rest, Token *tok, const char *str);
void convert_pp_tokens(Token *tok);
File **get_input_files(void);
File *new_file(char *name, int file_no, char *contents);
Token *tokenize_string_literal(Token *tok, Type *basety);
Token *tokenize(File *file);
Token *tokenize_file(char *filename, bool is_system);
char *read_file(char *path);
bool is_keyword(Token *tok);

#define unreachable() error("internal error at %s:%d", __FILE__, __LINE__)

// --- preprocessor (preprocess.c) ---

char *search_include_paths(char *filename);
void init_macros(void);
void define_macro(char *name, char *buf);
void undef_macro(char *name);
Token *preprocess(Token *tok);

// --- syntax tree (parse.c) ---

// Variables and functions.
struct Obj {
    Obj *next;
    char *name;     // as written
    char *asm_name; // the symbol (mangled in C++)
    Type *ty;
    Token *tok;
    bool is_local;
    int align;

    // locals
    int offset;

    // globals and functions
    bool is_function;
    bool is_definition;
    bool is_static;
    bool is_inline;   // may be defined in several objects: emitted weak, and only if used
    bool is_inline_extern; // C99 `extern inline`: this object provides the definition
    bool is_weak;     // __attribute__((weak))
    bool is_tentative;
    bool is_tls;
    char *init_data;
    struct Relocation *rel;
    bool is_extern_c;
    char *asm_reg;      // `register T x asm("r10")`: lives in that register for asm operands
    char *alias_of;     // __attribute__((alias("name")))
    bool is_ctor_attr;  // __attribute__((constructor))
    bool is_used_attr;  // __attribute__((used))
    bool is_rodata;     // string literals
    bool is_common;     // a tentative definition emitted as a COMMON symbol

    // functions
    Obj *params;
    Node *body;
    Obj *locals;
    Obj *va_area;
    Obj *alloca_bottom;
    int stack_size;
    bool is_live;
    bool is_root;
    StringArray refs;

    // C++
    Class *cls;          // member function or static member of this class
    bool is_method;      // has `this`
    bool is_virtual;
    bool is_pure;
    bool is_ctor;
    bool is_dtor;
    bool is_const_method;
    bool is_explicit;
    bool is_deleted;
    bool is_defaulted;
    bool is_operator;
    int vindex;          // slot in the vtable
    Obj *overload;       // next function of the same name
    Template *tmpl;      // a function template (and not a function)
    Node **default_args; // per parameter, or NULL
    Token *body_tok;     // a member body parsed later
    Scope *body_scope;
    int access;
    bool body_queued;
    bool sret;           // returns a class through a hidden pointer
    Obj *this_param;
    Node *ctor_inits;    // member and base initializers already lowered
    int64_t enum_val;    // a scoped enum's constant
};

// A pointer in a global's initializer.
typedef struct Relocation Relocation;
struct Relocation {
    Relocation *next;
    int offset;
    char **label;
    long addend;
};

typedef enum {
    ND_NULL_EXPR, ND_ADD, ND_SUB, ND_MUL, ND_DIV, ND_NEG, ND_MOD, ND_BITAND, ND_BITOR,
    ND_BITXOR, ND_SHL, ND_SHR, ND_EQ, ND_NE, ND_LT, ND_LE, ND_ASSIGN, ND_COND, ND_COMMA,
    ND_MEMBER, ND_ADDR, ND_DEREF, ND_NOT, ND_BITNOT, ND_LOGAND, ND_LOGOR, ND_RETURN,
    ND_IF, ND_FOR, ND_DO, ND_SWITCH, ND_CASE, ND_BLOCK, ND_GOTO, ND_GOTO_EXPR, ND_LABEL,
    ND_LABEL_VAL, ND_FUNCALL, ND_EXPR_STMT, ND_STMT_EXPR, ND_VAR, ND_VLA_PTR, ND_NUM,
    ND_CAST, ND_MEMZERO, ND_ASM, ND_CAS, ND_EXCH, ND_VA_START, ND_VA_ARG, ND_VA_COPY,
    ND_ALLOCA, ND_BUILTIN, ND_CLEANUP_EXPR, ND_TRAP,
    ND_OVERLOAD, // C++: a function name before overload resolution (never reaches codegen)
} NodeKind;

struct Node {
    NodeKind kind;
    Node *next;
    Type *ty;
    Token *tok;

    Node *lhs;
    Node *rhs;

    // if / for / while
    Node *cond;
    Node *then;
    Node *els;
    Node *init;
    Node *inc;
    char *brk_label;
    char *cont_label;

    // block, statement expression
    Node *body;

    // member access
    Member *member;

    // function call
    Type *func_ty;
    Node *args;
    bool pass_by_stack;
    Obj *ret_buffer;   // where a struct comes back (also a C++ sret target)

    // goto and labels
    char *label;
    char *unique_label;
    Node *goto_next;

    // switch
    Node *case_next;
    Node *default_case;

    // case
    long begin;
    long end;

    // atomic compare-and-swap
    Node *cas_addr;
    Node *cas_old;
    Node *cas_new;

    // variable
    Obj *var;

    // numeric literal
    int64_t val;
    double fval;

    // builtin call
    int builtin;

    // cleanup expression: run `cleanup` after evaluating lhs, keeping its value
    Node *cleanup;

    // inline assembly
    struct AsmStmt *asm_stmt;

    // C++ overload sets (ND_OVERLOAD)
    Obj *ovl;
    Template *ovl_tmpl;
    Node *this_addr;     // for a member function: the object's address
    bool nonvirtual;     // a qualified call `B::f()`
    Type **ovl_targs;    // explicit template arguments
    int ovl_ntargs;
    bool is_xvalue;      // std::move(x): may be moved from
};

typedef struct {
    char *constraint; // without the leading '=' or '+'
    bool is_rw;       // '+': read and written
    Node *expr;       // an lvalue for outputs
    Obj *tmp;         // 16 bytes of frame: the operand's address and value
} AsmOperand;

typedef struct AsmStmt {
    char *templ;
    AsmOperand *outs;
    int nouts;
    AsmOperand *ins;
    int nins;
    StringArray clobbers;
} AsmStmt;

Node *new_cast(Node *expr, Type *ty);
int64_t const_expr(Token **rest, Token *tok);
Obj *parse(Token *tok);
int64_t eval(Node *node);
bool is_const_expr(Node *node);
extern StringArray toplevel_asm;

// builtins handled by the code generator
enum {
    BI_BSWAP16 = 1, BI_BSWAP32, BI_BSWAP64, BI_CLZ, BI_CLZL, BI_CTZ, BI_CTZL, BI_POPCOUNT,
    BI_POPCOUNTL, BI_ISNAN, BI_ISINF, BI_SIGNBIT, BI_ISFINITE, BI_EXPECT, BI_UNREACHABLE,
    BI_FFS, BI_FFSL, BI_ISINF_SIGN, BI_SQRT, BI_FABS, BI_FRAME_ADDRESS, BI_RETURN_ADDRESS,
    // atomics: args = pointer, then values
    BI_ATOMIC_LOAD, BI_ATOMIC_STORE, BI_ATOMIC_XCHG, BI_ATOMIC_CAS, BI_SYNC_VAL_CAS, BI_SYNC_BOOL_CAS,
    BI_FETCH_ADD, BI_FETCH_SUB, BI_FETCH_AND, BI_FETCH_OR, BI_FETCH_XOR, BI_ADD_FETCH, BI_SUB_FETCH,
    BI_AND_FETCH, BI_OR_FETCH, BI_XOR_FETCH, BI_LOCK_RELEASE, BI_FENCE,
};

// --- types (type.c) ---

typedef enum {
    TY_VOID, TY_BOOL, TY_CHAR, TY_SHORT, TY_INT, TY_LONG, TY_FLOAT, TY_DOUBLE, TY_LDOUBLE,
    TY_ENUM, TY_PTR, TY_FUNC, TY_ARRAY, TY_VLA, TY_STRUCT, TY_UNION, TY_REF, TY_NULLPTR,
} TypeKind;

struct Type {
    TypeKind kind;
    int size;
    int align;
    bool is_unsigned;
    bool is_atomic;
    bool is_const;
    Type *origin;

    // pointer, array, reference
    Type *base;

    // declaration name
    Token *name;
    Token *name_pos;

    // array
    int array_len;

    // variable-length array
    Node *vla_len;
    Obj *vla_size;

    // struct
    Member *members;
    bool is_flexible;
    bool is_packed;

    // function
    Type *return_ty;
    Type *params;
    bool is_variadic;
    bool no_proto; // K&R `f()` in C
    Type *next;

    // C++
    Class *cls;       // struct/class/union in C++
    bool is_rvref;    // T&&
    bool fn_const;    // `const` after a member function's parameters
    Type *enum_base;  // enum class E : base
    char *asm_label;  // declarator asm("name")
    Node **default_args; // C++ default arguments, per parameter (ND_NULL_EXPR holding the tokens)
    bool scoped_enum;
    char *enum_name;  // for printing
    Obj *enum_consts; // C++ scoped enum constants live in the enum
    Scope *qual;      // a declarator's qualified name `A::f`: the scope of A
};

struct Member {
    Member *next;
    Type *ty;
    Token *tok;
    Token *name;
    int idx;
    int align;
    int offset;

    bool is_bitfield;
    int bit_offset;
    int bit_width;

    // C++
    bool is_base;       // a base class subobject
    Token *init_tok;    // default member initializer `= expr` or `{...}`
    int access;
};

extern Type *ty_void, *ty_bool, *ty_char, *ty_short, *ty_int, *ty_long, *ty_uchar,
    *ty_ushort, *ty_uint, *ty_ulong, *ty_float, *ty_double, *ty_ldouble, *ty_nullptr;

bool is_integer(Type *ty);
bool is_flonum(Type *ty);
bool is_numeric(Type *ty);
bool is_compatible(Type *t1, Type *t2);
bool is_class(Type *ty);
Type *copy_type(Type *ty);
Type *pointer_to(Type *base);
Type *ref_to(Type *base, bool rv);
Type *func_type(Type *return_ty);
Type *array_of(Type *base, int size);
Type *vla_of(Type *base, Node *expr);
Type *enum_type(void);
Type *struct_type(void);
Type *const_of(Type *ty);
Type *unqual(Type *ty);
Type *strip_ref(Type *ty);
void add_type(Node *node);
void add_type_all(Node *node);
char *type_str(Type *ty);
bool same_type(Type *a, Type *b);
Type *common_type(Type *ty1, Type *ty2);

// --- C++ (parse.c) ---

enum { ACC_PUBLIC, ACC_PROTECTED, ACC_PRIVATE };

struct Class {
    char *name;       // as written, with template arguments
    char *qname;      // qualified
    Type *ty;
    Scope *scope;     // members, nested types
    Class *base;      // primary (first) base class
    int nbases;
    Class *bases[8];
    int base_offsets[8];
    Obj *methods;     // linked by ->next? no: a list in `fns`
    Obj **fns;
    int nfns;
    bool polymorphic;
    bool has_own_vptr;
    int nvirt;
    Obj **vtable;
    Obj *vtable_var;
    bool complete;
    bool is_union;
    bool has_user_ctor;
    bool has_user_copy;
    bool has_user_dtor;
    bool has_user_assign;
    bool trivial;     // copied with memcpy, nothing to destroy
    bool trivial_init; // may be brace-initialized like a C struct (an aggregate)
    bool is_abstract;
    Obj *dtor;
    Obj *def_ctor, *copy_ctor, *move_ctor, *assign;
    Template *tmpl;   // the class template this is an instance of
    Type **targs;
    int ntargs;
    bool emitted_vtable;
    Type **copies;    // const copies made before the class was complete
    int ncopies;
};

// --- code generation (gen_x86.c) ---

void codegen(Obj *prog, Str *out);
int align_to(int n, int align);

// --- the driver ---

extern StringArray include_paths;
extern StringArray system_include_paths;
extern bool opt_fcommon;
extern bool cplusplus;
extern char *base_file;
extern bool opt_w;
