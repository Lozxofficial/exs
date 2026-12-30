// Parser internals shared by parse.c (C) and cxx.c (the C++ additions).
#pragma once
#include "cc.h"

enum { SC_BLOCK, SC_NAMESPACE, SC_CLASS };

// What a name in a scope stands for.
typedef struct VarScope VarScope;
struct VarScope {
    Obj *var;          // variable, or the first function of an overload set
    Type *type_def;    // typedef (and, in C++, class and enum names)
    Type *enum_ty;     // enum constant
    int64_t enum_val;
    Scope *ns;         // C++ namespace
    Template *tmpl;    // C++ class or alias template
};

struct Scope {
    Scope *parent;
    int kind;
    HashMap vars;
    HashMap tags;
    Class *cls;        // SC_CLASS
    char *name;        // namespace name ("" for the global one)
    char *qname;       // qualified prefix, "a::b::" or ""
    Scope **usings;    // `using namespace` directives
    int nusings;
};

// Storage classes and other declaration attributes.
typedef struct {
    bool is_typedef;
    bool is_static;
    bool is_extern;
    bool is_extern_c;
    bool is_inline;
    bool is_tls;
    bool is_weak;
    bool is_packed;
    bool is_virtual;
    bool is_explicit;
    bool is_friend;
    bool is_constexpr;
    bool is_noreturn;
    bool is_ctor;       // __attribute__((constructor))
    bool is_used;
    char *alias;        // __attribute__((alias("x")))
    char *asm_label;    // asm("name") after a declarator
    int align;
} VarAttr;

// A variable initializer, as a tree: arrays and structs have children.
typedef struct Initializer Initializer;
struct Initializer {
    Initializer *next;
    Type *ty;
    Token *tok;
    bool is_flexible;
    Node *expr;
    Initializer **children;
    Member *mem;        // the union member initialized
    Token *ctor_tok;    // C++: the initializer of a class with constructors
};

// For local variable initializers.
typedef struct InitDesg InitDesg;
struct InitDesg {
    InitDesg *next;
    int idx;
    Member *member;
    Obj *var;
};

extern Scope *scope;
extern Scope *file_scope;
extern Obj *locals;
extern Obj *globals;
extern Obj *current_fn;
extern Class *current_class;
extern StringArray toplevel_asm;
extern VarAttr *decl_attr;

Scope *new_scope(Scope *parent, int kind);
void enter_scope(void);
void leave_scope(void);
VarScope *find_var(Token *tok);
VarScope *find_var_in(Scope *sc, Token *tok);
VarScope *scope_lookup(Scope *sc, Token *tok);
VarScope *push_scope(char *name);
void push_tag_scope(Token *tok, Type *ty);

Node *new_node(NodeKind kind, Token *tok);
Node *new_binary(NodeKind kind, Node *lhs, Node *rhs, Token *tok);
Node *new_unary(NodeKind kind, Node *expr, Token *tok);
Node *new_num(int64_t val, Token *tok);
Node *new_long(int64_t val, Token *tok);
Node *new_ulong(long val, Token *tok);
Node *new_typed_num(int64_t val, Type *ty, Token *tok);
Node *new_var_node(Obj *var, Token *tok);
Node *new_add(Node *lhs, Node *rhs, Token *tok);
Node *new_sub(Node *lhs, Node *rhs, Token *tok);
Obj *new_var(char *name, Type *ty);
Obj *new_lvar(char *name, Type *ty);
Obj *new_anon_lvar(Type *ty);
Obj *new_gvar(char *name, Type *ty);
Obj *new_global_obj(char *name, Type *ty);
Obj *new_anon_gvar(Type *ty);
Obj *new_string_literal(char *p, Type *ty);
char *new_unique_name(void);
char *get_ident(Token *tok);
Token *copy_tok(Token *tok);

Token *attributes(Token *tok, VarAttr *attr);
Type *declspec(Token **rest, Token *tok, VarAttr *attr);
Type *declarator(Token **rest, Token *tok, Type *ty);
Type *abstract_declarator(Token **rest, Token *tok, Type *ty);
Type *typename(Token **rest, Token *tok);
bool is_typename(Token *tok);
Node *declaration(Token **rest, Token *tok, Type *basety, VarAttr *attr);
Initializer *initializer(Token **rest, Token *tok, Type *ty, Type **new_ty);
void array_initializer2(Token **rest, Token *tok, Initializer *init, int i);
void struct_initializer2(Token **rest, Token *tok, Initializer *init, Member *mem);
Node *expr(Token **rest, Token *tok);
Node *postfix_tail(Token **rest, Token *tok, Node *node);
void gvar_initializer(Token **rest, Token *tok, Obj *var);
Node *lvar_initializer(Token **rest, Token *tok, Obj *var);
Node *compound_stmt(Token **rest, Token *tok);
Node *compute_vla_size(Type *ty, Token *tok);
void add_label_ref(Node *node);
void parse_typedef(Token **rest, Token *tok, Type *basety);
Token *function(Token *tok, Type *basety, VarAttr *attr);
Token *global_variable(Token *tok, Type *basety, VarAttr *attr);
bool is_function(Token *tok);
Node *assign(Token **rest, Token *tok);
Node *cast(Token **rest, Token *tok);
Node *unary(Token **rest, Token *tok);
Node *to_assign(Node *binary);
Node *struct_ref(Node *node, Token *tok);
Member *get_struct_member(Type *ty, Token *tok);
Node *funcall(Token **rest, Token *tok, Node *fn);
Node *make_call(Node *fn, Node *args, Token *tok);
Node *pass_arg(Node *arg, Type *param_ty);
int64_t eval(Node *node);
int64_t eval2(Node *node, char ***label);
int64_t eval_rval(Node *node, char ***label);
double eval_double(Node *node);
bool is_const_expr(Node *node);
bool is_const_expr_or_addr(Node *node);
Token *static_assertion(Token *tok);
void layout_struct(Type *ty);
void layout_union(Type *ty);
int align_down(int n, int align);
Type *va_list_type(void);
Obj *implicit_function(Token *tok);
Obj *find_func(char *name);
void mark_referenced(Obj *fn);
Obj *declare_function(Type *ty, VarAttr *attr, Token *tok);
void declare_typedef(Token *name, Type *ty);
void parse_function_body(Obj *fn, Token *tok, Token **rest);
bool globals_contains(Obj *var);
Token *top_level_decl(Token *tok);
void add_toplevel_asm(char *s);

