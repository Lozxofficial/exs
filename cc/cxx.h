// C++ support, shared by cxx_class.c (names, classes, templates) and
// cxx_expr.c (expressions, object lifetimes, statements).
//
// The C++ subset: namespaces, classes with access control (not checked),
// single and multiple inheritance, virtual functions, constructors and
// destructors (with destruction at scope exit and of temporaries at the end
// of full expressions), references, new/delete, function and operator
// overloading, default arguments, function and class templates, auto,
// range-based for, nullptr, scoped enums, lambdas without captures by
// reference to locals that outlive them, and static_assert. Exceptions are
// not supported: `throw` prints the message it can and aborts, and a `try`
// block runs as a plain block.
//
// Objects are moved bitwise: a class value returned from a function or
// passed by value is copied with its copy constructor once, and from then on
// its bytes are owned by whoever holds them (the callee destroys its
// by-value parameters). That keeps the System V calling convention for every
// function, so C++ code calls C code directly.
#pragma once
#include "parse.h"

struct Template {
    char *name;
    Token *params;      // the token after "template <"
    int nparams;
    char **pnames;
    bool *pis_type;     // a type parameter (else an int)
    Token **pdefault;   // default argument tokens, or NULL
    bool variadic;      // the last parameter is a pack
    Token *decl;        // the declaration after "template <...>"
    Scope *scope;       // the scope it was declared in
    Class *outer;       // for a member template
    bool is_class;
    // instances: argument lists and what they made
    int ninst;
    struct TemplateInst {
        Type **targs;
        int64_t *vals;
        int nargs;
        void *made; // Type* for a class, Obj* for a function
    } *inst;
    Template *next_overload; // function templates of the same name
};

extern Type *ty_auto;
extern int extern_c_depth;

Token *synth_ident(const char *s, Token *pos);
VarScope *lookup_in(Scope *sc, Token *tok);
VarScope *cxx_find_var(Token *tok);
Scope *cxx_qualifier(Token **rest, Token *tok);
Type *cxx_type_name(Token **rest, Token *tok);
bool cxx_is_type_start(Token *tok);
Type *cxx_class_specifier(Token **rest, Token *tok, int kind, VarAttr *attr);
Type *cxx_enum_specifier(Token **rest, Token *tok);
char *mangle_function(Obj *fn, Scope *sc);
char *mangle_var(char *name, Scope *sc);
Scope *enclosing_named_scope(void);
bool class_needs_dtor(Class *cls);
bool class_needs_ctor(Class *cls);
bool class_trivially_copyable(Class *cls);
Obj *class_dtor(Class *cls);
Obj *class_default_ctor(Class *cls);
Obj *class_copy_ctor(Class *cls);
Obj *class_copy_assign(Class *cls);
Obj *find_method(Class *cls, const char *name);
Member *find_base(Class *derived, Class *base, int *offset);
Token *cxx_operator_name(Token **rest, Token *tok);
Token *cxx_template(Token *tok);
Type *instantiate_class(Template *t, Token **rest, Token *tok);
Obj *instantiate_function(Template *t, Type **targs, int64_t *vals, int nargs, Token *tok);
Template *find_template(Scope *sc, Token *tok);
Obj *deduce_and_instantiate(Template *t, Node *args, Type **explicit_args, int nexplicit, Token *tok);
Token *skip_balanced(Token *tok);
void parse_method_bodies(void);
Type *method_this_type(Class *cls, bool is_const);

// cxx_expr.c
Node *cxx_primary(Token **rest, Token *tok);
Node *cxx_postfix(Token **rest, Token *tok, Node *node, bool *handled);
Node *cxx_binary(const char *op, Node *lhs, Node *rhs, Token *tok);
Node *cxx_unary(const char *op, Node *operand, Token *tok);
Node *cxx_assign(Node *lhs, Node *rhs, Token *tok);
Node *call_function(Obj *fn, Node *this_addr, Node *args, Token *tok);
Node *call_overload(Obj *set, Node *this_addr, Node *args, Token *tok, bool virtual_ok);
Obj *resolve_overload(Obj *set, Node *args, bool has_this, Token *tok, bool quiet);
Node *construct(Node *addr, Type *ty, Node *args, Token *tok);
Node *destroy(Node *addr, Type *ty, Token *tok);
Node *bind_ref(Type *ref, Node *e, Token *tok);
Node *convert_to(Node *e, Type *ty, Token *tok);
Node *addr_of(Node *e, Token *tok);
Node *new_this_node(Token *tok);
Node *member_of_this(Member *mem, Class *cls, Token *tok);
void cleanup_push(void);
Node *cleanup_pop(Node *block);
void cleanup_register(Obj *var);
int cleanup_depth(void);
Node *cleanup_jump(Node *jump, int depth);
int temps_mark(void);
Node *full_expr(Node *e, int mark);
void temps_register(Obj *var);
bool temps_release(Obj *var);
Node *cxx_local_decl(Token **rest, Token *tok, Type *ty, VarAttr *attr, Obj *var);
Node *cxx_return(Node *node, Node *e, Token *tok);
Node *cxx_range_for(Token **rest, Token *tok, Node *node);
Node *ctor_prologue(Obj *fn, Token *init);
Node *dtor_epilogue(Obj *fn);
Node *cxx_throw(Token **rest, Token *tok);
Node *cxx_try(Token **rest, Token *tok);
Node *to_bool(Node *e);
Obj *c_function(const char *name, Type *ret, Type *p1, Type *p2);

// more of cxx_expr.c / cxx_decl.c
Node *deref_ref_node(Node *n);
Node *cxx_scalar(Node *n);
Node *cxx_cast(Type *ty, Node *e, Token *tok);
Node *cxx_braced_value(Type *ty, Token **rest, Token *tok);
Node *cxx_object_init(Obj *var, Token **rest, Token *tok);
Node *ctor_prologue2(Obj *fn, Token *init, Token **rest);
Obj *parse_body_nested(Obj *fn, Token *tok, Token **rest, Scope *sc, Class *cls);
Obj *cxx_declare_function_in(Scope *sc, Class *cls, Type *fty, VarAttr *attr, char *name, Token *tok, bool is_static_member);
Token *cxx_skip_body(Token *tok);
Token *skip_declaration(Token *tok);
void cxx_queue_body(Obj *fn, Token *body, Scope *sc, Class *cls);
bool has_auto(Type *ty);
Type *cxx_func_params(Token **rest, Token *tok, Type *ret);
extern int range_for_body_depth;
extern int fn_cleanup_base;
bool cxx_indirect_param(Type *t);
