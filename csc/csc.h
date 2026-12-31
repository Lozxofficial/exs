// csc: a C# compiler for exs. It compiles C# source to Java class files
// (version 49, so no StackMapTable is needed) and writes a jar that the exs
// JVM runs with `java -jar`. The C# library (System.Console, List<T>,
// Dictionary<K,V>, LINQ, ...) is Java code in csc/lib, compiled into
// System.jar and copied into every jar csc writes.
//
// Library classes are read from System.jar and the JVM's rt.jar, so any of
// their public members can be called. Names follow C# conventions:
//   - a C# property X is a pair of methods get_X / set_X (or getX / isX on
//     java.* classes); an indexer is get_Item / set_Item;
//   - java.* methods are seen with a capital first letter (ToString,
//     CompareTo); a method named Foo$2 in the library is seen as Foo (so a
//     Java class can hold overloads that erase alike);
//   - a generic class Name with n type parameters may be called Name$n;
//   - ref and out parameters are one-element arrays;
//   - generics are erased, as in Java; value types in type arguments are
//     boxed (List<int> holds Integers).
#ifndef CSC_H
#define CSC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct Type Type;
typedef struct Class Class;
typedef struct Method Method;
typedef struct Field Field;
typedef struct Node Node;
typedef struct TypeSyn TypeSyn;
typedef struct Decl Decl;
typedef struct Member Member;
typedef struct Param Param;
typedef struct Code Code;

// ---- utilities (main.c) ----
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t m);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *fmt(const char *f, ...);
_Noreturn void fatal(const char *f, ...);
void error_at(int line, const char *f, ...);
extern const char *cur_file;
extern int nerrors;

#define VEC(T) struct { T *data; int len, cap; }
#define vpush(v, x)                                                            \
    do {                                                                       \
        if ((v).len == (v).cap) {                                              \
            (v).cap = (v).cap ? (v).cap * 2 : 8;                               \
            (v).data = xrealloc((v).data, (v).cap * sizeof *(v).data);         \
        }                                                                      \
        (v).data[(v).len++] = (x);                                             \
    } while (0)

typedef VEC(Node *) NodeVec;
typedef VEC(Member *) MemberVec;
typedef VEC(Decl *) DeclVec;
typedef VEC(Param *) ParamVec;
typedef VEC(TypeSyn *) SynVec;
typedef VEC(char *) StrVec;
typedef VEC(Method *) MethodVec;
typedef VEC(Field *) FieldVec;
typedef VEC(Type *) TypeVec;

// ---- tokens (lex.c) ----
enum {
    TK_EOF,
    TK_IDENT,
    TK_KEYWORD,
    TK_INT,    // ival, suffix in is_long/is_unsigned
    TK_REAL,   // dval, is_float
    TK_CHAR,   // ival
    TK_STRING, // str/len
    TK_INTERP, // $"..." : str is the raw text between the quotes
    TK_PUNCT,
};

typedef struct {
    int kind;
    char *text; // identifier, keyword or punctuator
    char *str;  // string contents
    int len;
    int64_t ival;
    double dval;
    bool is_long, is_float, is_unsigned, is_decimal, verbatim;
    int line;
    int pos; // offset in the source: `>` `>` with nothing between is a shift
} Token;

Token *lex(const char *src, int *ntok);

// ---- syntax ----
enum { M_PUBLIC = 1, M_PRIVATE = 2, M_PROTECTED = 4, M_INTERNAL = 8, M_STATIC = 16,
       M_ABSTRACT = 32, M_VIRTUAL = 64, M_OVERRIDE = 128, M_SEALED = 256, M_READONLY = 512,
       M_CONST = 1024, M_NEW = 2048, M_EXTERN = 4096, M_PARTIAL = 8192, M_ASYNC = 16384,
       M_UNSAFE = 32768 };

struct TypeSyn {
    char *name;      // simple name, or a keyword type ("int")
    TypeSyn *qual;   // A.B: qual = A
    SynVec args;     // type arguments
    int arrays;      // number of [] (jagged)
    int rank;        // rank of the outermost array ([,] = 2)
    bool nullable;   // T?
    bool is_var;     // `var`
    bool tuple;      // (int, string): not supported
    int line;
};

