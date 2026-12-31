// Shared state of the code generator (decl.c, expr.c, stmt.c, emit.c).
#ifndef CSC_GEN_H
#define CSC_GEN_H
#include "csc.h"

// opcodes
enum {
    NOP = 0, ACONST_NULL = 1, ICONST_M1 = 2, ICONST_0 = 3, LCONST_0 = 9, LCONST_1 = 10,
    FCONST_0 = 11, DCONST_0 = 14, DCONST_1 = 15, BIPUSH = 16, SIPUSH = 17, LDC = 18, LDC_W = 19,
    LDC2_W = 20, ILOAD = 21, LLOAD = 22, FLOAD = 23, DLOAD = 24, ALOAD = 25, IALOAD = 46,
    LALOAD = 47, FALOAD = 48, DALOAD = 49, AALOAD = 50, BALOAD = 51, CALOAD = 52, SALOAD = 53,
    ISTORE = 54, LSTORE = 55, FSTORE = 56, DSTORE = 57, ASTORE = 58, IASTORE = 79,
    LASTORE = 80, FASTORE = 81, DASTORE = 82, AASTORE = 83, BASTORE = 84, CASTORE = 85,
    SASTORE = 86, POP = 87, POP2 = 88, DUP = 89, DUP_X1 = 90, DUP_X2 = 91, DUP2 = 92,
    DUP2_X1 = 93, DUP2_X2 = 94, SWAP = 95, IADD = 96, LADD = 97, FADD = 98, DADD = 99,
    ISUB = 100, IMUL = 104, IDIV = 108, IREM = 112, INEG = 116, ISHL = 120, LSHL = 121,
    ISHR = 122, LSHR = 123, IUSHR = 124, LUSHR = 125, IAND = 126, LAND = 127, IOR = 128,
    LOR = 129, IXOR = 130, LXOR = 131, IINC = 132, I2L = 133, I2F = 134, I2D = 135, L2I = 136,
    L2F = 137, L2D = 138, F2I = 139, F2L = 140, F2D = 141, D2I = 142, D2L = 143, D2F = 144,
    I2B = 145, I2C = 146, I2S = 147, LCMP = 148, FCMPL = 149, FCMPG = 150, DCMPL = 151,
    DCMPG = 152, IFEQ = 153, IFNE = 154, IFLT = 155, IFGE = 156, IFGT = 157, IFLE = 158,
    IF_ICMPEQ = 159, IF_ICMPNE = 160, IF_ICMPLT = 161, IF_ICMPGE = 162, IF_ICMPGT = 163,
    IF_ICMPLE = 164, IF_ACMPEQ = 165, IF_ACMPNE = 166, GOTO = 167, TABLESWITCH = 170,
    LOOKUPSWITCH = 171, IRETURN = 172, LRETURN = 173, FRETURN = 174, DRETURN = 175,
    ARETURN = 176, RETURN = 177, GETSTATIC = 178, PUTSTATIC = 179, GETFIELD = 180,
    PUTFIELD = 181, INVOKEVIRTUAL = 182, INVOKESPECIAL = 183, INVOKESTATIC = 184,
    INVOKEINTERFACE = 185, INVOKEDYNAMIC = 186, NEW = 187, NEWARRAY = 188, ANEWARRAY = 189,
    ARRAYLENGTH = 190, ATHROW = 191, CHECKCAST = 192, INSTANCEOF = 193,
    MULTIANEWARRAY = 197, IFNULL = 198, IFNONNULL = 199,
};

typedef struct Local {
    char *name;
    Type *type;
    int slot;
    bool boxed;   // the slot holds a one-element array (captured, or ref/out)
    bool is_const;
    Node *cval;   // local constant
    int depth;
} Local;

typedef struct Jump {
    Label *brk, *cont;
    int finally_depth;
    bool is_switch;
} Jump;

typedef struct Ctx Ctx;
struct Ctx {
    Ctx *outer;       // the enclosing method, for lambdas and local functions
    Code *code;
    Class *cls;
    Decl *decl;
    Method *m;
    bool is_static;
    bool has_this;    // slot 0 is this (instance methods, and lambdas in them)
    Type *ret;
    Type *jret;       // the JVM return type, when erased (lambdas)
    bool is_lambda;
    bool infer_ret;   // lambda with an unknown return type: collect it
    Type *inferred;
    VEC(Local *) locals;
    int depth;
    StrVec captured;  // names used inside lambdas: such locals are boxed
    VEC(Jump) jumps;
    VEC(Node *) finallies; // enclosing finally blocks
    StrVec tparams;   // method type parameters
    // lambda captures
    VEC(Local *) caps;     // outer locals captured, in parameter order
    VEC(Local *) cap_inner;
    Local *ret_local;
    Label *ret_label;
    // local functions declared in this body
    VEC(Node *) localfns;
    // switch: goto case
    void *sw;
    // iterator (yield) methods
    bool iterator;
    Local *yield_list;
};

