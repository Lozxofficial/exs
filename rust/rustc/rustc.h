// rustc for exs: a Rust compiler written from scratch.
//
// Pipeline: lex.c (tokens) -> parse.c (AST) -> resolve.c (modules, names,
// impls) -> infer.c (type inference, one function instance at a time, with
// generics monomorphized like templates) -> lower.c (typed AST -> ir.h, a
// target-neutral IR over stack slots) -> x86.c (IR -> x86-64 machine code)
// -> emit.c (an exs executable: the prelinked runtime rt.elf plus the new
// code). Most of the standard library is Rust source (lib/rust/prelude.rs),
// compiled with every program.
#ifndef RUSTC_H
#define RUSTC_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>

// ---------- utilities (util.c) ----------
typedef struct {
    void **items;
    int len, cap;
} List;
void list_push(List *l, void *p);
#define LIST_AT(l, i) ((l).items[i])

typedef struct {
    char *s;
    int len, cap;
} Buf;
void buf_add(Buf *b, const void *p, int n);
void buf_addc(Buf *b, char c);
void buf_adds(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

void *xmalloc(size_t n);  // zeroed
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
const char *intern(const char *s, int len);
const char *intern0(const char *s);

typedef struct SrcFile {
    const char *path;
    const char *text;
    int len;
} SrcFile;

typedef struct Loc {
    SrcFile *file;
    int line, col;
} Loc;

_Noreturn void fatal_at(Loc loc, const char *f, ...) __attribute__((format(printf, 2, 3)));
_Noreturn void fatal(const char *f, ...) __attribute__((format(printf, 1, 2)));
void note_at(Loc loc, const char *f, ...) __attribute__((format(printf, 2, 3)));
extern int verbose;

// ---------- tokens (lex.c) ----------
enum {
    TK_EOF,
    TK_IDENT,
    TK_INT,
    TK_FLOAT,
    TK_STR,
    TK_BSTR,
    TK_CHAR,
    TK_BYTE,
    TK_LIFETIME,
    TK_PUNCT,
};

typedef struct Token {
    int kind;
    Loc loc;
    const char *text;  // interned: identifier, punctuation, lifetime name, literal suffix
    const char *str;   // string literal contents
    int slen;
    uint64_t ival;
    double fval;
    const char *suffix;  // literal suffix (i32, u8, f64...), interned or NULL
    bool space_before;   // whitespace before (to tell `a < b` from generics... unused) and joint ops
} Token;

Token *lex(SrcFile *f, int *count);

// ---------- AST (parse.c) ----------
typedef struct Node Node;
typedef struct Path Path;
typedef struct Generics Generics;
typedef struct FnDecl FnDecl;
typedef struct AdtDef AdtDef;
typedef struct Variant Variant;
typedef struct TraitDef TraitDef;
typedef struct ImplDef ImplDef;
typedef struct Module Module;
typedef struct Item Item;
typedef struct Type Type;
typedef struct Local Local;
typedef struct ClosureInfo ClosureInfo;

typedef struct PathSeg {
    const char *name;
    List args;  // generic args: Node* (types)
    List assoc; // associated type bindings in bounds: Iterator<Item = T>: AssocBind*
    bool has_args;
    // Fn(A, B) -> C sugar in bounds
    bool fn_sugar;
    Node *fn_ret;
} PathSeg;

typedef struct AssocBind {
    const char *name;
    Node *ty;
} AssocBind;

struct Path {
    List segs;  // PathSeg*
    bool global;
    Node *qself;          // <T as Trait>::x : qself = T
    Path *qtrait;         // ... trait path (or NULL for <T>::x)
    int ntrait_segs;      // with qself: segments belonging to trait path
};

enum {
    // expressions
    E_INT = 1, E_FLOAT, E_STR, E_BSTR, E_CHAR, E_BOOL, E_PATH, E_TUPLE, E_ARRAY, E_ARRAY_REP,
    E_STRUCT, E_CALL, E_METHOD, E_FIELD, E_INDEX, E_UNARY, E_BINARY, E_ASSIGN, E_OPASSIGN,
    E_CAST, E_BLOCK, E_IF, E_LET, E_WHILE, E_LOOP, E_FOR, E_MATCH, E_BREAK, E_CONTINUE,
    E_RETURN, E_CLOSURE, E_RANGE, E_TRY, E_REF, E_DEREF, E_FORMAT, E_MACRO_PANIC, E_AND, E_OR,
    E_TYPE_ASCRIBE_UNUSED,
    // statements
    S_LET, S_EXPR, S_SEMI, S_ITEM, S_EMPTY,
    // patterns
    P_WILD, P_BIND, P_LIT, P_RANGE, P_TUPLE, P_PATH, P_TSTRUCT, P_STRUCT, P_REF, P_OR, P_REST, P_SLICE,
    // types
    T_PATH, T_REF, T_PTR, T_TUPLE, T_ARRAY, T_SLICE, T_FN, T_NEVER, T_INFER, T_IMPL, T_DYN,
};

enum { UN_NEG = 1, UN_NOT };
enum {
    BIN_ADD = 1, BIN_SUB, BIN_MUL, BIN_DIV, BIN_REM, BIN_AND, BIN_OR, BIN_XOR, BIN_SHL, BIN_SHR,
    BIN_EQ, BIN_NE, BIN_LT, BIN_LE, BIN_GT, BIN_GE,
};

typedef struct FieldInit {
    const char *name;
    Node *expr;
    Loc loc;
} FieldInit;

typedef struct FieldPat {
    const char *name;
    Node *pat;
} FieldPat;

typedef struct MatchArm {
    Node *pat;
    Node *guard;
    Node *body;
} MatchArm;

// One piece of a format string: literal text, or an argument with its spec.
typedef struct FmtPiece {
    const char *lit;
    int litlen;
    int arg;           // index into args, -1 for literal
    char trait;        // 0 Display, '?' Debug, 'x', 'X', 'b', 'o', 'e'
    char fill;
    char align;        // 0, '<', '>', '^'
    int flags;         // 1 '+', 2 '#', 4 '0', 8 '-'
    int width;         // -1 none
    int width_arg;     // width from argument (n$ or name$), -1 none
    int prec;          // -1 none
    int prec_arg;
} FmtPiece;

enum { FMT_STRING, FMT_PRINT, FMT_EPRINT, FMT_WRITE, FMT_PANIC };

struct Node {
    int kind;
    int id;  // per body: index into an instance's side tables
    Loc loc;
    Node *a, *b, *c;  // children (meaning depends on kind)
    List list;        // children list
    List list2;
    Path *path;
    const char *name;  // identifiers, field names, labels
    uint64_t ival;
    double fval;
    const char *str;
    int slen;
    const char *suffix;
    int op;
    int flags;
    Item *item;  // S_ITEM
    FnDecl *fn;  // closures: the closure's own decl (params, ret)
};

// Node flags
enum {
    NF_MUT = 1,        // &mut, let mut, P_BIND mut, *mut
    NF_REF = 2,        // P_BIND ref
    NF_MOVE = 4,       // move closure
    NF_INCLUSIVE = 8,  // ..=
    NF_NEWLINE = 16,   // println
    NF_UNSAFE = 32,
    NF_SEMI = 64,      // block ends with a statement (no tail value)
    NF_TUPLEIDX = 128, // E_FIELD with numeric name
    NF_SHORTHAND = 256,
    NF_CONST_BLOCK = 512,
};

typedef struct GenericParam {
    const char *name;
    List bounds;  // Path*
    bool is_const;
    Node *const_ty;
} GenericParam;

typedef struct WherePred {
    Node *ty;
    List bounds;  // Path*
} WherePred;

struct Generics {
    List params;  // GenericParam*
    List where;   // WherePred*
};

typedef struct Param {
    Node *pat;
    Node *ty;
} Param;

enum { SELF_NONE, SELF_VALUE, SELF_REF, SELF_MUTREF, SELF_TYPED };

struct FnDecl {
    const char *name;
    Loc loc;
    Generics *generics;
    List params;  // Param*  (not including self)
    int self_kind;
    bool self_mut;  // `mut self`
    Node *self_ty;  // SELF_TYPED: self: Box<Self> etc
    Node *ret;      // NULL: ()
    Node *body;     // NULL: no body (trait decl, extern)
    int nids;       // node ids used in the body
    bool is_extern;  // extern "C"
    bool is_intrinsic;
    bool is_const;
    bool is_pub;
    // owners
    ImplDef *impl;
    TraitDef *trait;
    Module *mod;
    int index;  // order in owner
    // closures
    Node *closure;
    const char *link_name;
    bool is_test;
};

typedef struct FieldDef {
    const char *name;
    Node *ty;
    bool is_pub;
} FieldDef;

enum { VK_UNIT, VK_TUPLE, VK_STRUCT };

struct Variant {
    const char *name;
    int kind;
    List fields;  // FieldDef*
    AdtDef *adt;
    int index;
    Node *discr;
    int64_t discr_val;
};

enum { ADT_STRUCT, ADT_ENUM, ADT_UNION };

struct AdtDef {
    int kind;
    const char *name;
    Loc loc;
    Generics *generics;
    List variants;  // Variant* (a struct has one, with the struct's name)
    Module *mod;
    List derives;  // const char*
    const char *lang;  // "String", "Vec", "Box", "Option"...
    bool is_copy;      // derive(Copy) or prelude lang copy
    int repr_int;      // enum #[repr(u8)] etc: 0 or IK_*
    const char *gen_src, *where_src;  // source of <...> and where preds, for derives
    int default_variant;  // #[default] variant + 1
};

typedef struct TraitItemType {
    const char *name;
    List bounds;
    Node *def;  // default
} AssocTy;

struct TraitDef {
    const char *name;
    Loc loc;
    Generics *generics;
    List methods;  // FnDecl*
    List assoc;    // AssocTy*
    List supers;   // Path*
    Module *mod;
    const char *lang;
    List impls;  // ImplDef*
    List consts; // Item* (I_CONST)
};

struct ImplDef {
    Loc loc;
    Generics *generics;
    Path *trait_path;  // NULL: inherent
    TraitDef *trait;
    Node *self_ty;
    List methods;  // FnDecl*
    List assoc;    // AssocTy* (type Name = T)
    List consts;   // Item*
    Module *mod;
    bool negative;
    bool for_int;    // impl ... for __Int (every integer type)
    bool for_float;  // __Float
    int id;
};

enum { I_FN = 1, I_STRUCT, I_ENUM, I_TRAIT, I_IMPL, I_MOD, I_USE, I_CONST, I_STATIC, I_TYPE, I_EXTERN, I_MACRO };

typedef struct UseTree UseTree;
struct UseTree {
    Path *prefix;
    const char *alias;  // `as x`, or NULL
    bool glob;
    bool is_self;       // {self}
    List children;  // UseTree*: { a, b::c }
    bool has_children;
};

struct Item {
    int kind;
    const char *name;
    Loc loc;
    bool is_pub;
    FnDecl *fn;
    AdtDef *adt;
    TraitDef *trait;
    ImplDef *impl;
    Module *mod;  // I_MOD: the module; otherwise owner
    UseTree *use;
    Node *ty;     // const/static/type alias
    Node *expr;   // const/static value
    Generics *generics;  // type alias
    bool is_mut;  // static mut
    int nids;
    List attrs;   // const char*: derive names collected etc
    int index;    // statics: global index
    FnDecl *init_fn;  // const/static: synthesized fn computing the value
};

struct Module {
    const char *name;
    Module *parent;
    List items;  // Item*
    // name tables (filled by resolve.c)
    List names;  // Binding*
    List globs;  // Module* glob imports, or enum adt (as Item*)
    List glob_items;  // Item* for each glob
    const char *path;  // directory for `mod foo;` files
    bool resolved;
    bool is_prelude;
};

// ---------- types (types.c) ----------
enum {
    IK_I8, IK_I16, IK_I32, IK_I64, IK_I128, IK_ISIZE,
    IK_U8, IK_U16, IK_U32, IK_U64, IK_U128, IK_USIZE,
};

enum {
    TY_INT = 1, TY_FLOAT, TY_BOOL, TY_CHAR, TY_STR, TY_NEVER, TY_TUPLE, TY_ARRAY, TY_SLICE,
    TY_REF, TY_PTR, TY_ADT, TY_FNPTR, TY_CLOSURE, TY_VAR, TY_DYN, TY_FNDEF,
    TY_CONST,  // the value of a const generic argument (len)
};

enum { VAR_GENERAL, VAR_INT, VAR_FLOAT };

typedef struct DynBound {
    TraitDef *trait;
    Type **args;
    int nargs;
    Type *fn_ret;  // Fn traits: dyn Fn(A) -> R : args[0] = tuple of params
} DynBound;

struct Type {
    int kind;
    int ik;       // TY_INT kind, TY_FLOAT bits (32/64)
    bool mut;     // TY_REF, TY_PTR
    Type **args;  // ADT args; tuple elems; ref/ptr/slice/array: args[0]; fnptr params
    int nargs;
    int64_t len;  // TY_ARRAY (-1 with args[1] a var: a const generic length), TY_CONST
    AdtDef *adt;
    Type *ret;    // TY_FNPTR
    // closures
    ClosureInfo *cl;
    struct Instance *parent;  // closure: the instance it lives in
    // dyn
    DynBound *dyn;
    // TY_FNDEF: a function item (zero-sized), carries the callee
    struct Callee *fndef;
    // vars
    int var_id;
    int var_kind;
    Type *ref;  // bound value (union-find)
};

Type *ty_int(int ik);
Type *ty_float(int bits);
extern Type *T_BOOL, *T_CHAR, *T_STR, *T_UNIT, *T_NEVERT, *T_USIZE, *T_ISIZE, *T_I32, *T_U8, *T_F64, *T_I64, *T_U32, *T_U64;
Type *ty_ref(Type *t, bool mut);
Type *ty_ptr(Type *t, bool mut);
Type *ty_slice(Type *t);
Type *ty_array(Type *t, int64_t n);
Type *ty_array_var(Type *t, Type *n);
Type *ty_const(int64_t v);
int64_t ty_array_len(Type *t);
Type *ty_tuple(Type **elems, int n);
Type *ty_adt(AdtDef *adt, Type **args, int n);
Type *ty_fnptr(Type **params, int n, Type *ret);
Type *ty_var(int kind);
Type *ty_resolve(Type *t);  // follow var links (shallow)
Type *ty_deep(Type *t);     // fully substitute vars
bool ty_has_vars(Type *t);
bool ty_unify(Type *a, Type *b);
bool ty_equal(Type *a, Type *b);
const char *ty_str(Type *t);   // for diagnostics (rust syntax)
const char *ty_mangle(Type *t);
void ty_default_vars(Type *t);  // int -> i32, float -> f64
int trail_mark(void);
void trail_undo(int mark);
bool ty_is_int(Type *t);
bool ty_is_signed(Type *t);
bool ty_is_unit(Type *t);
bool ty_is_copy(Type *t);
int int_size(int ik);

// layout (layout.c)
typedef struct Layout {
    int64_t size, align;
} Layout;
Layout ty_layout(Type *t);
int64_t field_offset(Type *t, int variant, int field);  // struct/tuple/enum payload
int64_t enum_payload_offset(Type *t);
int64_t enum_tag_size(Type *t);
Type *field_type(Type *adt_ty, Variant *v, int field);
bool ty_is_fat_ptr(Type *t);  // &str, &[T], &dyn
bool ty_is_unsized(Type *t);

// ---------- names (resolve.c) ----------
enum { DEF_NONE, DEF_ITEM, DEF_VARIANT, DEF_MODULE, DEF_LOCAL, DEF_PRIM, DEF_GENERIC, DEF_SELF_TY };

typedef struct Def {
    int kind;
    Item *item;
    Variant *variant;
    Module *mod;
    int prim;  // DEF_PRIM: TY_* or IK via encoding
} Def;

typedef struct Binding {
    const char *name;
    int ns;  // 0 types/modules, 1 values, 2 macros
    Def def;
    bool is_use;
    UseTree *use;
    Module *use_mod;
    bool resolving;
} Binding;

extern Module *crate_root;
extern bool lookup_cache_on;
extern Module *std_root;  // the prelude crate
extern List all_impls;    // ImplDef*
extern List all_traits;
extern List all_statics;  // Item*
void resolve_crate(Module *root);
bool lookup_path(Module *m, Path *p, int nsegs, int ns, Def *out, Loc loc);
bool lookup_name(Module *m, const char *name, int ns, Def *out);
Def lookup_lang(const char *path);  // "std::fmt::Formatter" etc
AdtDef *lang_adt(const char *name);
TraitDef *lang_trait(const char *name);
FnDecl *lang_fn(const char *name);

// ---------- inference (infer.c) ----------
// A callee: a function and its type arguments (impl/trait generics then the
// function's own), or a trait method whose impl is picked once types are known.
typedef struct Callee {
    FnDecl *fn;       // function (inherent/impl/free), or trait method decl
    Type **targs;     // all generic args: [Self (trait default/deferred)] parent... own...
    int ntargs;
    Type *self_ty;    // Self
    TraitDef *trait;  // deferred trait method: impl selected at lowering
    Type **trait_args;
    int ntrait_args;
    bool deferred;
    Variant *ctor;    // tuple struct / variant constructor used as a function
    Type *ctor_ty;
} Callee;

// adjustments recorded on expressions
typedef struct Adjust {
    int derefs;        // builtin/overloaded derefs before use
    unsigned char overloaded[8];  // per deref step: 1 = Deref::deref call
    int autoref;       // 0 none, 1 &, 2 &mut
    bool unsize;       // array -> slice after autoref
    Type *steps[9];    // type at each step
} Adjust;

typedef struct Coerce {
    int kind;  // 0 none, 1 deref-chain reborrow, 2 unsize array->slice, 3 to dyn, 4 closure->fnptr, 5 mut->const ptr
    int derefs;
    unsigned char overloaded[8];
    Type *steps[9];
    Type *target;
    Type *src;
} Coerce;

enum { BM_MOVE, BM_REF, BM_MUTREF };

struct Local {
    const char *name;
    Type *ty;
    bool mut;
    Node *decl;
    int slot;     // lowering
    int id;
    struct Instance *owner_inst;
    ClosureInfo *closure;  // declared inside this closure (NULL: fn body)
    bool is_param;
};

struct ClosureInfo {
    Node *node;
    List captures;  // Local*
    bool is_move;
    Type *ty;       // TY_CLOSURE
    Type **params;
    int nparams;
    Type *ret;
    ClosureInfo *parent;
    int kind;       // 0 Fn, 1 FnMut, 2 FnOnce (unused)
    List locals;    // params' locals
};

typedef struct Instance {
    int kind;  // INST_FN, INST_CLOSURE, INST_STATIC_INIT, INST_DROPGLUE, INST_VTABLE_SHIM
    FnDecl *fn;
    Type **targs;
    int ntargs;
    Type *self_ty;
    const char *key;
    int idx;
    // inference results (per node id)
    int nids;
    Type **ty;
    Callee **callee;  // calls, method calls, paths to fns
    Adjust **adj;     // method receivers / field bases / index bases
    Coerce **coerce;
    Def *res;         // path resolution
    Local **local;    // path -> local; pattern binding -> local
    Type **cgen;      // path -> the value of a const generic parameter (TY_CONST once known)
    int *bm;          // pattern binding mode / match ergonomics derefs on patterns
    int *pderef;      // patterns: auto-deref count (match ergonomics)
    int *field_idx;   // field expressions: field index; struct literals...
    Variant **variant;  // struct lits / patterns
    ClosureInfo **closure;
    List locals;
    Type *ret_ty;
    // for closures: the closure and the instance that contains it
    ClosureInfo *cl;
    struct Instance *parent;
    Type *closure_ty;
    struct IRFunc *ir;
    bool lowered;
    Item *static_item;
    Type *drop_ty;
    // vtable shims
    struct Instance *target;
} Instance;

enum { INST_FN, INST_CLOSURE, INST_STATIC_INIT, INST_DROPGLUE };

Instance *instance_get(Callee *c, Loc loc);
Instance *instance_closure(Instance *parent, ClosureInfo *cl);
void infer_instance(Instance *in);
Callee *resolve_trait_call(TraitDef *tr, const char *method, Type *self_ty, Type **targs, int ntargs, Loc loc);
ImplDef *find_impl(TraitDef *tr, Type *self_ty, Type **trait_args, int ntargs, Type ***impl_args_out);
Type *assoc_type(TraitDef *tr, Type *self_ty, Type **trait_args, int ntargs, const char *name, Loc loc);
Type *ast_type_in(Instance *in, Node *t);
Type *fn_sig_type(Callee *c, int i);  // param type i (-1: ret), self param = 0 for methods
extern List instances;
extern List inst_queue;
Instance *drop_glue(Type *t);
bool ty_needs_drop(Type *t);

// ---------- IR (ir.h) ----------
#include "ir.h"

// lowering (lower.c)
void lower_instance(Instance *in);
extern List statics_data;  // per static

// backend (x86.c)
typedef struct CodeBuf {
    uint8_t *code;
    int len, cap;
} CodeBuf;

// executable (emit.c)
int emit_program(const char *rt_path, const char *out_path, Instance *main_inst);

#endif