enum {
    // expressions
    E_INT, E_LONG, E_REAL, E_FLOAT, E_CHAR, E_STRING, E_BOOL, E_NULL,
    E_INTERP,  // parts: E_STRING pieces and E_INTERP_HOLE
    E_HOLE,    // lhs = expression, str = format, ival = alignment (has_align)
    E_NAME,    // name, targs
    E_MEMBER,  // lhs.name<targs>
    E_CALL,    // lhs(args)
    E_INDEX,   // lhs[args]
    E_NEW,     // new type(args) { init }
    E_NEWARRAY,// new type[size] { init } (type = element type, args = sizes)
    E_ARRAYLIT,// { a, b } in an initializer (args)
    E_UNARY,   // op lhs
    E_PREINC, E_PREDEC, E_POSTINC, E_POSTDEC,
    E_BINARY,  // lhs op rhs
    E_ASSIGN,  // lhs op= rhs (op 0 for =)
    E_COND,    // cond ? lhs : rhs
    E_CAST,    // (type) lhs
    E_IS,      // lhs is type [name]   or   lhs is pattern
    E_AS,      // lhs as type
    E_LAMBDA,  // params => body / expr
    E_THIS, E_BASE,
    E_DEFAULT, // default(type) or default
    E_TYPEEXPR,// a keyword type used as an expression (int.Parse)
    E_TYPEOF, E_NAMEOF,
    E_SWITCH,  // lhs switch { arms }
    E_OUTVAR,  // out Type name (in an argument)
    E_THROWX,  // throw expression
    E_CHECKED, // checked(e)/unchecked(e)
    E_INITOBJ, // { Name = value } member initializer (name, rhs)
    E_TUPLE,   // (a, b): not supported
    E_ARGMOD,  // ref/out wrapper: ival = 1 ref, 2 out
    E_DISCARD, // _
    E_WITH,    // lhs with { init }
    E_FROMEND, // ^lhs (index from the end)
    // patterns
    P_CONST,   // lhs = constant expression
    P_TYPE,    // type [name]
    P_REL,     // op lhs (<, <=, >, >=)
    P_NOT, P_AND, P_OR,
    P_VAR,     // var name
    P_ANY,     // _
    P_PROP,    // type? { Name: pattern, ... } [name]
    // statements
    S_BLOCK, S_EXPR, S_VAR, S_IF, S_WHILE, S_DO, S_FOR, S_FOREACH, S_SWITCH,
    S_BREAK, S_CONTINUE, S_RETURN, S_THROW, S_TRY, S_EMPTY, S_USING, S_LOCALFN,
    S_LABEL, S_GOTO, S_YIELD, S_YIELDBREAK, S_CHECKED, S_LOCK,
};

struct Node {
    int kind;
    int line;
    int op;          // operator token as a small code (see OP_*)
    char *name;
    char *str;
    int len;
    int64_t ival;
    double dval;
    bool flag;       // E_IS with declaration, ...
    Node *lhs, *rhs, *cond, *body, *els, *init, *inc;
    NodeVec args;    // call/new arguments, block statements, array elements
    NodeVec list2;   // object initializer, for-incrementors, catch clauses...
    SynVec targs;
    TypeSyn *type;
    ParamVec params; // lambda / local function parameters
    Member *fn;      // local function
    // filled in by codegen
    Type *ty;
    void *sym;
};

// operators
enum { OP_ADD = 1, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_AND, OP_OR, OP_XOR, OP_SHL, OP_SHR,
       OP_LAND, OP_LOR, OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE, OP_NOT, OP_NEG, OP_PLUS,
       OP_BITNOT, OP_COALESCE, OP_USHR };

struct Param {
    TypeSyn *type;
    char *name;
    int mod; // 1 ref, 2 out, 3 params, 4 this, 5 in
    Node *def;
};

enum { D_CLASS, D_STRUCT, D_INTERFACE, D_ENUM, D_DELEGATE, D_RECORD };
enum { K_FIELD, K_METHOD, K_CTOR, K_PROPERTY, K_INDEXER, K_CONST, K_SCTOR, K_OPERATOR,
       K_ENUMVAL, K_CONVERSION, K_EVENT };

struct Member {
    int kind;
    int mods;
    int line;
    TypeSyn *type;
    char *name;
    SynVec tparams_syn; // unused
    StrVec tparams;
    ParamVec params;
    Node *body;        // block, or expression body (expr_body)
    bool expr_body;
    Node *init;        // field initializer / enum value / property initializer
    // properties
    Node *get, *set;   // accessor bodies (NULL for auto)
    bool has_get, has_set, auto_prop, get_expr, set_expr, init_only;
    // constructors: : base(...) / : this(...)
    int ctor_call; // 0 none, 1 base, 2 this
    NodeVec ctor_args;
    Decl *owner;
    Method *method, *setter;
    Field *field;
    StrVec cons_names; // where T : X
    SynVec cons_types;
};