extern Ctx *ctx;
extern bool dry;        // type checking only: no output, errors are silent
extern int dry_errors;
extern Class *cur_class;

// emit.c
void op(int o);
void op1(int o, int a);
void op2(int o, int a);
void emit_u1(int v);
void emit_u2(int v);
void stack_adj(int n);
void push_int(int64_t v);
void push_long(int64_t v);
void push_double(double v);
void push_float(float v);
void push_string(const char *s, int len);
Label *new_label(void);
void jump(int o, Label *l);
void place(Label *l);
void load_local(Local *l);
void store_local(Local *l);
void load_slot(Type *t, int slot);
void store_slot(Type *t, int slot);
int alloc_slot(Type *t);
Local *add_local(const char *name, Type *t);
Local *temp_local(Type *t);
Local *new_var(const char *name, Type *t);
Local *find_local(const char *name, Ctx **where);
void push_scope(void);
void pop_scope(void);
int slots(Type *t);
void op_class(int o, Type *t);
void invoke(Method *m, bool special);
void invoke_static(const char *cls, const char *name, const char *desc);
void invoke_virtual(const char *cls, const char *name, const char *desc);
void invoke_iface(const char *cls, const char *name, const char *desc);
void invoke_special(const char *cls, const char *name, const char *desc);
void get_field(Field *f);
void put_field(Field *f);
void op_aload(Type *elem);
void op_astore(Type *elem);
void op_return(Type *t);
void op_pop(Type *t);
void op_dup(Type *t);
void op_newarray(Type *elem);
void line_number(int line);
void type_error(int line, const char *f, ...);
char *internal_name(Type *t);
void checkcast(Type *t);

// decl.c
Type *resolve_type(TypeSyn *s);
Type *resolve_type_q(TypeSyn *s, bool quiet);
Class *lookup_type_name(const char *name, int nargs, Decl *scope, Usings *us);
Method *find_method_exact(Class *c, const char *name, int nparams);
void collect_methods(Type *t, const char *name, bool want_static, bool want_inst, MethodVec *out);
Field *lookup_field(Type *t, const char *name, Type **view);
Method *property_getter(Type *t, const char *name);
Method *property_setter(Type *t, const char *name);
Class *helper_class(Type *t);
Method *sam_method(Class *c);
bool namespace_known(const char *ns);
Class *jvm_class(const char *name);
void declare_lambda_method(Method *m);
Class *alias_class(const char *csname, int nargs);
void decl_enter(Decl *d);
Decl *decl_current(void);
void adapt_load_pub(Type *decl, Type *cs);
void adapt_store_pub(Type *cs, Type *decl);

// expr.c
Type *gen_expr(Node *e, Type *expected);
void gen_expr_to(Node *e, Type *t);
void gen_discard(Node *e);
void gen_cond(Node *e, Label *l, bool jump_if);
void coerce(Type *from, Type *to, Node *e, int line);
void explicit_convert(Type *from, Type *to, int line);
Type *type_of(Node *e, Type *expected);
bool is_constant(Node *e, Node *out);
Type *element_type(Type *t);
void gen_foreach_source(Node *e, Type **elem_out, Local **iter_out, Local **arr_out, Local **idx_out);
void gen_to_string(Type *t, int line);
void gen_pattern(Node *p, Type *t, Local *v, Label *fail);
void gen_call_method(Method *m, Type *recv, NodeVec *args, int line, bool special, Type **targs);
Type *gen_lambda(Node *e, Type *dtype);
bool lambda_fits(Node *lam, Type *dtype, Type **ret_out);
void boxed_load(Type *t);
Type *gen_new_object(Type *t, NodeVec *args, Node *init, int line);
void gen_object_init(Type *t, Node *init);
Type *default_value(Type *t);
void gen_array_literal(Node *init, Type *arr);

typedef struct {
    MethodVec group;
    Type *recv;       // receiver type (the class, for static calls)
    int mode;         // 0 static, 1 this, 2 on the stack, 3 base
    bool ext;         // the receiver (on the stack) is the first argument
} Target;
Type *call_target_expr(Node *fn, Target *t);
void extension_methods(const char *name, MethodVec *out);
void captured_names(Node *body, StrVec *out);
void compile_local_function(Node *n);

// stmt.c
void gen_stmt(Node *s);
void gen_block_stmts(NodeVec *v);
void compile_method_body(Method *m, Member *mem, Node *body, bool expr_body, Ctx *outer);

#endif
void gen_delegate_combine(Type *dt, bool remove);