// --- cxx.c: C++ (each returns NULL or does the C thing when not compiling C++) ---
void cxx_init(void);
void cxx_finish(void);
Type *class_find_tag(Class *cls, Token *tok);
Type *class_specifier(Token **rest, Token *tok, VarAttr *attr);
Type *cxx_type_name(Token **rest, Token *tok);
bool cxx_is_type_name(Token *tok);
bool cxx_looks_like_expr(Token *tok);
Type *new_auto_type(void);
Type *cxx_func_suffix(Token **rest, Token *tok, Type *ty);
bool cxx_member_pointer(Token **rest, Token *tok);
Token *cxx_declarator_name(Token **rest, Token *tok);
void cxx_declare_tag_name(Token *tag, Type *ty);
char *cxx_qualify(char *name);
void cxx_declare_enum_const(Token *name, Type *ty, int64_t val);
void cxx_declare_typedef(Token *name, Type *ty);
Node *cxx_static_local(Token **rest, Token *tok, Type *ty, VarAttr *attr);
Node *cxx_local_declaration(Token **rest, Token *tok, Type *ty, VarAttr *attr);
Token *cxx_skip_initializer(Token *tok);
Node *cxx_construct_from_init(Node *addr, Type *ty, Token *init_tok, Token *tok);
Node *cxx_assign_init(Node *lhs, Node *rhs, Token *tok);
void cxx_global_ctor_init(Obj *var, int offset, Type *ty, Token *init_tok);
void cxx_global_assign_init(Obj *var, int offset, Type *ty, Node *expr);
Node *cxx_return(Node *node, Node *expr, Token *tok);
Node *cxx_return_value(Token **rest, Token *tok, Node *node);
Node *cxx_convert(Node *expr, Type *ty, Token *tok);
void cxx_enter_cleanup_scope(void);
Node *cxx_leave_cleanup_scope(Node *node);
Node *cxx_condition(Token **rest, Token *tok, Node **init);
Node *cxx_wrap_with_init(Node *node, Node *init, Token *tok);
int cxx_loop_mark(void);
void cxx_loop_unmark(int depth);
Node *cxx_range_for(Token **rest, Token *tok, Node *node);
Node *cxx_bool_expr(Node *node);
Node *cxx_full_expr(Node *node);
Node *cxx_jump_cleanups(Node *jump, bool is_break);
Node *cxx_stmt(Token **rest, Token *tok);
Node *cxx_block_item(Token **rest, Token *tok);
Node *cxx_binary_operator(const char *op, Node *lhs, Node *rhs, Token *tok);
Node *cxx_unary_operator(const char *op, Node *operand, Token *tok);
Node *cxx_fold_constexpr(Node *node);
Node *cxx_throw(Token **rest, Token *tok);
Node *cxx_braced_rhs(Token **rest, Token *tok, Node *lhs);
Node *cxx_simple_assign(Node *lhs, Node *rhs, Token *tok);
void cxx_fix_conditional(Node *node);
bool cxx_in_template_args(void);
Node *cxx_null_compare(Node *lhs, Node *rhs);
Node *cxx_cast(Node *operand, Type *ty, Token *tok);
Node *cxx_unary(Token **rest, Token *tok);
Node *cxx_postfix(Token **rest, Token *tok, Node *node);
Node *cxx_sizeof_pack(Token **rest, Token *tok);
Node *cxx_primary(Token **rest, Token *tok);
void cxx_begin_function(Obj *fn);
Node *cxx_finish_body(Obj *fn, Node *body);
void cxx_mark_used(Obj *fn);
Obj *cxx_declare_function(Type *ty, VarAttr *attr, Token *tok);
bool cxx_is_ctor_init_start(Token *tok);
Token *cxx_function_tail(Token *tok, Obj *fn);
bool cxx_defer_body(Obj *fn, Token **rest, Token *tok);
Token *cxx_global_variable(Token *tok, Type *ty, VarAttr *attr);
Token *cxx_top_level(Token *tok);
Token *cxx_after_declspec(Token *tok, Type *basety, VarAttr *attr);