typedef struct {
    StrVec usings;      // namespaces
    StrVec alias_names; // using X = Y;
    SynVec alias_types;
    StrVec static_usings; // using static System.Math;
} Usings;

struct Decl {
    int kind;
    int mods;
    int line;
    char *name;
    char *ns;          // namespace, "" for none
    Decl *outer;
    StrVec tparams;
    SynVec bases;
    MemberVec members;
    DeclVec nested;
    Usings *usings;
    const char *file;
    // delegate
    TypeSyn *ret;
    ParamVec params;   // delegate parameters / primary constructor (record)
    Class *cls;
    StrVec cons_names;
    SynVec cons_types;
    Node *base_args;   // record Base(args)
};

// ---- types ----
enum { T_VOID, T_BOOL, T_BYTE, T_SBYTE, T_CHAR, T_SHORT, T_USHORT, T_INT, T_UINT, T_LONG,
       T_ULONG, T_FLOAT, T_DOUBLE, T_DECIMAL, T_NULL, T_CLASS, T_ARRAY, T_TVAR, T_ERROR,
       T_LAMBDA, T_GROUP, T_ENUM };

struct Type {
    int kind;
    Class *cls;   // T_CLASS
    Type **args;  // T_CLASS type arguments
    int nargs;
    Type *elem;   // T_ARRAY
    int rank;     // T_ARRAY: 2 for T[,] (stored as T[][])
    char *tvname; // T_TVAR
    Type *bound;  // T_TVAR erasure (NULL = object)
    Type *cbound; // T_TVAR: a `where T : X` constraint of C# code (members, conversions)
    Node *lambda; // T_LAMBDA: the lambda expression
    void *group;  // T_GROUP: method group
};

enum { C_INTERFACE = 1, C_ABSTRACT = 2, C_STATIC = 4, C_ENUM = 8, C_DELEGATE = 16,
       C_STRUCT = 32, C_SEALED = 64, C_RECORD = 128, C_EXTENSIONS = 256 };

struct Class {
    char *name;    // JVM name, e.g. System/Collections/Generic/List
    char *csname;  // C# simple name
    int flags;
    bool loaded;   // members known
    bool from_lib;
    bool java;     // in a java.* package: members capitalized
    StrVec tparams;
    Type **tbounds;
    Type *super;   // with type arguments
    TypeVec ifaces;
    FieldVec fields;
    MethodVec methods;
    Decl *decl;    // user classes
    Class *outer;
    Method *invoke; // delegate: its Invoke method
    int lambdas;   // count of synthetic lambda methods
    // output
    void *out;     // ClassWriter
};

struct Field {
    char *name;   // C# name
    char *jname;  // JVM name
    Type *type;
    Class *owner;
    bool is_static, is_const, readonly;
    int cv_kind;  // constant value: 0 none, 1 int/long/char/bool, 2 double, 3 string
    int64_t cv_int;
    double cv_dbl;
    char *cv_str;
    Member *decl;
};

struct Method {
    char *name;    // C# name
    char *jname;   // JVM name
    Class *owner;
    Type *ret;
    Type **params;
    int nparams;
    int *pmods;    // 1 ref, 2 out (the JVM type is an array)
    Node **defaults;
    bool is_static, is_abstract, is_virtual, is_ctor, varargs, is_private, ext, is_override;
    StrVec tparams; // generic method
    Type **tbounds;
    char *desc;    // JVM descriptor, built on demand
    Member *decl;
    Node *lambda;  // a synthesized lambda body
    bool generated;
};

// types.c
extern Type *ty_void, *ty_bool, *ty_byte, *ty_sbyte, *ty_char, *ty_short, *ty_ushort, *ty_int,
    *ty_uint, *ty_long, *ty_ulong, *ty_float, *ty_double, *ty_decimal, *ty_null, *ty_error;
extern Type *ty_object, *ty_string;
void types_init(void);
Type *new_type(int kind);
Type *class_type(Class *c, Type **args, int nargs);
Type *array_of(Type *elem);
Type *md_array_of(Type *base, int rank);
Type *md_base(Type *t);
Type *tvar(const char *name, Type *bound);
bool is_prim(Type *t);
bool is_numeric(Type *t);
bool is_integral(Type *t);
bool is_wide(Type *t); // long or double: two slots
bool is_ref(Type *t);
bool same_type(Type *a, Type *b);
char *type_name(Type *t);
char *descriptor(Type *t);
char *method_desc(Method *m);
Type *erasure(Type *t);
Type *box_type(Type *t);
Type *unbox_type(Type *t);
Type *subst(Type *t, StrVec *names, Type **args);
Type *member_type(Type *recv, Class *owner, Type *t);
bool is_subclass(Class *a, Class *b);
Type *super_view(Type *t, Class *target);
int conversion_cost(Type *from, Type *to, Node *e);
bool implicit_ok(Type *from, Type *to, Node *e);
Type *numeric_promote(Type *a, Type *b);
bool is_string(Type *t);
bool is_class(Type *t, const char *name);
bool is_struct(Type *t);
bool is_delegate(Type *t);
bool is_enum(Type *t);
Type *enum_base(Type *t);

// ---- classes (classes.c) ----
extern StrVec lib_jars;
Class *find_class(const char *jname);
Class *lookup_class_jvm(const char *jname); // may load from a jar
Class *new_class(const char *jname);
void load_members(Class *c);
bool package_exists(const char *ns_slash);
uint8_t *jar_read(const char *jname, size_t *len, const char **which_jar);
void add_jar(const char *path);
void copy_runtime_into(void *zipwriter);
Field *find_field(Class *c, const char *name, Type **owner_view, Type *recv);
void parse_signature_class(Class *c, const char *sig);

// ---- output (classfile.c) ----
typedef struct ClassWriter ClassWriter;
typedef struct { int pos; int stack; bool placed; int *refs; int nrefs, cap; } Label;

struct Code {
    uint8_t *buf;
    int len, cap;
    int stack, max_stack;
    int max_locals;
    bool reachable;
    struct { int start, end, handler, type; } *ex;
    int nex, exap;
    ClassWriter *cw;
    struct { int pc, line; } *lines;
    int nlines, linecap;
};

ClassWriter *cw_new(const char *name, const char *super, int access);
void cw_add_iface(ClassWriter *cw, const char *name);
int cp_utf8(ClassWriter *cw, const char *s);
int cp_class(ClassWriter *cw, const char *name);
int cp_string(ClassWriter *cw, const char *s, int len);
int cp_int(ClassWriter *cw, int32_t v);
int cp_long(ClassWriter *cw, int64_t v);
int cp_float(ClassWriter *cw, float v);
int cp_double(ClassWriter *cw, double v);
int cp_field(ClassWriter *cw, const char *cls, const char *name, const char *desc);
int cp_method(ClassWriter *cw, const char *cls, const char *name, const char *desc, bool iface);
int cp_nametype(ClassWriter *cw, const char *name, const char *desc);
int cp_methodhandle(ClassWriter *cw, int kind, int ref);
int cp_methodtype(ClassWriter *cw, const char *desc);
int cp_indy(ClassWriter *cw, int bsm, const char *name, const char *desc);
int cw_bootstrap(ClassWriter *cw, int mh, int *args, int nargs);
void cw_field(ClassWriter *cw, int access, const char *name, const char *desc, int cv_index);
void cw_method(ClassWriter *cw, int access, const char *name, const char *desc, Code *code,
               const char *signature);
void cw_set_signature(ClassWriter *cw, const char *sig);
void cw_set_source(ClassWriter *cw, const char *file);
uint8_t *cw_finish(ClassWriter *cw, size_t *len);

// zip writer
typedef struct Zip Zip;
Zip *zip_new(void);
void zip_add(Zip *z, const char *name, const uint8_t *data, size_t len);
void zip_add_raw(Zip *z, const char *name, const uint8_t *local_hdr_and_data, size_t len,
                 uint32_t crc, uint32_t csize, uint32_t size, uint16_t method);
bool zip_has(Zip *z, const char *name);
bool zip_write(Zip *z, const char *path);

// ---- parser (parse.c) ----
void parse_file(const char *file, const char *src, DeclVec *out);
extern DeclVec all_decls;

// ---- code generation (gen.c) ----
void declare_all(DeclVec *decls);
void compile_all(DeclVec *decls, Zip *zip);
extern char *main_class;

#endif
